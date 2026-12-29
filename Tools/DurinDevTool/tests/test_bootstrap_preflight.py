import pytest
import json
import os
import subprocess
from pathlib import Path
from unittest import mock
REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
from durin_dev_tool.bootstrap import agent_config, preflight, setup, toolchain_selection
from durin_dev_tool.context import RepositoryContext
from durin_dev_tool import toolchain

REPOSITORY = RepositoryContext.load(REPOSITORY_ROOT)

class TestSetupPreflight:

    def test_independent_preflight_still_checks_the_complete_toolchain(self) -> None:
        selection = toolchain_selection.ToolchainSelection('cmake', None, (), {})
        with mock.patch.object(preflight, 'find_command', return_value='git'), mock.patch.object(preflight, 'check_windows_long_paths', return_value=None), mock.patch.object(preflight, 'check_cmake', return_value='bad CMake'), mock.patch.object(preflight, 'check_msvc_version', return_value='bad MSVC'), mock.patch.object(preflight, 'check_windows_vulkan_sdk', return_value=None):
            errors = preflight.collect_errors(REPOSITORY_ROOT, selection=selection, current_platform='win32')
        assert 'bad CMake' in errors and 'bad MSVC' in errors
        assert not any('Ninja' in error for error in errors)

    def test_toolchain_checks_cannot_be_skipped_without_a_selection(self) -> None:
        with pytest.raises(ValueError, match='checked toolchain selection'):
            preflight.collect_errors(REPOSITORY_ROOT, toolchain_checked=True)

    def test_windows_long_paths_policy_error_is_actionable(self) -> None:
        with mock.patch.object(preflight, 'read_windows_long_paths_enabled', return_value=False):
            error = preflight.check_windows_long_paths()
        assert 'LongPathsEnabled' in (error or '')
        assert 'Enable Win32 long paths' in (error or '')
        assert 'never changes machine policy' in (error or '')

    def test_windows_long_paths_policy_accepts_enabled_host(self) -> None:
        with mock.patch.object(preflight, 'read_windows_long_paths_enabled', return_value=True):
            assert preflight.check_windows_long_paths() is None

    def test_cmake_minimum_version_is_checked(
        self,
        tmp_path,
    ) -> None:
        completed = subprocess.CompletedProcess(['cmake', '--version'], 0, 'cmake version 3.23.5\n', '')
        with mock.patch.object(preflight, 'find_command', return_value='cmake'), mock.patch.object(preflight.subprocess, 'run', return_value=completed):
            error = preflight.check_cmake(tmp_path)
        assert 'requires 3.24 or newer' in (error or '')

    def test_cmake_lookup_passes_case_insensitive_environment_path(self) -> None:
        with mock.patch.object(toolchain.shutil, 'which', return_value='cmake') as which:
            assert toolchain.find_command('cmake', {'Path': 'custom-path'}) == 'cmake'
        which.assert_called_once_with('cmake', path='custom-path')

    def test_macos_setup_automatically_uses_valid_toolchain(self, tmp_path) -> None:
        selection = toolchain_selection.ToolchainSelection('C:/cmake/bin/cmake.exe', tmp_path / 'VsDevCmd.bat', ('-arch=x64',), {'PATH': 'ready'})
        with mock.patch.object(setup.sys, 'platform', 'darwin'), mock.patch.object(setup, 'resolve_toolchain', return_value=selection), mock.patch('builtins.input', side_effect=AssertionError('must not prompt')):
            assert setup.select_setup_toolchain(tmp_path, interactive=True) == selection

    @pytest.mark.parametrize("inherit", [False, True])
    def test_toolchain_config_preserves_other_settings(self, tmp_path, inherit):
        config = tmp_path / ".agents/DevTool.user.json"
        config.parent.mkdir()
        config.write_text(json.dumps({"version": 1, "build": {"parallelJobs": 8}}), encoding="utf-8")
        script = None if inherit else tmp_path / "VsDevCmd.bat"
        arguments = [] if inherit else ["-arch=x64"]
        cmake = "/opt/homebrew/bin/cmake" if inherit else "C:/cmake/bin/cmake.exe"
        agent_config.save_toolchain_config(
            tmp_path, cmake_command=cmake, environment_script=script, environment_arguments=arguments,
        )
        saved = json.loads(config.read_text(encoding="utf-8"))
        assert saved["build"]["parallelJobs"] == 8
        assert saved["cmake"]["command"] == cmake
        assert saved["toolchain"]["environmentScript"] == (None if inherit else script.as_posix())
        assert saved["toolchain"]["environmentArguments"] == arguments

    def test_vswhere_lookup_uses_registry_when_program_files_environment_is_missing(
        self,
        tmp_path,
    ) -> None:
        if os.name != 'nt':
            pytest.skip('Visual Studio discovery is Windows-only')
        vswhere = tmp_path / 'Microsoft Visual Studio' / 'Installer' / 'vswhere.exe'
        vswhere.parent.mkdir(parents=True)
        vswhere.touch()
        installation = tmp_path / 'Visual Studio' / 'Enterprise'
        script = installation / 'Common7' / 'Tools' / 'VsDevCmd.bat'
        script.parent.mkdir(parents=True)
        script.touch()

        fake_winreg = mock.MagicMock(
            HKEY_LOCAL_MACHINE=object(),
            KEY_READ=1,
            KEY_WOW64_64KEY=2,
            KEY_WOW64_32KEY=4,
        )
        fake_winreg.OpenKey.return_value.__enter__.return_value = object()

        def query_value(_key: object, value_name: str) -> tuple[str, int]:
            if value_name == 'ProgramFilesDir (x86)':
                return str(tmp_path), 1
            raise OSError

        fake_winreg.QueryValueEx.side_effect = query_value
        completed = subprocess.CompletedProcess([], 0, f'{installation}\n', '')
        with mock.patch.dict(os.sys.modules, {'winreg': fake_winreg}), mock.patch.object(toolchain.subprocess, 'run', return_value=completed):
            assert toolchain.find_vsdevcmd({}) == script

    def test_visual_studio_environment_override_is_loaded_from_agent_config(self, tmp_path) -> None:
        config = tmp_path / '.agents' / 'DevTool.user.json'
        config.parent.mkdir(parents=True)
        config.write_text(json.dumps({'version': 1, 'toolchain': {'environmentScript': str(tmp_path / 'toolchain/VsDevCmd.bat'), 'environmentArguments': ['-arch=x64', '-host_arch=x64']}}), encoding='utf-8')
        script, arguments = toolchain_selection.configured_visual_studio_environment(tmp_path)
        assert script == (tmp_path / 'toolchain/VsDevCmd.bat').resolve()
        assert arguments == ['-arch=x64', '-host_arch=x64']

    def test_vulkan_sdk_check_reports_every_required_file(self, tmp_path) -> None:
        error = preflight.check_windows_vulkan_sdk(
            {'VULKAN_SDK': tmp_path}
        )
        assert 'vulkan.h' in (error or '')
        assert 'vk_mem_alloc.h' in (error or '')
        assert 'vulkan-1.lib' in (error or '')

    @pytest.mark.parametrize("legacy_sdk", [False, True])
    def test_macos_setup_uses_only_the_host_toolchain(self, tmp_path, legacy_sdk) -> None:
        environment = {"PATH": "/toolchain/bin"}
        if legacy_sdk:
            sdk = tmp_path / "macOS"
            sdk.mkdir()
            (tmp_path / "setup-env.sh").write_text("exit 1", encoding="utf-8")
            environment["VULKAN_SDK"] = str(sdk)
        with mock.patch.object(toolchain_selection.sys, 'platform', 'darwin'), mock.patch.dict(
            toolchain_selection.os.environ, environment, clear=True
        ), mock.patch.object(
            toolchain_selection,
            'configured_visual_studio_environment',
            return_value=(None, []),
        ), mock.patch.object(
            toolchain_selection, 'resolve_cmake_executable', return_value='/toolchain/bin/cmake'
        ):
            selection = toolchain_selection.select_toolchain(REPOSITORY_ROOT)
        assert selection.environment_script is None
        assert selection.environment_arguments == ()
        assert selection.environment == environment
        with mock.patch.object(preflight, "find_command", return_value="git"), mock.patch.object(
            preflight, "check_macos_xcode", return_value=None
        ), mock.patch.object(preflight, "check_apple_clang", return_value=None):
            assert preflight.collect_errors(
                REPOSITORY_ROOT, selection=selection, current_platform="darwin",
                machine="arm64", toolchain_checked=True,
            ) == []

    def test_macos_architecture_rejects_non_arm64(self) -> None:
        assert preflight.check_macos_architecture('arm64') is None
        assert 'Apple Silicon arm64' in (preflight.check_macos_architecture('x86_64') or '')

    def test_old_msvc_toolset_has_actionable_version_error(self) -> None:
        environment = {'PATH': 'tools', 'VCTOOLSVERSION': '14.43.34808'}
        with mock.patch.object(preflight, 'find_command', return_value='cl.exe'):
            error = preflight.check_msvc_version(environment)
        assert 'requires 14.44 or newer' in (error or '')
        assert 'std::format_string' in (error or '')
