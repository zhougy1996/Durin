from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path

from durin_dev_tool.build import models, requests
from durin_dev_tool.build.handler import request_from_namespace
from durin_dev_tool.build.models import Action
from durin_dev_tool.build.requests import (
    BuildRequest,
    ConfigureRequest,
    LocationRequest,
    NativeTestRequest,
    OutputOptions,
    PurgeRequest,
    RebuildRequest,
    RequestContext,
    RunRequest,
    SimpleRequest,
)
from durin_dev_tool.registry import CommandRegistry


def parse_build_request(arguments: list[str]) -> requests.ConcreteRequest:
    _spec, namespace = CommandRegistry().parse(arguments)
    if getattr(namespace, "selected_preset", ""):
        namespace.preset = namespace.selected_preset
    return request_from_namespace(namespace)


def make_profile(
    presets: tuple[str, ...] = ("debug", "release"),
) -> models.BuildProfile:
    return models.BuildProfile(
        "test-profile",
        "windows",
        "debug",
        presets,
        models.EnvironmentProvider.INHERIT,
        "Win64",
        ".exe",
        True,
        (),
    )


def make_preset(
    name: str = "debug",
    testing: str | None = "ON",
    runtime_variant: str = "DurinEditor",
) -> models.ConfigurePreset:
    cache_variables = {
        "CMAKE_BUILD_TYPE": "Debug",
        "DURIN_RUNTIME_VARIANT": runtime_variant,
    }
    if testing is not None:
        cache_variables["BUILD_TESTING"] = testing
    return models.ConfigurePreset(
        name,
        {
            "name": name,
            "binaryDir": "${sourceDir}/Build/${presetName}",
            "cacheVariables": cache_variables,
        },
    )


@dataclass(frozen=True)
class BuildActionOptions:
    target: str = ""
    fresh: bool = False
    defines: tuple[str, ...] = ()


@dataclass(frozen=True)
class TestActionOptions:
    target: str = ""
    filter: str = ""
    operation: str = "run"
    query: str = ""
    isolate: bool = False
    report_path: Path | None = None
    timeout_seconds: int = 300


@dataclass(frozen=True)
class RunActionOptions:
    project_path: Path | None = None
    arguments: tuple[str, ...] = ()


@dataclass(frozen=True)
class PurgeActionOptions:
    all_presets: bool = False
    yes: bool = False


@dataclass(frozen=True)
class LocationActionOptions:
    location: str = ""
    all_locations: bool = False


def command_request(
    action: Action,
    context: RequestContext = RequestContext(),
    output: OutputOptions = OutputOptions(),
    options: object | None = None,
):
    if action is Action.CONFIGURE:
        value = options if isinstance(options, BuildActionOptions) else BuildActionOptions()
        return ConfigureRequest(context, output, value.fresh, value.defines)
    if action is Action.BUILD:
        value = options if isinstance(options, BuildActionOptions) else BuildActionOptions()
        return BuildRequest(context, output, value.target)
    if action is Action.REBUILD:
        value = options if isinstance(options, BuildActionOptions) else BuildActionOptions()
        return RebuildRequest(context, output, value.target)
    if action is Action.TEST:
        value = options if isinstance(options, TestActionOptions) else TestActionOptions()
        return NativeTestRequest(
            context, output, value.target, value.filter, value.operation, value.query,
            value.isolate, value.report_path, value.timeout_seconds,
        )
    if action is Action.RUN:
        value = options if isinstance(options, RunActionOptions) else RunActionOptions()
        return RunRequest(context, output, value.project_path, value.arguments)
    if action is Action.PURGE:
        value = options if isinstance(options, PurgeActionOptions) else PurgeActionOptions()
        return PurgeRequest(context, output, value.all_presets, value.yes)
    if action in {Action.PATH, Action.OPEN}:
        value = options if isinstance(options, LocationActionOptions) else LocationActionOptions()
        return LocationRequest(context, output, action, value.location, value.all_locations)
    if options is not None:
        raise ValueError(f"{action.value} does not accept options")
    return SimpleRequest(context, output, action)
