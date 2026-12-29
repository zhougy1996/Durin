"""Build request validation and action orchestration."""

from __future__ import annotations

import os
from contextlib import nullcontext
from datetime import datetime, timezone
from enum import Enum, auto
from pathlib import Path
from time import perf_counter
from typing import Any, Callable, Sequence

from .. import ninja
from ..context import RepositoryContext
from ..errors import DevToolError

from . import jobserver
from .build_context import BuildContext, create_build_context, derive_build_context
from .errors import BuildToolError
from .models import Action, EnvironmentProvider
from .requests import ConcreteRequest
from .selection import preset_build_directory
from .settings import BuildPaths, default_build_paths
from .output import BuildOutput
from .locking import (
    BuildToolLock,
    lock_file_path,
)
from .process import (
    run_command,
)
from .purge import (
    execute_purge,
)
from .recovery import (
    execute_with_recovery_marker,
    interruption_marker_path,
    write_json_state,
)
from .runtime import run_application, run_native_tests
from .native_test_registry import NativeTestTarget, resolve_configured_selection
from .toolchain_context import prepare_toolchain_context
from .dependencies import prepare_configure_dependencies

ALL_NATIVE_TESTS_TARGET = "DurinNativeTests"
_BUILD_ACTIONS = {Action.BUILD, Action.REBUILD, Action.RECOVER, Action.TEST}


def create_context(
    request: ConcreteRequest,
    *,
    prepare_tools: bool = True,
    repository_context: RepositoryContext | None = None,
) -> BuildContext:
    context = create_build_context(
        request,
        repository=repository_context or RepositoryContext.load(),
    )
    if prepare_tools:
        prepare_toolchain_context(context)
    return context


def derive_context(
    base: BuildContext,
    request: ConcreteRequest,
) -> BuildContext:
    return derive_build_context(base, request)


def operation_metadata(context: BuildContext, *, target: str | None = None) -> dict[str, Any]:
    return {
        "pid": os.getpid(),
        "profile": context.profile.name,
        "preset": context.preset.name,
        "action": context.request.action.value,
        "sharedJobs": context.shared_jobs and context.request.action in _BUILD_ACTIONS,
        "target": context.target if target is None else target,
        "startedAt": datetime.now(timezone.utc).isoformat(),
    }


# Matches DURIN_BUILD_RULES_VERSION in the root CMakeLists.txt.
BUILD_RULES_VERSION = 1


class BuildTreeState(Enum):
    UNUSABLE = auto()
    NEEDS_CONFIGURE = auto()
    CURRENT = auto()


def build_tree_state(cache_file: Path) -> BuildTreeState:
    try:
        # A failed CMake generation can publish a cache before replacing the
        # Ninja graph. Never trust a new version stamp on an older graph.
        cache_time = cache_file.stat().st_mtime_ns
        graph_time = (cache_file.parent / "build.ninja").stat().st_mtime_ns
        content = cache_file.read_text(encoding="utf-8", errors="replace")
    except OSError:
        return BuildTreeState.UNUSABLE
    if "CMAKE_MAKE_PROGRAM:FILEPATH=CMAKE_MAKE_PROGRAM-NOTFOUND" in content:
        return BuildTreeState.UNUSABLE
    version = f"DURIN_BUILD_RULES_VERSION:INTERNAL={BUILD_RULES_VERSION}"
    if graph_time < cache_time or f"\n{version}\n" not in f"\n{content}\n":
        return BuildTreeState.NEEDS_CONFIGURE
    return BuildTreeState.CURRENT


def require_matching_ninja(cache_file: Path, expected: Path, preset: str) -> None:
    try:
        cached = ninja.cached_program(cache_file)
        if cached and Path(cached) != expected:
            raise BuildToolError(
                f'Cached Ninja "{cached}" differs from managed Ninja "{expected}".',
                recovery=f"Run .\\DevTool.bat configure --fresh --preset {preset}.",
            )
    except OSError as exc:
        raise BuildToolError(f"Cannot check Ninja in {cache_file}: {exc}") from exc


def ninja_uses_english_msvc_prefix(build_directory: Path) -> bool:
    rules_file = build_directory / "CMakeFiles" / "rules.ninja"
    try:
        content = rules_file.read_bytes().lower()
    except OSError:
        return False
    return b"msvc_deps_prefix = note: including file:" in content


def require_english_msvc_ninja_prefix(context: BuildContext, build_directory: Path) -> None:
    if (
        context.current_host == "windows"
        and context.profile.environment_provider is EnvironmentProvider.VISUAL_STUDIO
        and not ninja_uses_english_msvc_prefix(build_directory)
    ):
        raise BuildToolError(
            "CMake did not generate Ninja rules with the English MSVC /showIncludes prefix.",
            recovery="Confirm the Visual Studio English language pack is installed, then run configure again.",
        )


def cmake_build_targets(context: BuildContext) -> tuple[str, ...]:
    request = context.request
    if request.action is Action.TEST:
        if request.targets[0].casefold() == "all" or request.targets[0].startswith("@"):
            return (ALL_NATIVE_TESTS_TARGET,)
        return request.targets
    if request.action in {Action.BUILD, Action.REBUILD}:
        return (request.target, *request.additional_targets)
    return (context.target,)


def configure_build_tree(
    context: BuildContext,
    output: BuildOutput,
    *,
    build_directory: Path,
    paths: BuildPaths,
    fresh: bool,
    definitions: Sequence[str] = (),
) -> None:
    command = [context.cmake]
    if fresh:
        command.append("--fresh")
    command.extend(["--preset", context.preset.name])
    if context.managed_ninja:
        command.append(f"-DCMAKE_MAKE_PROGRAM:FILEPATH={context.managed_ninja.as_posix()}")
    command.extend(f"-D{definition}" for definition in definitions)
    with output.stage("Dependencies"):
        prepare_configure_dependencies(context, output)
    with output.stage("Configure"):
        run_command(
            command,
            environment=context.environment or os.environ,
            output=output,
            cwd=paths.root,
            state_directory=paths.state_directory,
        )
    require_english_msvc_ninja_prefix(context, build_directory)
    _check_fifo_support(context, build_directory / "CMakeCache.txt", output)


def _check_fifo_support(context: BuildContext, cache_file: Path, output: BuildOutput) -> None:
    if context.shared_jobs and not context.managed_ninja:
        version = ninja.describe(None, cache_file, context.environment)
        if not ninja.supports_fifo(version):
            output.warning(f"Ninja {version} lacks verified FIFO support (requires 1.13+). Using local jobs.")
            context.shared_jobs = False


def perform_action(
    context: BuildContext,
    output: BuildOutput,
    *,
    target_override: str | None = None,
    marker_file: Path | None = None,
) -> tuple[NativeTestTarget, ...] | None:
    request = context.request
    paths = BuildPaths.from_repository(context.repository) if context.repository else default_build_paths()
    environment = context.environment or os.environ
    build_directory = preset_build_directory(context.preset, root=paths.root)
    cache_file = build_directory / "CMakeCache.txt"
    if path := context.managed_ninja:
        if request.action is Action.CONFIGURE and any(
            item.partition("=")[0].partition(":")[0].strip() == "CMAKE_MAKE_PROGRAM" for item in request.defines
        ):
            raise BuildToolError("DevTool manages CMAKE_MAKE_PROGRAM on Windows.")
        if not (request.action is Action.CONFIGURE and request.fresh):
            require_matching_ninja(cache_file, path, context.preset.name)
        output.info(f"Ninja {ninja.VERSION}: {path}")
        try:
            ninja.ensure_installed(path)
        except DevToolError as exc:
            raise BuildToolError(str(exc)) from exc
    state = build_tree_state(cache_file)
    usable = state is not BuildTreeState.UNUSABLE

    if request.action is Action.CONFIGURE:
        fresh = request.fresh or (cache_file.exists() and not usable)
        configure_build_tree(
            context,
            output,
            build_directory=build_directory,
            paths=paths,
            fresh=fresh,
            definitions=request.defines,
        )
        return

    cleaning = request.action in (Action.CLEAN, Action.REBUILD)
    if usable and not cleaning and (
        context.current_host == "windows"
        and context.profile.environment_provider is EnvironmentProvider.VISUAL_STUDIO
        and not ninja_uses_english_msvc_prefix(build_directory)
    ):
        output.warning("Existing Ninja rules do not use the English MSVC dependency prefix; reconfiguring.")
        configure_build_tree(context, output, build_directory=build_directory, paths=paths, fresh=True)
    elif state is BuildTreeState.NEEDS_CONFIGURE:
        output.info("Refreshing outdated build rules before invoking Ninja.")
        configure_build_tree(context, output, build_directory=build_directory, paths=paths, fresh=False)
    elif not usable and not cleaning:
        configure_build_tree(
            context, output, build_directory=build_directory, paths=paths, fresh=cache_file.exists(),
        )
    elif request.action is Action.TEST:
        # Let Ninja refresh stale CMake inputs before reading the generated registry.
        with output.stage("Refresh test registry"):
            run_command(
                [context.cmake, "--build", str(build_directory), "--target", "build.ninja"],
                environment=environment,
                output=output,
                cwd=paths.root,
                state_directory=paths.state_directory,
            )

    if cleaning:
        if usable:
            with output.stage("Clean"):
                run_command(
                    [context.cmake, "--build", str(build_directory), "--target", "clean"],
                    environment=environment,
                    output=output,
                    cwd=paths.root,
                    state_directory=paths.state_directory,
                )
        else:
            output.warning(f'Skipping clean because the build tree is unconfigured: "{build_directory}"')
        if request.action is Action.CLEAN:
            return
        configure_build_tree(context, output, build_directory=build_directory, paths=paths, fresh=True)

    targets = tuple(target_override.split(";")) if target_override else cmake_build_targets(context)
    selection = None
    if request.action is Action.TEST:
        selection = resolve_configured_selection(context)
        if request.targets[0].startswith("@"):
            targets = tuple(target.name for target in selection)
            output.info(f"Resolved targets: {', '.join(targets)}")
            if marker_file is not None:
                # Recovery needs concrete build targets, not the domain expression.
                write_json_state(marker_file, operation_metadata(context, target=";".join(targets)))

    command = [context.cmake, "--build", str(build_directory), "--target", *targets]
    if context.shared_jobs:
        build_environment = jobserver.shared_environment(environment, context.jobs, output.info)
    else:
        command.extend(["-j", str(context.jobs)])
        build_environment = nullcontext(environment)
    with output.stage("Build"), build_environment as child_environment:
        run_command(
            command,
            compiling=True,
            environment=child_environment,
            output=output,
            cwd=paths.root,
            state_directory=paths.state_directory,
        )
    return selection


def execute_context(
    context: BuildContext,
    output: BuildOutput,
    *,
    confirm_purge: Callable[[Sequence[Path], bool], bool],
) -> float:
    started = perf_counter()
    request = context.request
    paths = BuildPaths.from_repository(context.repository) if context.repository else default_build_paths()
    if request.action in _BUILD_ACTIONS:
        cache_file = preset_build_directory(context.preset, root=paths.root) / "CMakeCache.txt"
        if cache_file.exists():
            _check_fifo_support(context, cache_file, output)
    output.context(context)
    marker_file = interruption_marker_path(context.preset.name, paths.state_directory)
    lock_metadata = operation_metadata(
        context,
        target=(
            "all-presets"
            if context.request.action is Action.PURGE and context.request.all_presets
            else "recorded-target"
            if context.request.action is Action.RECOVER
            else context.target
        ),
    )
    with BuildToolLock(
        lock_file_path(paths.lock_directory),
        lock_metadata,
        cwd=paths.root,
    ):
        if context.request.action is Action.PURGE:
            execute_purge(context, output, confirm_purge)
        elif context.request.action is Action.RUN:
            run_application(context, output)
        else:
            metadata = operation_metadata(context, target=";".join(cmake_build_targets(context)))
            selection = execute_with_recovery_marker(
                action=context.request.action,
                marker_file=marker_file,
                metadata=metadata,
                operation=lambda target_override: perform_action(
                    context,
                    output,
                    target_override=target_override,
                    marker_file=marker_file,
                ),
            )
            # Native tests only read completed build outputs. Their assertion failures,
            # hangs, and interruptions must not poison incremental build state.
            if selection is not None:
                run_native_tests(context, output, selection)
    elapsed = perf_counter() - started
    if context.request.action is not Action.PURGE:
        output.success(f"{context.request.action.value} completed in {elapsed:.2f}s.")
    return elapsed
