"""Configuration-first selection validates candidates before offering text choices."""

import io
import os
import subprocess
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool import toolchain
from durin_dev_tool.bootstrap import preflight, toolchain_setup as wizard
from durin_dev_tool.bootstrap.models import BootstrapError
from durin_dev_tool.context import CommandIO, RepositoryContext


@pytest.fixture
def command_io():
    return CommandIO(io.StringIO(), io.StringIO())


def make_script(root):
    script = root / 'Common7/Tools/VsDevCmd.bat'
    script.parent.mkdir(parents=True)
    script.touch()
    return script


def test_vswhere_lists_all_cpp_installations_in_order(tmp_path):
    vswhere = tmp_path / 'Microsoft Visual Studio/Installer/vswhere.exe'
    vswhere.parent.mkdir(parents=True)
    vswhere.touch()
    first = make_script(tmp_path / 'new VS')
    second = make_script(tmp_path / 'older VS')
    completed = subprocess.CompletedProcess([], 0, f'{first.parents[2]}\n{tmp_path / "incomplete"}\n{second.parents[2]}\n', '')
    with mock.patch.object(toolchain, '_program_files_roots', return_value=(tmp_path,)), mock.patch.object(toolchain.subprocess, 'run', return_value=completed) as run:
        assert toolchain.find_vsdevcmds({}) == (first, second)
    arguments = run.call_args.args[0]
    assert '-sort' in arguments and '-latest' not in arguments
    assert 'Microsoft.VisualStudio.Component.VC.Tools.x86.x64' in arguments


def test_vs_candidates_deduplicate(tmp_path, command_io):
    script = make_script(tmp_path / 'VS')
    with mock.patch.object(wizard, 'find_vsdevcmds', return_value=(script, script)):
        assert wizard.visual_studio_candidates(command_io) == (wizard.Candidate(script, 'Visual Studio installation'),)


def test_cmake_candidates_include_vs_and_every_path_installation(tmp_path):
    script = make_script(tmp_path / 'VS')
    bundled = script.parents[2] / 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
    first = tmp_path / 'one/cmake.exe'
    second = tmp_path / 'two/cmake.exe'
    for path in (bundled, first, second):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    environment = {'Path': os.pathsep.join(map(str, (first.parent, second.parent, first.parent)))}
    candidates = wizard.cmake_candidates(script, environment)
    assert [candidate.path for candidate in candidates] == [bundled, first, second]
    assert [candidate.source for candidate in candidates] == ['selected Visual Studio', 'PATH', 'PATH']


def test_custom_environment_script_uses_reported_vs_installation(tmp_path):
    installation = tmp_path / 'VS'
    bundled = installation / 'Common7/IDE/CommonExtensions/Microsoft/CMake/CMake/bin/cmake.exe'
    bundled.parent.mkdir(parents=True)
    bundled.touch()
    with mock.patch.dict(os.environ, {}, clear=True):
        candidates = wizard.cmake_candidates(Path('custom.bat'), {'VSINSTALLDIR': str(installation)})
        assert [candidate.path for candidate in candidates] == [bundled]
        assert wizard.cmake_candidates(Path('custom.bat'), {}) == ()


def component(command_io, discover, validate, *, interactive=True, preferred=None, directory=False):
    return wizard._select_component('Tool', discover, validate, command_io,
                                    preferred=preferred, interactive=interactive, field='test.field', directory=directory)


def test_multiple_valid_candidates_require_an_explicit_number(tmp_path, command_io):
    candidates = [wizard.Candidate(tmp_path / name, 'PATH') for name in ('first', 'second')]
    with mock.patch('builtins.input', side_effect=['', '0', '99', '2']):
        assert component(command_io, lambda: candidates, lambda path: path) == tmp_path / 'second'
    assert 'Usable Tool candidates' in command_io.stdout.getvalue()


@pytest.mark.parametrize('count', [0, 2])
def test_noninteractive_missing_or_ambiguous_candidates_are_actionable(tmp_path, command_io, count):
    candidates = [wizard.Candidate(tmp_path / str(number), 'PATH') for number in range(count)]
    with mock.patch('builtins.input', side_effect=AssertionError('must not prompt')), pytest.raises(BootstrapError, match='test.field') as raised:
        component(command_io, lambda: candidates, str, interactive=False)
    assert 'setup --check' in str(raised.value)


def test_valid_explicit_configuration_bypasses_discovery(tmp_path, command_io):
    preferred = wizard.Candidate(tmp_path / 'configured', 'configuration')
    discover = mock.Mock(side_effect=AssertionError('must not discover'))
    with mock.patch('builtins.input', side_effect=AssertionError('must not prompt')):
        assert component(command_io, discover, str, preferred=preferred) == str(preferred.path)


def test_eof_is_actionable_and_does_not_loop(command_io):
    with mock.patch('builtins.input', side_effect=EOFError), pytest.raises(BootstrapError, match='setup --check'):
        component(command_io, lambda: (), str)


@pytest.fixture
def discovered_vs(tmp_path, monkeypatch):
    script = make_script(tmp_path / "VS")
    candidate = wizard.Candidate(script, "installation")
    monkeypatch.setattr(wizard, "visual_studio_candidates", lambda *_: (candidate,))
    monkeypatch.setattr(wizard, "capture_windows_environment", lambda *_: {})
    return script


def test_discovered_vs_arguments_and_cmake_override(tmp_path, command_io, discovered_vs, monkeypatch):
    override = tmp_path / "override.exe"
    override.touch(mode=0o755)
    arguments = ("-arch=x64", "-vcvars_ver=14.44")
    monkeypatch.setenv("CMAKE_COMMAND", str(override))
    monkeypatch.setattr(preflight, "check_msvc_version", lambda *_: None)
    monkeypatch.setattr(wizard, "check_cmake", lambda *args, **kwargs: None)
    selected = wizard.select_windows_toolchain(
        RepositoryContext.load().at_root(tmp_path), command_io, configured_script=None,
        configured_cmake="saved.exe", configured_arguments=arguments, interactive=False,
    )
    assert selected.environment_script == discovered_vs
    assert selected.environment_arguments == arguments
    assert selected.cmake_command == str(override)


def test_invalid_compiler_is_excluded(tmp_path, command_io, discovered_vs, monkeypatch):
    monkeypatch.setattr(preflight, "check_msvc_version", lambda *_: "MSVC too old")
    with pytest.raises(BootstrapError, match="No usable candidate"):
        wizard.select_windows_toolchain(
            RepositoryContext.load().at_root(tmp_path), command_io, configured_script=None,
            configured_cmake="", configured_arguments=[], interactive=False,
        )
