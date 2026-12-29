from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from time import perf_counter
from typing import Any, Sequence

from .. import ninja
from ..context import RepositoryContext

from rich.markup import escape
from rich.text import Text

from .build_context import BuildContext, create_build_context, derive_build_context
from .errors import BuildToolError
from .models import Action
from .requests import BaseRequest, ConcreteRequest, SimpleRequest
from .selection import preset_build_directory, preset_cache_string, resolve_preset_name, tracy_enabled
from .settings import BuildPaths, default_build_paths
from .locations import resolve_all_locations, resolve_location
from .opener import open_location
from .core import execute_context
from .toolchain_context import (
    describe_toolchain,
    managed_ninja_path,
    prepare_command_context,
    prepare_scheduling,
    prepare_toolchain_context,
    prepare_toolchain_environment,
    resolve_context_cmake,
)
from .jobserver import SLOT_HINT, slot_usage
from .locking import stop_active_operation
from .output import BuildOutput
from .native_test_registry import (
    filter_targets,
    load_native_test_registry,
    target_metadata_text,
)
from .recovery import interruption_marker_path, read_marker, recoverable_target, recovery_target


def shell_request(request: BaseRequest) -> SimpleRequest:
    return SimpleRequest(context=request.context, output=request.output, action=Action.SHELL)


def request_needs_toolchain(request: ConcreteRequest) -> bool:
    return request.requires_toolchain


@dataclass(frozen=True)
class AcquiredRequest:
    request: ConcreteRequest
    context: BuildContext | None
    current_preset: str = ""
    preset_selected: bool = False


@dataclass
class BuildSession:
    context: BuildContext | None = None
    preset: str = ""


def confirm_purge(output: BuildOutput, paths: Sequence[Path], all_presets: bool) -> bool:
    scope = "all registered presets" if all_presets else "the current preset"
    output.warning(f"Purge will permanently remove build artifacts for {scope}:")
    for path in paths:
        try:
            display = path.relative_to(Path.cwd())
        except ValueError:
            display = path
        output.info(f"  {display}")
    expected = "PURGE ALL" if all_presets else "PURGE"
    try:
        return input(f'Type "{expected}" to continue: ').strip() == expected
    except (EOFError, KeyboardInterrupt):
        output.info("")
        return False


def show_presets(output: BuildOutput, context: BuildContext, current_preset: str) -> None:
    if output.plain:
        for index, preset in enumerate(context.profile.presets, start=1):
            markers = []
            if preset == context.profile.default_preset:
                markers.append("default")
            if preset == current_preset:
                markers.append("current")
            suffix = f' [{", ".join(markers)}]' if markers else ""
            output.info(escape(f"  {index:>2}  {preset}{suffix}"))
        return
    rows: list[tuple[str, object]] = []
    for index, preset in enumerate(context.profile.presets, start=1):
        markers = Text()
        if preset == context.profile.default_preset:
            markers.append("default", style="cyan")
        if preset == current_preset:
            if markers:
                markers.append(", ")
            markers.append("current", style="bold green")
        preset_text = Text(
            preset,
            style="bold green" if preset == current_preset else "",
        )
        if markers:
            preset_text.append("  [")
            preset_text.append_text(markers)
            preset_text.append("]")
        rows.append((str(index), preset_text))
    output.key_values("Registered presets", rows)


def resolve_preset_selector(value: str, context: BuildContext) -> str:
    return resolve_preset_name(value, context.profile)


def _scheduling_status(context: BuildContext, version: str) -> dict[str, str]:
    try:
        prepare_scheduling(context)
    except BuildToolError as exc:
        return {"Parallel jobs": str(exc), "Jobserver": "unavailable (invalid jobs)"}
    if not context.shared_jobs:
        return {"Parallel jobs": context.job_description, "Jobserver": "disabled (fixed jobs)"}
    if not context.managed_ninja and not ninja.supports_fifo(version):
        return {"Parallel jobs": str(context.jobs), "Jobserver": "disabled (requires Ninja 1.13+)"}

    usage = slot_usage(context.jobs)
    values = {
        "Parallel jobs": f"{usage.capacity} shared" if usage else context.job_description,
        "Jobserver": "enabled (auto, shared across worktrees)",
    }
    if usage is None:
        values["Jobs in use"] = "unavailable"
        values["Jobs available"] = "unavailable"
    else:
        used = usage.capacity - usage.available
        activity = f"{used / usage.capacity:.0%}" if used else "idle"
        values["Jobs in use"] = f"{used} / {usage.capacity} ({activity})"
        values["Jobs available"] = str(usage.available)
    return values


def show_status(output: BuildOutput, context: BuildContext) -> None:
    paths = BuildPaths.from_repository(context.repository) if context.repository else default_build_paths()
    repository_config = context.repository.config if context.repository else RepositoryContext.load().config
    marker = interruption_marker_path(context.preset.name, paths.state_directory)
    recovery_required = marker.is_file()
    resumable_target = recoverable_target(marker) if recovery_required else None
    try:
        cmake = resolve_context_cmake(context)
    except BuildToolError as exc:
        cmake = f"unavailable in current environment ({exc})"
    context.managed_ninja = managed_ninja_path(context)
    cache = preset_build_directory(context.preset, root=paths.root) / "CMakeCache.txt"
    version = ninja.describe(context.managed_ninja, cache, context.environment)
    values = {
        "Profile": context.profile.name,
        "Preset": context.preset.name,
        "Runtime variant": preset_cache_string(
            context.preset,
            "DURIN_RUNTIME_VARIANT",
            required=False,
        )
        or "unspecified",
        "Build directory": resolve_location(
            "build",
            profile=context.profile,
            preset=context.preset,
            root=paths.root,
            runtime_binaries_directory=repository_config.paths.runtime_binaries_directory,
            state_directory=repository_config.paths.state_directory,
        ).path,
        "Configuration": preset_cache_string(context.preset, "CMAKE_BUILD_TYPE"),
        "Tracy": (
            "enabled" if tracy_enabled(
                preset_cache_string(context.preset, "DURIN_ENABLE_TRACY", required=False),
                preset_cache_string(context.preset, "CMAKE_BUILD_TYPE"),
            ) else "disabled"
        ),
        "Toolchain context": describe_toolchain(context),
        "Ninja": version,
        **_scheduling_status(context, version),
        "CMake": cmake,
        "Recovery state": (
            "recover required"
            if resumable_target
            else "rebuild required"
            if recovery_required
            else "clean"
        ),
    }
    if recovery_required:
        if read_marker(marker).get("sharedJobs"):
            values["Shared build slots"] = SLOT_HINT
        values["Recovery target"] = resumable_target or "unknown"
        values["Recovery command"] = (
            "recover" if resumable_target else f"rebuild {recovery_target(marker).replace(';', ' ')}"
        )
    if output.plain:
        for label, value in values.items():
            output.info(f"{label}: {value}")
        return
    output.key_values("DurinDevTool build status", values)


def show_locations(output: BuildOutput, context: BuildContext) -> None:
    root = context.repository.root if context.repository else default_build_paths().root
    repository_config = context.repository.config if context.repository else RepositoryContext.load().config
    locations = resolve_all_locations(
        profile=context.profile,
        preset=context.preset,
        root=root,
        runtime_binaries_directory=repository_config.paths.runtime_binaries_directory,
        state_directory=repository_config.paths.state_directory,
    )
    if output.plain:
        for location in locations:
            output.raw_line(f"{location.spec.name}\t{location.path}")
        return
    output.key_values(
        "DurinDevTool locations",
        [(location.spec.name, location.path) for location in locations],
    )


def execute_location_request(
    request: ConcreteRequest,
    context: BuildContext,
    output: BuildOutput,
) -> None:
    root = context.repository.root if context.repository else default_build_paths().root
    repository_config = context.repository.config if context.repository else RepositoryContext.load().config
    if request.action is Action.PATH and request.all_locations:
        show_locations(output, context)
        return
    location = resolve_location(
        request.location,
        profile=context.profile,
        preset=context.preset,
        root=root,
        runtime_binaries_directory=repository_config.paths.runtime_binaries_directory,
        state_directory=repository_config.paths.state_directory,
    )
    if request.action is Action.PATH:
        output.raw_line(str(location.path))
        return
    open_location(location, current_host=context.current_host, root=root)
    output.success(
        f'Opened {location.spec.name} directory: "{location.path}"'
    )


def acquire_request_context(
    request: ConcreteRequest,
    *,
    session: BuildSession | None,
    repository_context: RepositoryContext | None = None,
) -> AcquiredRequest:
    if request.action in {Action.SHELL, Action.STOP}:
        return AcquiredRequest(request, None)
    if session is None:
        if request.action is Action.PRESET:
            base = create_build_context(
                shell_request(request.with_preset("")),
                repository=repository_context or RepositoryContext.load(),
            )
            selected = (
                resolve_preset_selector(request.preset, base)
                if request.preset
                else base.preset.name
            )
            return AcquiredRequest(
                request.with_preset(selected),
                base,
                selected,
                preset_selected=False,
            )
        context = create_build_context(
            request,
            repository=repository_context or RepositoryContext.load(),
        )
        if request_needs_toolchain(request):
            prepare_toolchain_context(context)
        return AcquiredRequest(request, context, context.preset.name)

    base = session.context
    if base is None:
        base_request = request.with_preset("") if request.action is Action.PRESET else request
        base = create_build_context(
            shell_request(base_request),
            repository=repository_context or RepositoryContext.load(),
        )
        session.context = base
        session.preset = base.preset.name
    current_preset = session.preset

    if request.action is Action.PRESET:
        if request.preset:
            current_preset = resolve_preset_selector(request.preset, base)
            session.preset = current_preset
        return AcquiredRequest(
            request.with_preset(current_preset),
            base,
            current_preset,
            preset_selected=bool(request.preset),
        )

    request = request.with_preset(request.preset or current_preset)
    session_profile = base.profile.name
    needs_independent_context = (
        request.profile not in {"", session_profile}
        or request.environment_setup != base.request.environment_setup
        or (
            not request.requires_toolchain
            and request.cmake != base.request.cmake
        )
    )
    if needs_independent_context:
        context = create_build_context(
            request,
            repository=repository_context or RepositoryContext.load(),
        )
        if request_needs_toolchain(request):
            prepare_toolchain_context(context)
    else:
        context = derive_build_context(base, request)
        if request_needs_toolchain(request) and base.environment is None:
            prepare_toolchain_environment(base)
            context = derive_build_context(base, request)
        needs_command_preparation = (
            not context.cmake
            or not context.jobs
            or request.cmake != base.request.cmake
            or request.jobs != base.request.jobs
        )
        if request_needs_toolchain(request) and needs_command_preparation:
            prepare_command_context(context)
            if request.cmake == base.request.cmake:
                base.cmake = context.cmake
            if request.jobs == base.request.jobs:
                base.jobs = context.jobs
                base.shared_jobs = context.shared_jobs
    return AcquiredRequest(request, context, current_preset)


def dispatch_request(
    acquired: AcquiredRequest,
    output: BuildOutput,
    *,
    repository: RepositoryContext,
) -> None:
    request = acquired.request
    context = acquired.context
    if request.action is Action.STOP:
        paths = BuildPaths.from_repository(repository)
        stopped = stop_active_operation(
            lock_directory=paths.lock_directory,
            cwd=paths.root,
        )
        if stopped:
            output.success("Stopped the active DurinDevTool build operation.")
            if stopped.get("sharedJobs"):
                output.warning(SLOT_HINT)
        else:
            output.info("No active DurinDevTool build operation was found.")
        return
    if context is None:
        raise BuildToolError(
            f"{request.action.value} requires an acquired build context."
        )
    if request.action is Action.PRESETS:
        show_presets(output, context, acquired.current_preset)
        return
    if request.action is Action.PRESET:
        label = "CMake preset selected" if acquired.preset_selected else "CMake preset"
        output.info(f'{label}: "{acquired.current_preset}"')
        return
    if request.action is Action.STATUS:
        show_status(output, context)
        return
    if request.action in {Action.PATH, Action.OPEN}:
        execute_location_request(request, context, output)
        return
    if request.action is Action.TEST and request.test_query is not None:
        registry = load_native_test_registry(context)
        targets = filter_targets(registry, request.test_query)
        private_source_report = request.test_query.casefold() == "private-sources"
        if not targets and not private_source_report:
            raise BuildToolError(
                f'No configured native-test metadata matched "{request.test_query}".'
            )
        if private_source_report:
            output.info(
                f'Native-test private-source report for preset "{registry.preset}": '
                f"{len(targets)} owned seam(s)."
            )
        else:
            output.info(f'Configured native tests for preset "{registry.preset}":')
        for target in targets:
            output.raw_line(f"{target.name}\t{target_metadata_text(target)}")
        return
    execute_context(
        context,
        output,
        confirm_purge=lambda paths, all_presets: confirm_purge(
            output,
            paths,
            all_presets,
        ),
    )


def execute_request(
    request: ConcreteRequest,
    *,
    stdout: Any = None,
    stderr: Any = None,
    session_state: dict[str, object] | None = None,
    repository_context: RepositoryContext | None = None,
) -> int:
    started = perf_counter()
    output = BuildOutput(
        color=request.color,
        output_mode=request.output_mode,
        stdout=stdout,
        stderr=stderr,
    )
    context: BuildContext | None = None
    try:
        repository = repository_context or RepositoryContext.load()
        session = None
        if session_state is not None:
            session = session_state.setdefault("build_session", BuildSession())
            if not isinstance(session, BuildSession):
                raise BuildToolError("invalid build session state")
        acquired = acquire_request_context(
            request,
            session=session,
            repository_context=repository,
        )
        context = acquired.context
        dispatch_request(acquired, output, repository=repository)
        return 0
    except BuildToolError as exc:
        output.failure(
            exc,
            context,
            perf_counter() - started,
            request=request,
            preset=(
                str(session_state.get("build_preset", ""))
                if session_state is not None
                else ""
            ),
        )
        return 1
    except OSError as exc:
        output.failure(
            BuildToolError(f"Operating system error: {exc}"),
            context,
            perf_counter() - started,
            request=request,
            preset=(
                str(session_state.get("build_preset", ""))
                if session_state is not None
                else ""
            ),
        )
        return 1
