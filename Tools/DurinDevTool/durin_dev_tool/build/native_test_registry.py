"""Configured native-test registry loading and bounded selection."""

from __future__ import annotations

import json
import re
from dataclasses import dataclass
from pathlib import Path, PurePosixPath
from typing import Iterable

from .build_context import BuildContext
from .errors import BuildToolError
from .requests import NativeTestRequest
from .selection import preset_build_directory
from .settings import default_build_paths


SCHEMA_VERSION = 7
REGISTRY_FILE_NAME = "DurinNativeTestRegistry.json"
DOMAIN_PATTERN = re.compile(r"@[a-z][a-z0-9]*(?:-[a-z0-9]+)*")


@dataclass(frozen=True)
class NativeTestTarget:
    name: str
    kind: str
    domains: tuple[str, ...]
    modules: tuple[str, ...]
    backends: tuple[str, ...]
    stacks: tuple[str, ...]
    execution_host: str
    resolved_execution_host: str
    resource_locks: tuple[str, ...]
    heavy_runtime: bool
    private_source_owner: str
    private_source_rationale: str
    project: str = ""
    sources: tuple[str, ...] = ()

    @property
    def ordinary(self) -> bool:
        return self.kind == "ordinary"


@dataclass(frozen=True)
class NativeTestProject:
    name: str
    descriptor: str
    test_root: str


@dataclass(frozen=True)
class NativeTestRegistry:
    path: Path
    preset: str
    targets: tuple[NativeTestTarget, ...]
    projects: tuple[NativeTestProject, ...] = ()
    excluded_sources: tuple[str, ...] = ()

    def target(self, name: str) -> NativeTestTarget | None:
        return next((target for target in self.targets if target.name == name), None)


@dataclass(frozen=True)
class ResolvedSelection:
    targets: tuple[NativeTestTarget, ...]

    @property
    def names(self) -> tuple[str, ...]:
        return tuple(target.name for target in self.targets)


def registry_path(context: BuildContext) -> Path:
    repository = getattr(context, "repository", None)
    root = repository.root if repository else default_build_paths().root
    return preset_build_directory(context.preset, root=root) / REGISTRY_FILE_NAME


def _string_list(record: dict[str, object], key: str, *, target: str) -> tuple[str, ...]:
    value = record.get(key)
    if not isinstance(value, list) or not all(isinstance(item, str) for item in value):
        raise BuildToolError(
            f'Native-test registry target "{target}" field "{key}" must be a string array.'
        )
    return tuple(value)


def _source_paths(record: dict[str, object], key: str, name: str) -> tuple[str, ...]:
    sources = _string_list(record, key, target=name)
    if list(sources) != sorted(set(sources)) or any(
        not source or "\\" in source or ":" in source
        or PurePosixPath(source).is_absolute()
        or ".." in PurePosixPath(source).parts
        or str(PurePosixPath(source)) != source
        or not source.endswith((".cpp", ".mm"))
        for source in sources
    ):
        raise BuildToolError(f'Native-test registry target "{name}" has invalid source paths.')
    return sources


def load_native_test_registry(context: BuildContext) -> NativeTestRegistry:
    path = registry_path(context)
    try:
        document = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError as error:
        raise BuildToolError(
            f'Configured native-test registry was not found: "{path}".',
            recovery=f"Run .\\DevTool.bat configure --preset {context.preset.name}.",
        ) from error
    except (OSError, json.JSONDecodeError) as error:
        raise BuildToolError(
            f'Configured native-test registry is unreadable: "{path}": {error}',
            recovery=f"Run .\\DevTool.bat configure --fresh --preset {context.preset.name}.",
        ) from error
    if not isinstance(document, dict) or document.get("schemaVersion") != SCHEMA_VERSION:
        raise BuildToolError(
            f'Configured native-test registry "{path}" has an unsupported schema.',
            recovery=f"Run .\\DevTool.bat configure --fresh --preset {context.preset.name}.",
        )
    identity = document.get("identity")
    repository = getattr(context, "repository", None)
    root = repository.root if repository else default_build_paths().root
    expected_binary = str(preset_build_directory(context.preset, root=root).resolve()).casefold()
    if not isinstance(identity, dict) or (
        str(Path(str(identity.get("sourceDir", ""))).resolve()).casefold()
        != str(root.resolve()).casefold()
        or str(Path(str(identity.get("binaryDir", ""))).resolve()).casefold()
        != expected_binary
        or str(identity.get("preset", "")) != context.preset.name
    ):
        raise BuildToolError(
            f'Configured native-test registry "{path}" does not match the active checkout and preset.',
            recovery=f"Run .\\DevTool.bat configure --fresh --preset {context.preset.name}.",
        )
    records = document.get("targets")
    if not isinstance(records, list):
        raise BuildToolError(f'Configured native-test registry "{path}" has no target array.')
    targets: list[NativeTestTarget] = []
    for record in records:
        if not isinstance(record, dict) or not isinstance(record.get("name"), str):
            raise BuildToolError(f'Configured native-test registry "{path}" has an invalid target record.')
        name = str(record["name"])
        kind = str(record.get("kind", ""))
        if kind not in {"ordinary", "qualification", "characterization"}:
            raise BuildToolError(f'Native-test registry target "{name}" has an invalid kind "{kind}".')
        sources = _source_paths(record, "sources", name)
        execution_host = record.get("executionHost")
        resolved_execution_host = record.get("resolvedExecutionHost")
        if execution_host not in {"direct", "application"}:
            raise BuildToolError(
                f'Native-test registry target "{name}" has an invalid executionHost.'
            )
        if resolved_execution_host not in {"direct", "application"}:
            raise BuildToolError(
                f'Native-test registry target "{name}" has an invalid resolvedExecutionHost.'
            )
        targets.append(
            NativeTestTarget(
                name=name,
                kind=kind,
                domains=_string_list(record, "domains", target=name),
                modules=_string_list(record, "modules", target=name),
                backends=_string_list(record, "backends", target=name),
                stacks=_string_list(record, "stacks", target=name),
                execution_host=execution_host,
                resolved_execution_host=resolved_execution_host,
                resource_locks=_string_list(record, "resourceLocks", target=name),
                heavy_runtime=record.get("heavyRuntime") is True,
                private_source_owner=str(record.get("privateSourceOwner", "")),
                private_source_rationale=str(record.get("privateSourceRationale", "")),
                project=str(record.get("project", "")),
                sources=sources,
            )
        )
    names = [target.name for target in targets]
    if names != sorted(names) or len(names) != len(set(names)):
        raise BuildToolError(f'Configured native-test registry "{path}" is not deterministic.')
    projects = []
    for record in document.get("projects", []):
        if not isinstance(record, dict) or any(
            not isinstance(record.get(key), str) for key in ("name", "descriptor", "testRoot")
        ):
            raise BuildToolError(f'Invalid native-test project ownership in "{path}".')
        for key in ("descriptor", "testRoot"):
            value = record[key]
            if value and (Path(value).is_absolute() or ".." in Path(value).parts):
                raise BuildToolError(f'Invalid native-test project path in "{path}": {value}')
        projects.append(NativeTestProject(record["name"], record["descriptor"], record["testRoot"]))
    excluded = _source_paths(document, "excludedSources", "configuration")
    owned = {source.casefold() for target in targets for source in target.sources}
    if any(source.casefold() in owned for source in excluded):
        raise BuildToolError("Configured native-test source also listed as excluded.")
    return NativeTestRegistry(path, context.preset.name, tuple(targets), tuple(projects), excluded)


def resolve_configured_selection(context: BuildContext) -> ResolvedSelection:
    """Resolve a run once from the configured build tree before building targets."""
    request = context.request
    if not isinstance(request, NativeTestRequest):
        raise BuildToolError("Native-test selection requires a test request.")
    registry = load_native_test_registry(context)
    if request.additional_targets:
        return ResolvedSelection(tuple(
            resolve_selection(registry, name).targets[0]
            for name in (request.target, *request.additional_targets)
        ))
    selection = resolve_selection(registry, request.target)
    if request.test_isolate and not selection.targets[0].ordinary:
        raise BuildToolError("--isolate requires an ordinary target.")
    return selection


def resolve_selection(registry: NativeTestRegistry, expression: str) -> ResolvedSelection:
    if expression.casefold() == "all":
        matches = tuple(target for target in registry.targets if target.ordinary)
    elif expression.startswith("@"):
        if not DOMAIN_PATTERN.fullmatch(expression):
            raise BuildToolError("Use a single @domain such as @viewport.")
        matches = tuple(
            target for target in registry.targets
            if target.ordinary and expression[1:] in target.domains
        )
    else:
        target = registry.target(expression)
        if target is None:
            raise BuildToolError(f'Unknown native-test target "{expression}".',
                                 recovery="Run test list to inspect configured targets.")
        matches = (target,)
    if not matches:
        raise BuildToolError(f'Native-test selection "{expression}" matched no ordinary targets.')
    return ResolvedSelection(matches)


def filter_targets(registry: NativeTestRegistry, query: str = "") -> tuple[NativeTestTarget, ...]:
    normalized = query.casefold()
    if not normalized:
        return registry.targets
    if normalized == "all" or query.startswith("@") or registry.target(query):
        return resolve_selection(registry, query).targets
    if normalized == "private-sources":
        return tuple(
            target for target in registry.targets if target.private_source_owner
        )
    return tuple(
        target
        for target in registry.targets
        if normalized
        in " ".join(
            (
                target.name,
                target.kind,
                *target.domains,
                *target.modules,
                *target.backends,
                *target.stacks,
                target.private_source_owner,
                target.private_source_rationale,
            )
        ).casefold()
    )


def target_metadata_text(target: NativeTestTarget) -> str:
    values: Iterable[str] = (
        f"kind={target.kind}",
        f"domains={'+'.join(target.domains)}" if target.domains else "",
        f"modules={'+'.join(target.modules)}" if target.modules else "",
        f"backends={'+'.join(target.backends)}" if target.backends else "",
        f"stacks={'+'.join(target.stacks)}" if target.stacks else "",
        f"host={target.execution_host}",
        (
            f"resolved-host={target.resolved_execution_host}"
            if target.resolved_execution_host != target.execution_host
            else ""
        ),
        f"locks={'+'.join(target.resource_locks)}" if target.resource_locks else "",
        "heavy" if target.heavy_runtime else "",
        (
            f"private-source-owner={target.private_source_owner}"
            if target.private_source_owner
            else ""
        ),
    )
    return ", ".join(value for value in values if value)
