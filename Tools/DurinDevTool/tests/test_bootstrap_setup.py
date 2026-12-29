import pytest
import argparse
import io
import json
import os
import sys
from pathlib import Path
from unittest import mock
REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
from durin_dev_tool.bootstrap import agent_config, application as bootstrap_application, handler, setup, toolchain_selection
from durin_dev_tool.bootstrap.models import BootstrapError
from durin_dev_tool.build import config_io, models, selection, settings
from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool import python_environment
from durin_dev_tool.registry import CommandRegistry

REPOSITORY = RepositoryContext.load(REPOSITORY_ROOT)

class TestPythonEnvironmentLifecycle:

    @pytest.mark.parametrize('pip_available', [True, False])
    def test_existing_environment_restores_pip_only_when_needed(
        self, tmp_path: Path, pip_available: bool,
    ) -> None:
        python = setup.prepared_python_path(
            tmp_path, REPOSITORY.config.worktrees.python_environment,
        )
        python.parent.mkdir(parents=True)
        python.touch()
        (tmp_path / 'requirements.txt').write_text('', encoding='utf-8')
        completed = setup.subprocess.CompletedProcess([], 0 if pip_available else 1)
        with mock.patch.object(setup.subprocess, 'run', return_value=completed) as probe, mock.patch.object(setup, 'run_command') as run:
            assert setup.ensure_python_environment(tmp_path) == python

        assert probe.call_args.args[0] == [str(python), '-m', 'pip', '--version']
        commands = [call.args[0] for call in run.call_args_list]
        restore = [str(python), '-m', 'ensurepip', '--upgrade']
        assert (restore in commands) == (not pip_available)
        install_index = next(index for index, command in enumerate(commands) if command[1:4] == ['-m', 'pip', 'install'])
        assert install_index == len(commands) - 1
        if not pip_available:
            assert commands.index(restore) < install_index
        assert all('venv' not in command for command in commands)


@pytest.fixture
def config_template(tmp_path):
    template = tmp_path / REPOSITORY.config.paths.local_build_config_template
    template.parent.mkdir(parents=True)
    template.write_text('{"version": 1}\n', encoding="utf-8")
    return template


class TestAgentConfigLifecycle:

    def test_template_path_matches_repository_layout(self) -> None:
        assert agent_config.template_path(REPOSITORY_ROOT).is_file()

    def test_initialization_previews_then_preserves_local_edits(self, tmp_path, config_template):
        target = agent_config.ensure_agent_config(tmp_path, dry_run=True)
        assert not target.exists()
        agent_config.ensure_agent_config(tmp_path)
        assert target.read_bytes() == config_template.read_bytes()
        target.write_text("local edit", encoding="utf-8")
        agent_config.ensure_agent_config(tmp_path)
        assert target.read_text(encoding="utf-8") == "local edit"

class TestVSCodeConfigLifecycle:

    def test_initialize_copies_only_missing_files(self, tmp_path):
        template_directory = tmp_path / REPOSITORY.config.paths.vscode_templates
        template_directory.mkdir(parents=True)
        for file_name in setup.VSCODE_TEMPLATE_FILES:
            (template_directory / file_name).write_text(
                f'template {file_name}\n',
                encoding='utf-8',
            )

        vscode = tmp_path / '.vscode'
        vscode.mkdir()
        settings = vscode / 'settings.json'
        settings.write_text('local settings\n', encoding='utf-8')

        launch = {'version': '0.2.0', 'configurations': [{'name': 'generated'}]}
        with mock.patch.object(setup, 'generate_vscode_launch_configuration', return_value=launch):
            assert setup.ensure_vscode_configuration(tmp_path) == vscode

        assert settings.read_text(encoding='utf-8') == 'local settings\n'
        assert json.loads((vscode / 'launch.json').read_text(encoding='utf-8')) == launch
        assert (vscode / 'extensions.json').read_text(encoding='utf-8') == 'template extensions.json\n'

        local = vscode / "launch.json"
        local.write_text("local launch", encoding="utf-8")
        setup.ensure_vscode_configuration(tmp_path)
        assert local.read_text(encoding="utf-8") == "local launch"

    def test_missing_template_does_not_create_target_directory(self, tmp_path) -> None:
        with pytest.raises(BootstrapError, match='templates are missing'):
            setup.ensure_vscode_configuration(tmp_path)
        assert not (tmp_path / '.vscode').exists()

    @pytest.mark.parametrize('profile_name', ['windows-msvc-x64', 'macos-xcode-arm64'])
    def test_launch_configuration_matches_registered_presets(self, profile_name: str) -> None:
        paths = settings.BuildPaths.from_repository(REPOSITORY)
        profile = config_io.load_profiles(paths.profile_file)[profile_name]
        presets = config_io.load_configure_presets(paths.preset_file)
        with mock.patch.object(setup, 'load_local_config', return_value=models.LocalConfig()):
            launch = setup.generate_vscode_launch_configuration(
                REPOSITORY_ROOT, current_host=profile.host, environment={},
            )
        configurations = launch['configurations']
        assert tuple(item['name'] for item in configurations) == profile.presets
        for item in configurations:
            preset = presets[item['name']]
            variant = selection.preset_cache_string(preset, 'DURIN_RUNTIME_VARIANT')
            build_type = selection.preset_cache_string(preset, 'CMAKE_BUILD_TYPE')
            binary = variant + ('.exe' if profile.host == 'windows' else '')
            assert item['program'] == (
                '${workspaceFolder}/Engine/Binaries/'
                f'{profile.platform}/{build_type}/Runtime/{variant}/{binary}'
            )
            assert item['request'] == 'launch'
            assert item['cwd'] == '${workspaceFolder}'
            assert item['stopAtEntry'] is False
            assert item['console'] == 'integratedTerminal'
            if profile.host == 'macos':
                assert item['type'] == 'cppdbg'
                assert item['MIMode'] == 'lldb'
            else:
                assert item['type'] == 'cppvsdbg'
            if variant == 'DurinGame':
                assert item['args'] == [
                    '--source-game', '--engine-root=${workspaceFolder}/Engine',
                    '--project=${workspaceFolder}/' + REPOSITORY.config.paths.default_game_project.as_posix(),
                ]
            else:
                assert 'args' not in item


@pytest.fixture
def registry():
    return CommandRegistry()


class TestBootstrapRegistry:

    def test_bootstrap_commands_are_available_without_prepared_environment(self, registry) -> None:
        commands = (['setup'], ['dependency', 'prepare', 'tracy'], ['dependency', 'validate'], ['worktree', 'list'], ['worktree', 'add', 'feature'], ['worktree', 'prepare'], ['worktree', 'remove', 'feature'])
        for arguments in commands:
            specification, _ = registry.parse(arguments)
            assert not specification.required_modules

    def test_setup_check_is_read_only_and_does_not_restart_the_shell(self, registry, tmp_path):
        repository = REPOSITORY.at_root(tmp_path)
        specification, namespace = registry.parse(["setup", "--check"])
        config = tmp_path / '.agents/DevTool.user.json'
        config.parent.mkdir()
        original = b'{"version": 1, "build": {"parallelJobs": 7}}'
        config.write_bytes(original)
        selection = toolchain_selection.ToolchainSelection('cmake', None, (), {})
        output = io.StringIO()
        with (
            mock.patch.object(setup, "select_setup_toolchain", return_value=selection),
            mock.patch.object(setup, "validate_prerequisites"),
            mock.patch.object(handler, "restart_prepared_shell") as restart,
        ):
            assert registry.execute(
                specification, namespace, repository_context=repository,
                stdout=output, stderr=io.StringIO(), session_state={},
            ) == 0
        restart.assert_not_called()
        assert config.read_bytes() == original
        assert sorted(path.relative_to(tmp_path).as_posix() for path in tmp_path.rglob('*')) == ['.agents', '.agents/DevTool.user.json']
        assert 'Template:' in output.getvalue() and 'Schema:' in output.getvalue()

    def test_check_rejects_invalid_config_before_toolchain_discovery(self, tmp_path) -> None:
        config = tmp_path / '.agents/DevTool.user.json'
        config.parent.mkdir()
        config.write_text('{"version": 2}', encoding='utf-8')
        output = io.StringIO()
        with mock.patch('durin_dev_tool.bootstrap.toolchain_setup.visual_studio_candidates') as discover, pytest.raises(setup.DevToolError):
            setup.check_setup_configuration(RepositoryContext.load().at_root(tmp_path), CommandIO(output, io.StringIO()))
        discover.assert_not_called()
        assert 'Schema:' in output.getvalue()
        assert config.read_text(encoding='utf-8') == '{"version": 2}'

    def test_dependency_prepare_requires_exactly_one_selection_mode(self, registry) -> None:
        for arguments in (['dependency', 'prepare'], ['dependency', 'prepare', '--all', 'tracy']):
            specification, namespace = registry.parse(arguments)
            with pytest.raises(BootstrapError, match='dependency names or --all'):
                registry.execute(specification, namespace, repository_root=REPOSITORY_ROOT, stdout=io.StringIO(), stderr=io.StringIO())

    def test_worktree_add_rejects_conflicting_modes(self, registry) -> None:
        specification, namespace = registry.parse(['worktree', 'add', 'feature', '--branch', 'topic', '--detach'])
        with pytest.raises(Exception, match='cannot be used together'):
            registry.execute(specification, namespace, repository_root=REPOSITORY_ROOT, stdout=io.StringIO(), stderr=io.StringIO())

class TestSetupOrchestration:

    @pytest.mark.parametrize("color, tty, styled", [
        ("auto", True, True), ("auto", False, False), ("never", True, False), ("always", False, True),
    ])
    def test_setup_color_policy(self, registry, color, tty, styled):
        stream = io.StringIO()
        stream.isatty = lambda: tty

        def setup_complete(repository, command_io, **kwargs):
            command_io.out("Durin setup completed successfully.")

        with (
            mock.patch.dict(os.environ, {} if tty else {"NO_COLOR": "1", "TERM": "dumb"}, clear=True),
            mock.patch.object(handler, "_enable_virtual_terminal", return_value=True),
            mock.patch.object(bootstrap_application, "setup_checkout", setup_complete),
        ):
            spec, args = registry.parse(["setup", "--color", color])
            registry.execute(spec, args, repository_context=REPOSITORY, stdout=stream, stderr=io.StringIO())
        assert "completed successfully" in stream.getvalue()
        assert ("\x1b[" in stream.getvalue()) == styled

    def test_failed_preflight_leaves_checkout_untouched(self, tmp_path):
        selection = toolchain_selection.ToolchainSelection('cmake', None, (), {})
        with (
            mock.patch.object(setup, 'select_setup_toolchain', return_value=selection),
            mock.patch.object(setup, 'validate_prerequisites', side_effect=BootstrapError('bad compiler')),
            mock.patch.object(setup.ninja, 'ensure_installed') as install,
            pytest.raises(BootstrapError, match='bad compiler'),
        ):
            setup.setup_repository(tmp_path)
        install.assert_not_called()
        assert not list(tmp_path.iterdir())

    def test_linked_worktree_setup_points_only_to_unified_prepare(self, tmp_path) -> None:
        (tmp_path / '.git').write_text('gitdir: elsewhere', encoding='utf-8')
        with pytest.raises(BootstrapError, match='DevTool worktree prepare') as raised:
            setup.setup_repository(tmp_path)
        assert 'WorktreeTool' not in str(raised.value)

    @pytest.mark.parametrize('skip_tools', [False, True])
    def test_setup_prepares_development_tools_unless_skipped(self, registry, tmp_path, config_template, skip_tools):
        python = tmp_path / ".venv/Scripts/python.exe"
        selection = toolchain_selection.ToolchainSelection("cmake", None, (), {})
        with (
            mock.patch.object(setup, "prepare_setup", return_value=selection),
            mock.patch.object(setup.ninja, "ensure_installed"),
            mock.patch.object(setup, "ensure_vscode_configuration"),
            mock.patch.object(setup, "ensure_python_environment", return_value=python),
            mock.patch.object(setup, "run_command") as run,
        ):
            arguments = ["setup", "--non-interactive"]
            if skip_tools:
                arguments.append("--skip-development-tools")
            assert registry.execute(
                *registry.parse(arguments), repository_context=REPOSITORY.at_root(tmp_path),
                stdout=io.StringIO(), stderr=io.StringIO(),
            ) == 0
        if skip_tools:
            run.assert_not_called()
        else:
            command = run.call_args.args[0]
            assert command[0] == str(python)
            assert {"dependency", "prepare", "tracy-tools"} <= set(command)

    def test_development_tool_installation_failure_is_reported(self) -> None:
        with mock.patch.object(setup.subprocess, 'run', return_value=mock.Mock(returncode=1)):
            with pytest.raises(BootstrapError, match='Command failed'):
                setup.ensure_development_tools(
                    RepositoryContext.load(), Path('prepared/python'),
                    CommandIO(stdout=io.StringIO(), stderr=io.StringIO()),
                )

    def test_successful_system_python_setup_restarts_interactive_shell(self) -> None:
        namespace = argparse.Namespace(bootstrap_action='setup')
        session: dict[str, object] = {}
        prepared_python = Path(sys.executable).with_name('prepared-python.exe')
        completed = mock.Mock(returncode=0)
        with mock.patch.object(bootstrap_application, 'setup_checkout', return_value=prepared_python), mock.patch.object(python_environment, 'prepared_environment_is_active', return_value=False), mock.patch.object(python_environment.subprocess, 'run', return_value=completed) as run:
            result = handler.run(namespace, repository_root=REPOSITORY_ROOT, stdout=io.StringIO(), stderr=io.StringIO(), session_state=session)
        assert result == 0
        assert session['exit_requested']
        assert run.call_args.args[0][0] == str(prepared_python)
        assert run.call_args.args[0][-1] == 'shell'
