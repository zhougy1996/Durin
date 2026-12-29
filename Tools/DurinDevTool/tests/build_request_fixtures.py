from __future__ import annotations

from durin_dev_tool.build import models, requests
from durin_dev_tool.build.handler import request_from_namespace
from durin_dev_tool.registry import CommandRegistry


def parse_build_request(arguments: list[str]) -> requests.ConcreteRequest:
    _spec, namespace = CommandRegistry().parse(arguments)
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
