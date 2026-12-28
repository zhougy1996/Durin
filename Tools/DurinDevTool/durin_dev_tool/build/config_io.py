from __future__ import annotations

import json
from pathlib import Path
from typing import Any, Mapping

from durin_build.cmake_presets import resolve_configure_presets

from ..json_contract import JsonContractError, decode_json_contract
from .errors import BuildToolError
from .models import BuildProfile, ConfigurePreset, EnvironmentProvider, EnvironmentSetup, LocalConfig


LOCAL_CONFIG_FIELDS = {"$schema", "version", "build", "cmake", "toolchain"}
LOCAL_BUILD_FIELDS = {"defaultProfile", "parallelJobs"}
LOCAL_CMAKE_FIELDS = {"command"}
LOCAL_TOOLCHAIN_FIELDS = {"environmentScript", "environmentArguments"}


def load_json_object(path: Path, *, label: str) -> dict[str, Any]:
    try:
        value = json.loads(path.read_text(encoding="utf-8"))
    except FileNotFoundError as exc:
        raise BuildToolError(f'{label} was not found: "{path}"') from exc
    except json.JSONDecodeError as exc:
        raise BuildToolError(
            f'{label} contains invalid JSON at line {exc.lineno}, column {exc.colno}: "{path}"'
        ) from exc
    except OSError as exc:
        raise BuildToolError(f'Could not read {label.lower()} "{path}": {exc}') from exc
    if not isinstance(value, dict):
        raise BuildToolError(f'{label} must contain a JSON object: "{path}"')
    return value


def optional_nullable_string(container: Mapping[str, Any], key: str, *, label: str) -> str:
    value = container.get(key)
    if value is None:
        return ""
    if not isinstance(value, str) or not value.strip():
        raise BuildToolError(f'{label} field "{key}" must be null or a non-empty string.')
    return value.strip()


def optional_string(container: Mapping[str, Any], key: str, *, label: str) -> str:
    value = container.get(key, "")
    if not isinstance(value, str):
        raise BuildToolError(f'{label} field "{key}" must be a string.')
    return value.strip()


def _strict_config_object(
    value: Any,
    *,
    label: str,
    allowed: set[str],
) -> dict[str, Any]:
    if not isinstance(value, dict):
        raise BuildToolError(f"{label} must be an object.")
    if unexpected := sorted(set(value) - allowed):
        raise BuildToolError(f"{label} contains unexpected fields: {unexpected}.")
    return value


def load_local_config(path: Path) -> LocalConfig:
    if not path.is_file():
        return LocalConfig()
    try:
        raw = decode_json_contract(
            path.read_text(encoding="utf-8"),
            label="DurinDevTool config",
            source=f'"{path}"',
        )
    except (OSError, UnicodeError, JsonContractError) as exc:
        raise BuildToolError(str(exc)) from exc
    raw = _strict_config_object(
        raw,
        label="DurinDevTool config",
        allowed=LOCAL_CONFIG_FIELDS,
    )
    if type(raw.get("version")) is not int or raw["version"] != 1:
        raise BuildToolError('DurinDevTool config field "version" must be 1.')
    if "$schema" in raw and not isinstance(raw["$schema"], str):
        raise BuildToolError(
            'DurinDevTool config field "$schema" must be a string.'
        )
    build = _strict_config_object(
        raw.get("build", {}),
        label="DurinDevTool config build",
        allowed=LOCAL_BUILD_FIELDS,
    )
    jobs = build.get("parallelJobs", "auto")
    if jobs == "auto":
        resolved_jobs = 0
    elif type(jobs) is int and 1 <= jobs <= 256:
        resolved_jobs = jobs
    else:
        raise BuildToolError(
            'DurinDevTool config build field "parallelJobs" must be "auto" '
            "or an integer from 1 through 256."
        )
    cmake = _strict_config_object(
        raw.get("cmake", {}),
        label="DurinDevTool config cmake",
        allowed=LOCAL_CMAKE_FIELDS,
    )
    toolchain = _strict_config_object(
        raw.get("toolchain", {}),
        label="DurinDevTool config toolchain",
        allowed=LOCAL_TOOLCHAIN_FIELDS,
    )
    arguments = toolchain.get("environmentArguments", [])
    if not isinstance(arguments, list) or not all(
        isinstance(argument, str) for argument in arguments
    ):
        raise BuildToolError(
            'DurinDevTool config toolchain field "environmentArguments" '
            "must be an array of strings."
        )
    return LocalConfig(
        cmake_command=optional_nullable_string(cmake, "command", label="DurinDevTool config cmake"),
        default_build_profile=optional_nullable_string(build, "defaultProfile", label="DurinDevTool config build"),
        jobs=resolved_jobs,
        environment_setup=EnvironmentSetup(
            script=optional_nullable_string(toolchain, "environmentScript", label="DurinDevTool config toolchain"),
            arguments=tuple(arguments),
        ),
    )


def load_profiles(path: Path) -> dict[str, BuildProfile]:
    manifest = load_json_object(path, label="Build profile manifest")
    if manifest.get("version") != 2:
        raise BuildToolError('Build profile manifest field "version" must be 2.')
    raw_profiles = manifest.get("profiles")
    if not isinstance(raw_profiles, dict) or not raw_profiles:
        raise BuildToolError('Build profile manifest field "profiles" must be a non-empty object.')
    profiles: dict[str, BuildProfile] = {}
    for name, raw in raw_profiles.items():
        if not isinstance(name, str) or not name or not isinstance(raw, dict):
            raise BuildToolError("Each build profile must have a non-empty name and object value.")
        label = f'Build profile "{name}"'
        host = optional_string(raw, "host", label=label)
        default_preset = optional_string(raw, "defaultPreset", label=label)
        provider_value = optional_string(raw, "environmentProvider", label=label)
        platform_name = optional_string(raw, "platform", label=label)
        suffix = optional_string(raw, "testExecutableSuffix", label=label)
        is_default = raw.get("default", False)
        required_commands = raw.get("requiredCommands", [])
        presets = raw.get("presets", [])
        if not host or not default_preset or not provider_value or not platform_name:
            raise BuildToolError(f'{label} requires host, defaultPreset, environmentProvider, and platform.')
        try:
            provider = EnvironmentProvider(provider_value)
        except ValueError as exc:
            raise BuildToolError(f'{label} uses unsupported environment provider "{provider_value}".') from exc
        if not isinstance(is_default, bool):
            raise BuildToolError(f'{label} field "default" must be a boolean.')
        if not isinstance(required_commands, list) or not all(isinstance(command, str) and command for command in required_commands):
            raise BuildToolError(f'{label} field "requiredCommands" must be an array of names.')
        if not isinstance(presets, list) or not presets or not all(isinstance(preset, str) and preset for preset in presets):
            raise BuildToolError(f'{label} field "presets" must be a non-empty array of names.')
        if len(set(presets)) != len(presets):
            raise BuildToolError(f'{label} field "presets" contains duplicate names.')
        if default_preset not in presets:
            raise BuildToolError(f'{label} defaultPreset must also appear in its presets list.')
        profiles[name] = BuildProfile(
            name, host, default_preset, tuple(presets), provider, platform_name,
            suffix, is_default, tuple(required_commands),
        )
    return profiles


def load_configure_presets(path: Path) -> dict[str, ConfigurePreset]:
    manifest = load_json_object(path, label="CMake preset manifest")
    try:
        return resolve_configure_presets(manifest)
    except ValueError as exc:
        raise BuildToolError(str(exc)) from exc
