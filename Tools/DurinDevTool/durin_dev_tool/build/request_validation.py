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
        targets = request.targets
        if request.test_query is not None:
            if request.test_report is not None:
                raise BuildToolError("--report requires test execution.")
            if request.test_parallel_jobs is not None:
                raise BuildToolError("--test-jobs requires test execution.")
        elif not targets or not targets[0]:
            raise BuildToolError(
                "test requires a target, @domain, all, or list.",
                recovery="Run .\\DevTool.bat test list to inspect configured choices.",
            )
        elif len(targets) > 1:
            for name in targets:
                if name.startswith("@") or name.casefold() in {"all", "list"}:
                    raise BuildToolError("Multiple selections require exact native-test target names.")
                validate_target(name, action=request.action)
        if request.test_isolate or request.test_filter:
            if len(targets) != 1 or targets[0].startswith("@") or targets[0].casefold() == "all":
                raise BuildToolError("Case filters and --isolate require a named test target on its own.")
    if request.action is Action.TEST and not preset_cache_bool(preset, "BUILD_TESTING"):
        raise BuildToolError(f'Preset "{preset.name}" does not enable BUILD_TESTING.')
