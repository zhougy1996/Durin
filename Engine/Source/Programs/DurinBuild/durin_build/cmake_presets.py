"""CMake preset inheritance and path expansion shared by DBT and DevTool."""
from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Any, Mapping


@dataclass(frozen=True)
class ConfigurePreset:
    name: str
    values: Mapping[str, Any]


def resolve_configure_presets(manifest: Mapping[str, Any]) -> dict[str, ConfigurePreset]:
    raw_presets = manifest.get("configurePresets")
    if not isinstance(raw_presets, list):
        raise ValueError('CMake preset manifest field "configurePresets" must be an array.')
    by_name: dict[str, dict[str, Any]] = {}
    for raw in raw_presets:
        if not isinstance(raw, dict):
            raise ValueError("Each CMake configure preset must be an object.")
        name = raw.get("name", "")
        if not isinstance(name, str):
            raise ValueError('CMake configure preset field "name" must be a string.')
        name = name.strip()
        if not name or name in by_name:
            raise ValueError("Each CMake configure preset must have a unique non-empty name.")
        by_name[name] = raw
    resolved: dict[str, ConfigurePreset] = {}
    resolving: set[str] = set()

    def resolve(name: str) -> ConfigurePreset:
        if name in resolved:
            return resolved[name]
        if name in resolving:
            raise ValueError(f'CMake configure preset inheritance contains a cycle at "{name}".')
        raw = by_name.get(name)
        if raw is None:
            raise ValueError(f'CMake configure preset "{name}" was not found.')
        resolving.add(name)
        merged: dict[str, Any] = {"cacheVariables": {}}
        inherits = raw.get("inherits", [])
        if isinstance(inherits, str):
            inherits = [inherits]
        if not isinstance(inherits, list) or not all(isinstance(item, str) and item for item in inherits):
            raise ValueError(f'CMake configure preset "{name}" has an invalid inherits field.')
        for parent_name in reversed(inherits):
            for key, value in resolve(parent_name).values.items():
                if key == "cacheVariables":
                    merged[key].update(value)
                else:
                    merged[key] = value
        for key, value in raw.items():
            if key == "cacheVariables":
                if not isinstance(value, dict):
                    raise ValueError(f'CMake configure preset "{name}" cacheVariables must be an object.')
                merged[key].update(value)
            elif key != "inherits":
                merged[key] = value
        merged["name"] = name
        resolving.remove(name)
        resolved[name] = ConfigurePreset(name, merged)
        return resolved[name]

    for preset_name in by_name:
        resolve(preset_name)
    return resolved


def preset_cache_string(preset: ConfigurePreset, name: str, *, required: bool = True) -> str:
    value = preset.values.get("cacheVariables", {}).get(name)
    if isinstance(value, dict):
        value = value.get("value")
    if value is None and not required:
        return ""
    if not isinstance(value, (str, int, float, bool)):
        raise ValueError(f'CMake preset "{preset.name}" must define {name}.')
    return str(value)


def expand_preset_path(value: Any, preset: ConfigurePreset, *, root: Path) -> Path:
    root = root.resolve()
    if not isinstance(value, str) or not value:
        raise ValueError(f'CMake preset "{preset.name}" contains an invalid path.')
    expanded = value.replace("${sourceDir}", str(root)).replace("${presetName}", preset.name)
    path = Path(expanded).resolve()
    try:
        path.relative_to(root)
    except ValueError as exc:
        raise ValueError(f'CMake preset build directory must stay inside the checkout: "{path}"') from exc
    return path


def preset_build_directory(preset: ConfigurePreset, *, root: Path) -> Path:
    binary_dir = preset.values.get("binaryDir")
    if not isinstance(binary_dir, str) or not binary_dir:
        raise ValueError(f'CMake preset "{preset.name}" must define binaryDir.')
    return expand_preset_path(binary_dir, preset, root=root)
