from . import build_request_fixtures as request_fixtures
import pytest
import io
from pathlib import Path
from unittest import mock
from durin_dev_tool.build import build_context, models
from durin_dev_tool.build import runtime as build_runtime
from durin_dev_tool import runtime_program
from durin_dev_tool.build.output import BuildOutput
from durin_dev_tool.errors import DevToolError


class TestCore:
    make_profile = staticmethod(request_fixtures.make_profile)
    make_preset = staticmethod(request_fixtures.make_preset)

    def test_runtime_path_uses_runtime_variant_and_configuration(self) -> None:
        preset = self.make_preset()
        values = dict(preset.values)
        cache = dict(values['cacheVariables'])
        cache['CMAKE_BUILD_TYPE'] = 'Release'
        preset = models.ConfigurePreset('release', {**values, 'cacheVariables': cache})
        path = build_runtime.runtime_executable_path(self.make_profile(), preset, root=Path('repo'))
        assert path == Path('repo/Engine/Binaries/Win64/Release/Runtime/DurinEditor/DurinEditor.exe')
    def test_run_application_reports_how_to_build_missing_runtime(self) -> None:
        preset = self.make_preset()
        request = request_fixtures.command_request(models.Action.RUN, options=request_fixtures.RunActionOptions())
        context = build_context.BuildContext(request, models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows')
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        with mock.patch.object(runtime_program, 'runtime_executable_path', return_value=Path('missing/DurinEditor.exe')), pytest.raises(DevToolError, match='was not found'):
            build_runtime.run_application(context, output)
    def test_run_application_supplies_editor_relaunch_request(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        preset = self.make_preset()
        output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
        directory = tmp_path_factory.mktemp('case')
        root = Path(directory)
        project = root / '示例 Project' / 'Example.dproject'
        project.parent.mkdir()
        project.touch()
        context = build_context.BuildContext(request_fixtures.command_request(models.Action.RUN, options=request_fixtures.RunActionOptions(project_path=project.resolve(), arguments=('--exit-after-ticks=3', 'argument with spaces'))), models.LocalConfig(), self.make_profile(), {'debug': preset}, preset, 'windows')
        executable = root / 'DurinEditor.exe'
        executable.touch()
        with mock.patch.object(runtime_program, 'runtime_executable_path', return_value=executable), mock.patch.object(runtime_program, 'run_command') as run:
            build_runtime.run_application(context, output)
        assert run.call_args.args[0][:-1] == [str(executable), f'--project={project.resolve()}', '--exit-after-ticks=3', 'argument with spaces']
        assert run.call_args.args[0][-1].startswith('--relaunch-request=')
        assert run.call_args.kwargs['finish_output_on_exit']
        assert not run.call_args.kwargs['show_heartbeat']
        assert run.call_args.kwargs['colorize_log_levels']
