import io
import json
import os
import plistlib
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool.build import build_context, models
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool import runtime_program
from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.build.requests import RunRequest
from durin_dev_tool.errors import DevToolError

from .build_request_fixtures import make_preset, make_profile


class TestCore:

    def test_runtime_path_uses_runtime_variant_and_configuration(self) -> None:
        preset = make_preset()
        values = dict(preset.values)
        cache = dict(values['cacheVariables'])
        cache['CMAKE_BUILD_TYPE'] = 'Release'
        preset = models.ConfigurePreset('release', {**values, 'cacheVariables': cache})
        path = build_runtime.runtime_executable_path(make_profile(), preset, root=Path('repo'))
        assert path == Path('repo/Engine/Binaries/Win64/Release/Runtime/DurinEditor/DurinEditor.exe')
    def test_run_application_reports_how_to_build_missing_runtime(self) -> None:
        preset = make_preset()
        request = RunRequest()
        context = build_context.BuildContext(request, models.LocalConfig(), make_profile(), {'debug': preset}, preset, 'windows')
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        with mock.patch.object(runtime_program, 'runtime_executable_path', return_value=Path('missing/DurinEditor.exe')), pytest.raises(DevToolError, match='was not found'):
            build_runtime.run_application(context, output)
    def test_run_application_supplies_editor_relaunch_request(self, tmp_path) -> None:
        preset = make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        root = tmp_path
        project = root / '示例 Project' / 'Example.dproject'
        project.parent.mkdir()
        project.touch()
        request = RunRequest(
            project_path=project.resolve(), run_arguments=("--exit-after-ticks=3", "argument with spaces"),
        )
        context = build_context.BuildContext(
            request, models.LocalConfig(), make_profile(), {"debug": preset}, preset, "windows",
        )
        executable = root / 'DurinEditor.exe'
        executable.touch()
        with mock.patch.object(runtime_program, 'runtime_executable_path', return_value=executable), mock.patch.object(runtime_program, 'run_command') as run:
            build_runtime.run_application(context, output)
        command = run.call_args.args[0]
        assert command[0] == str(executable)
        assert {f"--project={project.resolve()}", *request.run_arguments} <= set(command)
        assert any(arg.startswith("--relaunch-request=") for arg in command)


def mac_context(root: Path, variant: str) -> build_context.BuildContext:
    preset = make_preset(runtime_variant=variant)
    profile = replace(make_profile(), host="macos", platform="MacOS", test_executable_suffix="")
    request = RunRequest(run_arguments=("argument with spaces",))
    return build_context.BuildContext(
        request, models.LocalConfig(), profile, {"debug": preset}, preset, "macos",
        repository=RepositoryContext.load().at_root(root),
    )


@pytest.mark.skipif(os.name == "nt", reason="macOS bundle creation requires POSIX symlinks")
def test_mac_editor_identity_and_relaunch(tmp_path: Path) -> None:
    output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
    identities = []
    for parent in ("one", "two"):
        root = tmp_path / parent / "示例 checkout"
        context = mac_context(root, "DurinEditor")
        binary = build_runtime.runtime_executable_path(context.profile, context.preset, root=root)
        binary.parent.mkdir(parents=True)
        binary.touch()
        commands = []

        def launch(command, **kwargs):
            commands.append(command)
            if len(commands) == 1:
                request = Path(command[-1].removeprefix("--relaunch-request="))
                request.write_text(json.dumps(["--project=Next Project.dproject"]), encoding="utf-8")

        with mock.patch.object(runtime_program, "run_command", side_effect=launch):
            build_runtime.run_application(context, output)
            binary.unlink()
            binary.write_bytes(b"rebuilt")
            build_runtime.run_application(context, output)
        assert [args[1:-1] for args in commands] == [
            ["argument with spaces"], ["--project=Next Project.dproject"], ["argument with spaces"]
        ]
        entry = Path(commands[0][0])
        assert all(Path(args[0]) == entry for args in commands)
        assert entry.resolve() == binary.resolve()
        bundle = entry.parents[2]
        assert bundle.suffix == ".app"
        info = plistlib.loads((bundle / "Contents/Info.plist").read_bytes())
        assert entry == bundle / "Contents/MacOS" / info["CFBundleExecutable"]
        assert info["CFBundlePackageType"] == "APPL"
        identities.append(info["CFBundleIdentifier"])
    assert identities[0] != identities[1]


def test_mac_game_runs_directly(tmp_path: Path) -> None:
    context = mac_context(tmp_path, "DurinGame")
    binary = build_runtime.runtime_executable_path(context.profile, context.preset, root=tmp_path)
    binary.parent.mkdir(parents=True)
    binary.touch()
    with mock.patch.object(runtime_program, "run_command") as run:
        build_runtime.run_application(context, BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO()))
    assert run.call_args.args[0][0] == str(binary)
    assert "--source-game" in run.call_args.args[0]
