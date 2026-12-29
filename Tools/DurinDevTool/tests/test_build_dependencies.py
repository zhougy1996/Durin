import io
from dataclasses import replace
from unittest import mock

import pytest

from durin_dev_tool.build import build_context, dependencies, models
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.build.requests import ConfigureRequest

from . import build_request_fixtures as request_fixtures


def make_context(
    *,
    configuration: str = "Debug",
    tracy: str | None = None,
    defines: tuple[str, ...] = (),
) -> build_context.BuildContext:
    preset = request_fixtures.make_preset()
    cache = dict(preset.values["cacheVariables"])
    cache["CMAKE_BUILD_TYPE"] = configuration
    if tracy is not None:
        cache["DURIN_ENABLE_TRACY"] = tracy
    preset = replace(preset, values={**preset.values, "cacheVariables": cache})
    request = ConfigureRequest(defines=defines)
    return build_context.BuildContext(
        request,
        models.LocalConfig(),
        request_fixtures.make_profile(),
        {preset.name: preset},
        preset,
        "windows",
        cmake="cmake",
        environment={"PATH": "ready"},
    )


@pytest.mark.parametrize("configuration,tracy,defines,expected_config,with_tests,with_tracy", [
    ("Debug", None, (), "Debug", True, True),
    ("Debug", "OFF", (), "Debug", True, False),
    ("Release", "AUTO", (), "Release", True, True),
    ("Shipping", "AUTO", (), "Release", True, False),
    ("Shipping", "ON", (), "Release", True, True),
    ("Debug", "AUTO", ("DURIN_ENABLE_TRACY:STRING=OFF",), "Debug", True, False),
    ("Debug", "OFF", ("CMAKE_BUILD_TYPE:STRING=Release", "BUILD_TESTING:BOOL=OFF",
                      "DURIN_ENABLE_TRACY:BOOL=ON"), "Release", False, True),
])
def test_configure_dependencies(configuration, tracy, defines, expected_config, with_tests, with_tracy):
    context = make_context(configuration=configuration, tracy=tracy, defines=defines)
    output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
    with mock.patch.object(dependencies, "prepare_dependencies") as prepare:
        dependencies.prepare_configure_dependencies(context, output)

    requests = [call.args[1] for call in prepare.call_args_list]
    assert any(request.use_all and request.with_tests == with_tests for request in requests)
    assert all(request.config == expected_config and not request.with_development for request in requests)
    assert {lib for request in requests for lib in request.libraries} == ({"tracy"} if with_tracy else set())
    assert all(call.kwargs["environment"] == context.environment for call in prepare.call_args_list)
