"""Configured native-test registry loading and bounded selection."""

from __future__ import annotations

import json
import re
from dataclasses import dataclass
from pathlib import Path
from typing import Iterable

from .build_context import BuildContext
from .errors import BuildToolError
from .requests import NativeTestRequest
from .selection import preset_build_directory
from .settings import default_build_paths


SCHEMA_VERSION = 10
REGISTRY_FILE_NAME = "DurinNativeTestRegistry.json"
DOMAIN_PATTERN = re.compile(r"@[a-z][a-z0-9]*(?:-[a-z0-9]+)*")


@dataclass(frozen=True)
class NativeTestTarget:
    name: str
    kind: str
    domains: tuple[str, ...]
    modules: tuple[str, ...]
    backends: tuple[str, ...]
    resource_locks: tuple[str, ...]
    private_source_owner: str

    @property
    def ordinary(self) -> bool:
        return self.kind == "ordinary"


@dataclass(frozen=True)
class NativeTestRegistry:
    preset: str
    targets: tuple[NativeTestTarget, ...]

    def target(self, name: str) -> NativeTestTarget | None:
        return next((target for target in self.targets if target.name == name), None)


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
    expected_binary = str(path.parent.resolve()).casefold()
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
        targets.append(
            NativeTestTarget(
                name=name,
                kind=kind,
                domains=_string_list(record, "domains", target=name),
                modules=_string_list(record, "modules", target=name),
                backends=_string_list(record, "backends", target=name),
                resource_locks=_string_list(record, "resourceLocks", target=name),
                private_source_owner=str(record.get("privateSourceOwner", "")),
            )
        )
    names = [target.name for target in targets]
    if names != sorted(names) or len(names) != len(set(names)):
        raise BuildToolError(f'Configured native-test registry "{path}" is not deterministic.')
    return NativeTestRegistry(context.preset.name, tuple(targets))


def resolve_configured_selection(context: BuildContext) -> tuple[NativeTestTarget, ...]:
    request = context.request
    if not isinstance(request, NativeTestRequest):
        raise BuildToolError("Native-test selection requires a test request.")
    targets = resolve_selection(load_native_test_registry(context), request.targets)
    if request.test_isolate and not targets[0].ordinary:
        raise BuildToolError("--isolate requires an ordinary target.")
    return targets


def resolve_selection(registry: NativeTestRegistry, names: tuple[str, ...]) -> tuple[NativeTestTarget, ...]:
    expression = names[0]
    if expression.casefold() == "all" or expression.startswith("@"):
        domain = None
        if expression.startswith("@"):
            if not DOMAIN_PATTERN.fullmatch(expression):
                raise BuildToolError("Use a single @domain such as @viewport.")
            domain = expression[1:]
        matches = tuple(
            target for target in registry.targets
            if target.ordinary and (domain is None or domain in target.domains)
        )
        if not matches:
            raise BuildToolError(f'Native-test selection "{expression}" matched no ordinary targets.')
        return matches

    selected = []
    for name in names:
        target = registry.target(name)
        if target is None:
            raise BuildToolError(f'Unknown native-test target "{name}".',
                                 recovery="Run test list to inspect configured targets.")
        selected.append(target)
    return tuple(selected)


def filter_targets(registry: NativeTestRegistry, query: str = "") -> tuple[NativeTestTarget, ...]:
    normalized = query.casefold()
    if not normalized:
        return registry.targets
    if normalized == "all" or query.startswith("@"):
        return resolve_selection(registry, (query,))
    if target := registry.target(query):
        return (target,)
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
                target.private_source_owner,
            )
        ).casefold()
    )


def target_metadata_text(target: NativeTestTarget) -> str:
    values: Iterable[str] = (
        f"kind={target.kind}",
        f"domains={'+'.join(target.domains)}" if target.domains else "",
        f"modules={'+'.join(target.modules)}" if target.modules else "",
        f"backends={'+'.join(target.backends)}" if target.backends else "",
        f"locks={'+'.join(target.resource_locks)}" if target.resource_locks else "",
        (
            f"private-source-owner={target.private_source_owner}"
            if target.private_source_owner
            else ""
        ),
    )
    return ", ".join(value for value in values if value)
