"""Build request normalization and validation policy."""

from __future__ import annotations

from pathlib import Path

from .errors import BuildToolError
from .models import Action, ConfigurePreset
from .requests import ConcreteRequest
from .selection import preset_cache_bool, preset_cache_string


def validate_target(target: str, *, action: Action) -> None:
    if not target:
        raise BuildToolError(f"{action.value} requires <target-name>.")
    allowed = set("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_.+-")
    if target.startswith("-") or any(character not in allowed for character in target):
        raise BuildToolError(f'Build target contains unsupported characters: "{target}"')


def normalize_run_request(
    request: ConcreteRequest,
    *,
    preset: ConfigurePreset | None = None,
    root: Path | None = None,
    default_project: Path | None = None,
) -> ConcreteRequest:
    if request.action is not Action.RUN:
        return request

    project_selectors = [
        argument
        for argument in request.run_arguments
        if argument == "--project" or argument.startswith("--project=")
    ]
    project_path = request.project_path
    if (
        project_path is None
        and not project_selectors
        and default_project is not None
        and preset is not None
        and preset_cache_string(preset, "DURIN_RUNTIME_VARIANT") == "DurinGame"
    ):
        project_path = default_project
    if project_path is None:
        return request

    if not project_path.is_absolute():
        if root is None:
            raise BuildToolError("A repository root is required to resolve a relative project path.")
        project_path = root / project_path
    project_path = project_path.resolve()
    if project_path.suffix.casefold() != ".dproject":
        raise BuildToolError(
            f'Project descriptor must use the .dproject extension: "{project_path}".'
        )
    if not project_path.is_file():
        raise BuildToolError(f'Project descriptor was not found: "{project_path}".')

    if project_selectors:
        raise BuildToolError(
            "run accepts project selection either through --project or through "
            "the -- separator, but not both."
        )
    return request.with_project_path(project_path)


def validate_request(request: ConcreteRequest, preset: ConfigurePreset) -> None:
    if request.action in {Action.BUILD, Action.REBUILD}:
        targets = (request.target, *request.additional_targets)
        for name in targets:
            validate_target(name, action=request.action)
        if request.additional_targets and any(name in {"all", "clean"} for name in targets):
            raise BuildToolError("Run all or clean separately from named build targets.")
    if request.action is Action.TEST:
        if request.test_operation == "run" and not request.target:
            raise BuildToolError(
                "test requires a target, @domain, all, or list.",
                recovery="Run .\\DevTool.bat test list to inspect configured choices.",
            )
        if request.test_operation not in {"run", "list"}:
            raise BuildToolError(f'Unknown test operation "{request.test_operation}".')
        if request.test_operation == "list":
            if request.test_report_enabled or request.test_report_path is not None:
                raise BuildToolError("--report requires test execution.")
            if request.test_parallel_jobs is not None:
                raise BuildToolError("--test-jobs requires test execution.")
        if request.target.casefold() in {"fast-all", "explain"}:
            raise BuildToolError("Use test list to find a target or @domain.")
        if request.additional_targets:
            for name in (request.target, *request.additional_targets):
                if name.startswith("@") or name.casefold() in {"all", "list"}:
                    raise BuildToolError("Multiple selections require exact native-test target names.")
                validate_target(name, action=request.action)
        if (request.additional_targets or request.test_operation == "list"
                or request.target.startswith("@") or request.target.casefold() == "all"):
            if request.test_isolate or request.test_filter:
                raise BuildToolError("Case filters and --isolate require a named test target on its own.")
    if request.action is Action.TEST and not preset_cache_bool(preset, "BUILD_TESTING"):
        raise BuildToolError(f'Preset "{preset.name}" does not enable BUILD_TESTING.')
