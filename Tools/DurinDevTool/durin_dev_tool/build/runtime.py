"""Runtime launch and native-test execution services."""

from __future__ import annotations

import hashlib
import json
import os
import re
import tempfile
from pathlib import Path

from CrashTool.artifacts import artifact_paths, discover_current_crash, format_windows_status, is_windows_exception

from ..context import RepositoryContext
from .build_context import BuildContext
from .errors import BuildToolError
from .models import BuildProfile, ConfigurePreset
from .selection import preset_build_directory, preset_cache_string
from .settings import BuildPaths, default_build_paths
from .locations import resolve_location
from .native_test_registry import resolve_configured_selection
from .output import BuildOutput
from .process import run_command


def _context_paths(context: BuildContext) -> BuildPaths:
    return (
        BuildPaths.from_repository(context.repository)
        if context.repository
        else default_build_paths()
    )


def runtime_executable_path(
    profile: BuildProfile,
    preset: ConfigurePreset,
    *,
    root: Path | None = None,
    repository: RepositoryContext | None = None,
) -> Path:
    repository = repository or RepositoryContext.load()
    root = root or repository.root
    runtime_variant = preset_cache_string(preset, "DURIN_RUNTIME_VARIANT")
    directory = resolve_location(
        "runtime",
        profile=profile,
        preset=preset,
        root=root,
        runtime_binaries_directory=repository.config.paths.runtime_binaries_directory,
        state_directory=repository.config.paths.state_directory,
    ).path
    return directory / f"{runtime_variant}{profile.test_executable_suffix}"


def test_executable_path(
    profile: BuildProfile,
    preset: ConfigurePreset,
    target: str,
    *,
    root: Path | None = None,
    repository: RepositoryContext | None = None,
) -> Path:
    repository = repository or RepositoryContext.load()
    root = root or repository.root
    directory = resolve_location(
        "tests",
        profile=profile,
        preset=preset,
        root=root,
        runtime_binaries_directory=repository.config.paths.runtime_binaries_directory,
        state_directory=repository.config.paths.state_directory,
    ).path
    return directory / f"{target}{profile.test_executable_suffix}"


def run_native_test(context: BuildContext, output: BuildOutput) -> None:
    request = context.request
    paths = _context_paths(context)
    executable = test_executable_path(
        context.profile,
        context.preset,
        context.target,
        root=paths.root,
        repository=context.repository,
    )
    if not executable.is_file():
        raise BuildToolError(f'Test target "{context.target}" did not produce "{executable}".')
    command = [str(executable)]
    if request.test_filter:
        command.append(f"--gtest_filter={request.test_filter}")
    if output.compact:
        command.append("--gtest_brief=1")
    report_path = _selected_report_path(context)
    if report_path is not None:
        command.append(f"--gtest_output=xml:{report_path}")
    with output.stage("Test"):
        run_command(
            command,
            environment=context.environment or os.environ,
            output=output,
            recovery_required_on_interrupt=False,
            interruption_message="Native test run was interrupted.",
            timeout_seconds=request.test_timeout_seconds or None,
            colorize_test_output=True,
            cwd=paths.root,
            state_directory=paths.state_directory,
        )


def run_exact_native_test(context: BuildContext, output: BuildOutput) -> None:
    """Execute one configured target through its registry-selected strategy."""
    resolved = resolve_configured_selection(context)
    if len(resolved.targets) != 1:
        raise BuildToolError(
            f'Exact native-test target "{context.target}" resolved '
            f"{len(resolved.targets)} targets."
        )
    target = resolved.targets[0]
    if context.request.test_isolate and not target.ordinary:
        raise BuildToolError("--isolate requires an ordinary target.")
    if target.ordinary and not context.request.test_isolate and target.resolved_execution_host == "direct":
        run_native_test(context, output)
        return
    context.resolved_test_targets = resolved.names
    run_selected_native_tests(context, output, special_kind=None if target.ordinary else target.kind)


def ctest_command(cmake: str) -> str:
    cmake_path = Path(cmake)
    executable_name = "ctest.exe" if cmake_path.suffix.casefold() == ".exe" else "ctest"
    if cmake_path.parent == Path("."):
        return executable_name
    return str(cmake_path.with_name(executable_name))


def _resolved_junit_path(path: Path | None, *, root: Path | None = None) -> Path | None:
    if path is None:
        return None
    resolved = path if path.is_absolute() else (root or default_build_paths().root) / path
    resolved.parent.mkdir(parents=True, exist_ok=True)
    return resolved


_ORDINARY_LABELS = ["-LE", "native-test-characterization|native-test-qualification"]


def _run_ctest(context: BuildContext, output: BuildOutput, selection_arguments: list[str]) -> None:
    request = context.request
    paths = _context_paths(context)
    junit_path = _selected_report_path(context)
    command = [
        ctest_command(context.cmake),
        "--test-dir",
        str(preset_build_directory(context.preset, root=paths.root)),
        "--output-on-failure",
        "--no-tests=error",
        "-j",
        str(request.test_parallel_jobs or context.jobs),
    ]
    command.extend(selection_arguments)
    if request.test_timeout_seconds:
        command.extend(["--timeout", str(request.test_timeout_seconds)])
    if junit_path is not None:
        command.extend(["--output-junit", str(junit_path)])
    environment = dict(context.environment or os.environ)
    if output.compact:
        environment["GTEST_BRIEF"] = "1"
    if request.test_filter:
        environment["GTEST_FILTER"] = request.test_filter
    with output.stage("Test native targets"):
        run_command(
            command,
            environment=environment,
            output=output,
            recovery_required_on_interrupt=False,
            interruption_message="Native test run was interrupted.",
            colorize_test_output=True,
            cwd=paths.root,
            state_directory=paths.state_directory,
        )


def run_all_native_tests(context: BuildContext, output: BuildOutput) -> None:
    try:
        _run_ctest(context, output, ["-L", "native-test-target", *_ORDINARY_LABELS])
    except BuildToolError:
        output.warning(
            "Batched native-test failure. Diagnose a reported case with: "
            ".\\DevTool.bat test <failed-target> <suite.case>"
        )
        raise


def _selected_report_path(context: BuildContext) -> Path | None:
    request = context.request
    if not request.test_report_enabled and request.test_report_path is None:
        return None
    if request.test_report_path is not None:
        return _resolved_junit_path(request.test_report_path, root=_context_paths(context).root)
    selection_slug = re.sub(r"[^A-Za-z0-9_.-]+", "-", request.target).strip("-") or "selection"
    if request.additional_targets:
        selection_slug = "batch-" + hashlib.sha256(context.target.encode()).hexdigest()[:12]
    return _resolved_junit_path(
        Path("Build") / "NativeTestResults" / context.preset.name / f"{selection_slug}.xml",
        root=_context_paths(context).root,
    )


def run_selected_native_tests(context: BuildContext, output: BuildOutput, *, special_kind: str | None = None) -> None:
    request = context.request
    names = context.resolved_test_targets
    if not names:
        raise BuildToolError("Native-test selection resolved no targets.")
    escaped_names = "|".join(re.escape(name) for name in names)
    labels = ["-L", f"native-test-{special_kind}"] if special_kind else _ORDINARY_LABELS
    if request.additional_targets:
        # Each registration carries the exact target label. Characterization
        # has only case registrations, all other kinds have a direct entry.
        selection_arguments = [
            "-L", f"^({escaped_names})$",
            "-L", "^(native-test-target|native-test-characterization)$",
        ]
    elif request.test_isolate or special_kind == "characterization":
        selection_arguments = ["-L", "native-test-case", "-L", f"^({escaped_names})$", *labels]
        if request.test_filter:
            positive, separator, negative = request.test_filter.partition("-")
            def case_regex(patterns: str) -> str:
                alternatives = [re.escape(pattern).replace(r"\*", ".*").replace(r"\?", ".")
                                for pattern in patterns.split(":")]
                return "^(" + "|".join(alternatives) + ")$"
            selection_arguments.extend(["-R", case_regex(positive or "*")])
            if separator and negative:
                selection_arguments.extend(["-E", case_regex(negative)])
    else:
        selection_arguments = [
            "-L", "native-test-target", *labels,
            "-R", rf"^Durin\.NativeTestDirect\.({escaped_names})$",
        ]
    _run_ctest(context, output, selection_arguments)


def run_application(context: BuildContext, output: BuildOutput) -> None:
    from ..runtime_program import (
        ExecutableDescription,
        RuntimeProcessPolicy,
        RuntimeSelection,
        invoke_runtime_program,
    )

    paths = _context_paths(context)
    repository = context.repository or RepositoryContext.load().at_root(paths.root)
    selection = RuntimeSelection(repository, context.profile, context.preset)
    description = ExecutableDescription("Runtime", "all")
    runtime_variant = preset_cache_string(context.preset, "DURIN_RUNTIME_VARIANT")
    arguments: list[str] = []
    if context.request.project_path is not None:
        arguments.append(f"--project={context.request.project_path}")
    if runtime_variant == "DurinGame":
        project = context.request.project_path or repository.root / "Sandbox/Sandbox.dproject"
        arguments = [f"--project={(repository.root / project).resolve()}", "--source-game", f"--engine-root={repository.root / 'Engine'}"]
    arguments.extend(context.request.run_arguments)
    with output.stage("Run"):
        try:
            policy = RuntimeProcessPolicy(
                interruption_message="Application run was interrupted.",
                finish_output_on_exit=True,
                colorize_log_levels=True,
            )
            if runtime_variant != "DurinEditor":
                invoke_runtime_program(selection, description, arguments, output=output, policy=policy)
                return
            with tempfile.TemporaryDirectory(prefix="durin-relaunch-") as directory:
                request_file = Path(directory) / "arguments.json"
                while True:
                    invoke_runtime_program(
                        selection, description, [*arguments, f"--relaunch-request={request_file}"],
                        output=output, policy=policy,
                    )
                    try:
                        arguments = json.loads(request_file.read_text(encoding="utf-8"))
                    except FileNotFoundError:
                        break
                    except (OSError, ValueError) as exc:
                        raise BuildToolError(f"Could not read editor relaunch request: {exc}") from exc
                    if not isinstance(arguments, list) or not all(isinstance(arg, str) for arg in arguments):
                        raise BuildToolError("Editor relaunch request must contain an array of arguments.")
                    request_file.unlink()
        except BuildToolError as error:
            if error.exit_code is None or not error.command:
                raise
            artifact = discover_current_crash(
                Path(error.command[0]), runtime_variant, error.process_id,
                error.started_at_utc, error.ended_at_utc,
            )
            windows = context.profile.host == "windows"
            if artifact is None and not (windows and is_windows_exception(error.exit_code)):
                raise
            status = format_windows_status(error.exit_code) if windows else str(error.exit_code)
            excerpt = error.output_excerpt
            recovery = error.recovery
            if artifact is not None:
                excerpt = "\n".join(filter(None, (excerpt, artifact_paths(artifact))))
                recovery = "Inspect the crash context reported above."
                if windows and artifact.dump_path:
                    recovery = f'For offline analysis run python Tools/CrashTool "{artifact.directory}"'
            raise BuildToolError(
                f"Runtime terminated with {status}.",
                command=error.command,
                exit_code=error.exit_code,
                recovery=recovery,
                output_excerpt=excerpt,
                log_path=error.log_path,
                process_id=error.process_id,
                started_at_utc=error.started_at_utc,
                ended_at_utc=error.ended_at_utc,
            ) from error
