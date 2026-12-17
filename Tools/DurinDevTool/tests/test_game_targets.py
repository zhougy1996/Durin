"""The host forwards selection inputs without parsing generated products."""

import io
from types import SimpleNamespace
from unittest import mock

import pytest

from durin_dev_tool import cook, export_client, native_client, stage
from durin_dev_tool.build.models import ConfigurePreset
from durin_dev_tool.registry import CommandRegistry


@pytest.fixture
def host(tmp_path):
    project = tmp_path / "Example.dproject"
    project.touch()
    preset = ConfigurePreset("Host", dict(binaryDir="${sourceDir}/Host", cacheVariables=dict(CMAKE_BUILD_TYPE="Debug")))
    return SimpleNamespace(repository=SimpleNamespace(root=tmp_path), preset=preset,
                           profile=SimpleNamespace(platform="Win64", presets=["Custom"]))


@pytest.mark.parametrize("options, selector", [
    ([], {"Configuration": "Debug"}),
    (["--configuration", "Release"], {"Configuration": "Release"}),
    (["--game-preset", "Custom"], {"Preset": "Custom"}),
])
def test_stage_forwards_generated_backend_and_selectors(tmp_path, host, options, selector):
    _, args = CommandRegistry().parse(["stage", "--project", "Example.dproject", "--cook-dir", "Cook",
                                       "--output-dir", "Output", *options])
    with (mock.patch.object(export_client, "select_host", return_value=host),
          mock.patch.object(export_client, "locate_executable", return_value=tmp_path / "worker"),
          mock.patch.object(export_client, "dispatch_worker", return_value=dict(Message="done", ExitCode=0)) as dispatch):
        assert stage.run(args, repository_context=host.repository, stdout=io.StringIO(), stderr=io.StringIO()) == 0
    request = dispatch.call_args.args[1]
    assert request["BackendMetadata"] == str(tmp_path / "Host/ExportBackend.json")
    assert request["AllowedPresets"] == ["Custom"]
    assert {k: request[k] for k in ("Configuration", "Preset") if k in request} == selector
    assert not (tmp_path / "Output").exists()


def test_cook_forwards_backend_without_reading_project_or_product_catalog(tmp_path, host):
    _, args = CommandRegistry().parse(["cook", "--project", "Example.dproject", "--output-dir", "Cook",
                                       "--configuration", "Release", "--format", "json"])
    with (mock.patch.object(native_client, "select_host", return_value=host),
          mock.patch.object(native_client, "capture", return_value="report") as invoke,
          mock.patch.object(cook, "_read_report", return_value=dict(status="succeeded"))):
        assert cook.run(args, repository_root=tmp_path, repository_context=host.repository,
                        stdout=io.StringIO(), stderr=io.StringIO(), executable_resolver=lambda *_: tmp_path / "tool") == 0
    arguments = invoke.call_args.args[2]
    assert f"--backend-metadata={tmp_path / 'Host/ExportBackend.json'}" in arguments
    assert "--configuration=Release" in arguments
    assert "--allowed-preset=Custom" in arguments
