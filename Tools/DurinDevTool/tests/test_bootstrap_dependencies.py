import pytest
import io
import json
import os
import shutil
import sys
import zipfile
from pathlib import Path
from unittest import mock
REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
from durin_dev_tool.bootstrap import dependency_service, handler, installer as dependency_installer, manifests as dependency_manifests, sources as dependency_sources
from durin_dev_tool.bootstrap.models import BootstrapError, DependencyRequest
from durin_dev_tool.context import CommandIO, RepositoryContext

REPOSITORY = RepositoryContext.load(REPOSITORY_ROOT)

class TestThirdPartyBootstrap:

    def test_named_dependencies_are_deduplicated_and_comma_lists_are_rejected(self) -> None:
        selected = dependency_manifests.select_manifests(
            self.make_manifests(), DependencyRequest(libraries=('tracy', 'normal', 'tracy')),
        )
        assert [manifest['name'] for manifest in selected] == ['tracy', 'normal']
        with pytest.raises(BootstrapError, match='Unknown third-party libraries'):
            dependency_manifests.select_manifests(
                self.make_manifests(), DependencyRequest(libraries=('tracy,normal',)),
            )

    @pytest.mark.parametrize('config,expected', [('debug', 'Debug'), ('release', 'Release'), ('all', 'All')])
    def test_dependency_cli_normalizes_selection_at_the_boundary(self, config, expected) -> None:
        from durin_dev_tool.registry import CommandRegistry
        from durin_dev_tool.bootstrap import application
        registry = CommandRegistry()
        spec, namespace = registry.parse(['dependency', 'prepare', 'tracy', '--config', config, 'tracy-tools'])
        with mock.patch.object(application, 'prepare_dependency_plan') as prepare:
            assert registry.execute(spec, namespace, repository_root=REPOSITORY_ROOT,
                                    stdout=io.StringIO(), stderr=io.StringIO()) == 0
        request = prepare.call_args.args[1]
        assert request.libraries == ('tracy', 'tracy-tools')
        assert request.config == expected

    @staticmethod
    def make_manifests() -> list[dict[str, object]]:
        return [{'name': 'normal', 'kind': 'direct_source', 'source_dir': 'normal', 'source': {'type': 'git', 'tag': 'v1'}}, {'name': 'tests', 'kind': 'direct_source', 'test_only': True, 'source_dir': 'tests', 'source': {'type': 'git', 'tag': 'v1'}}, {'name': 'tracy', 'kind': 'direct_source', 'development_only': True, 'source_dir': 'tracy', 'source': {'type': 'git', 'tag': 'v0.14.1'}}, {'name': 'tracy-tools', 'kind': 'tool_package', 'development_only': True, 'allow_unsupported_platform': True, 'source_dir': 'tracy-tools', 'source': {'type': 'archive', 'platforms': {'Win64': {'url': 'https://example.invalid/tracy-tools.zip', 'archive_name': 'tracy-tools.zip', 'required_files': ['tracy-profiler.exe']}}}}]

    def test_all_excludes_development_dependencies_by_default(self) -> None:
        selected = dependency_manifests.select_manifests(self.make_manifests(), DependencyRequest(use_all=True))
        assert [manifest['name'] for manifest in selected] == ['normal']

    def test_all_can_include_development_and_test_dependencies(self) -> None:
        selected = dependency_manifests.select_manifests(self.make_manifests(), DependencyRequest(use_all=True, with_tests=True, with_development=True))
        assert [manifest['name'] for manifest in selected] == ['normal', 'tests', 'tracy', 'tracy-tools']

    def test_dependency_plan_records_only_install_configurations(self) -> None:
        plan = dependency_manifests.plan_dependencies(
            self.make_manifests(),
            DependencyRequest(use_all=True, config='All'),
        )
        assert [(item.name, item.configurations) for item in plan] == [('normal', ())]

    def test_missing_platform_entries_are_enumerated_without_inventing_artifacts(self) -> None:
        manifest = {
            'name': 'slang',
            'kind': 'prebuilt_sdk',
            'source_dir': 'slang',
            'source': {'type': 'archive', 'platforms': {'Win64': {}}},
            'required_files_by_platform': {'Win64': ['bin/slang.dll']},
        }
        assert dependency_manifests.missing_platform_entries([manifest], 'MacOS') == (
            'slang: source.platforms.MacOS, required_files_by_platform.MacOS',
        )

    def test_explicit_development_dependency_preserves_requested_order(self) -> None:
        selected = dependency_manifests.select_manifests(self.make_manifests(), DependencyRequest(libraries=('tracy', 'normal')))
        assert [manifest['name'] for manifest in selected] == ['tracy', 'normal']

    def test_shared_install_commands_receive_toolchain_environment(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        root = Path(tmp_path_factory.mktemp('case'))
        manifest = {'name': 'library', 'kind': 'shared_install', 'cmake_dir': 'CMake', 'install_required_file_sets': {'Debug': [['include/library.h']]}}
        (root / 'CMake').mkdir()
        with mock.patch.object(dependency_sources, 'verify_any_required_file_set', side_effect=[False, True]), mock.patch.object(dependency_sources, 'run_command') as run:
            dependency_installer.install_shared_library(manifest, 'Win64', 'Debug', 'C:/cmake/bin/cmake.exe', repository=REPOSITORY.at_root(root), command_io=CommandIO.system(), environment={'PATH': 'ready'})
        assert run.call_count == 2
        assert all(call.kwargs['environment'] == {'PATH': 'ready'} for call in run.call_args_list)
        assert not run.call_args_list[0].kwargs.get('compiling')
        assert run.call_args_list[1].kwargs['compiling']

    def test_shared_install_uses_platform_specific_required_files(self) -> None:
        manifest = {
            'install_required_file_sets': {
                'Debug': [['lib/library.lib']],
            },
            'install_required_file_sets_by_platform': {
                'MacOS': {
                    'Debug': [['lib/liblibraryd.a']],
                    'Release': [['lib/liblibrary.a']],
                },
            },
        }
        assert dependency_installer.install_required_file_sets(
            manifest, 'MacOS', 'Debug'
        ) == [['lib/liblibraryd.a']]
        assert dependency_installer.install_required_file_sets(
            manifest, 'Win64', 'Debug'
        ) == [['lib/library.lib']]

    def test_platform_specific_required_files_must_cover_all_configs(self) -> None:
        manifest = {
            'name': 'library',
            'kind': 'shared_install',
            'source_dir': 'library',
            'cmake_dir': 'CMake',
            'source': {'type': 'git', 'tag': 'v1'},
            'install_required_file_sets': {
                'Debug': [['lib/library.lib']],
                'Release': [['lib/library.lib']],
            },
            'install_required_file_sets_by_platform': {
                'MacOS': {'Debug': [['lib/liblibraryd.a']]},
            },
        }
        with pytest.raises(BootstrapError, match='must define Debug and Release'):
            dependency_manifests.validate_manifests([manifest])

    def test_configured_cmake_uses_typed_local_config(
        self,
        tmp_path_factory: pytest.TempPathFactory,
    ) -> None:
        root = Path(tmp_path_factory.mktemp('case'))
        config_path = root / '.agents' / 'DevTool.user.json'
        config_path.parent.mkdir()
        config_path.write_text(
            json.dumps({'version': 1, 'cmake': {'command': 'custom-cmake'}}),
            encoding='utf-8',
        )
        with mock.patch.dict(
            dependency_service.os.environ,
            {'CMAKE_COMMAND': ''},
        ):
            assert dependency_service.configured_cmake_command(REPOSITORY.at_root(root)) == 'custom-cmake'

    def test_development_only_must_be_boolean(self) -> None:
        manifests = self.make_manifests()
        manifests[2]['development_only'] = 'yes'
        with pytest.raises(BootstrapError, match='must be a boolean'):
            dependency_manifests.validate_manifests(manifests)

    def test_complete_git_source_updates_to_changed_pinned_revision(
        self, tmp_path_factory: pytest.TempPathFactory
    ) -> None:
        root = Path(tmp_path_factory.mktemp('case'))
        source_dir = root / 'tracy'
        (source_dir / '.git').mkdir(parents=True)
        (source_dir / 'CMakeLists.txt').touch()
        manifest = {
            'name': 'tracy',
            'kind': 'direct_source',
            'source_dir': 'tracy',
            'source': {
                'type': 'git',
                'url': 'https://example.invalid/tracy.git',
                'tag': 'v0.14.1',
            },
        }
        output = io.StringIO()
        with mock.patch.object(
            dependency_sources, '_git_revision_matches', side_effect=[False, True]
        ), mock.patch.object(
            dependency_sources, '_git_output', return_value=''
        ), mock.patch.object(dependency_sources, 'run_command') as run:
            dependency_sources.ensure_git_source(
                manifest,
                REPOSITORY.at_root(root),
                CommandIO(stdout=output, stderr=output),
            )
        assert run.call_count == 2
        assert run.call_args_list[0].args[0][-3:] == ['origin', 'tag', 'v0.14.1']
        assert run.call_args_list[1].args[0][-3:] == ['checkout', '--detach', 'FETCH_HEAD']

    def test_git_source_update_preserves_local_changes(
        self, tmp_path_factory: pytest.TempPathFactory
    ) -> None:
        root = Path(tmp_path_factory.mktemp('case'))
        source_dir = root / 'tracy'
        (source_dir / '.git').mkdir(parents=True)
        (source_dir / 'CMakeLists.txt').touch()
        manifest = {
            'name': 'tracy',
            'kind': 'direct_source',
            'source_dir': 'tracy',
            'source': {
                'type': 'git',
                'url': 'https://example.invalid/tracy.git',
                'tag': 'v0.14.1',
            },
        }
        with mock.patch.object(
            dependency_sources, '_git_revision_matches', return_value=False
        ), mock.patch.object(
            dependency_sources, '_git_output', return_value='local edit'
        ), pytest.raises(BootstrapError, match='has local changes'):
            dependency_sources.ensure_git_source(
                manifest, REPOSITORY.at_root(root), CommandIO.system()
            )

    @staticmethod
    def make_tool_manifest(*, sha256: str='0' * 64) -> dict[str, object]:
        return {'name': 'tracy-tools', 'version': '0.14.1', 'kind': 'tool_package', 'development_only': True, 'allow_unsupported_platform': True, 'repair_command': 'DevTool.bat dependency prepare tracy tracy-tools', 'source_dir': 'packages/tracy-tools/0.14.1/Win64', 'source': {'type': 'archive', 'platforms': {'Win64': {'url': 'https://example.invalid/windows-0.14.1.zip', 'archive_name': 'windows-0.14.1.zip', 'sha256': sha256, 'required_files': ['tracy-profiler.exe', 'tracy-capture.exe']}}}}

    def test_archive_sha256_must_be_64_hexadecimal_digits(self) -> None:
        manifest = self.make_tool_manifest(sha256='not-a-digest')
        with pytest.raises(BootstrapError, match='64 hexadecimal digits'):
            dependency_manifests.validate_manifests([manifest])

    def test_archive_digest_mismatch_does_not_publish_package(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        manifest = self.make_tool_manifest()
        directory = tmp_path_factory.mktemp('case')
        root = Path(directory)
        archive_path = root / 'source.zip'
        with zipfile.ZipFile(archive_path, 'w') as archive:
            archive.writestr('tracy-profiler.exe', b'profiler')
            archive.writestr('tracy-capture.exe', b'capture')
        with mock.patch.object(dependency_sources.urllib.request, 'urlretrieve', side_effect=lambda _url, destination: shutil.copy2(archive_path, destination)), pytest.raises(BootstrapError, match='integrity verification failed'):
            dependency_sources.ensure_archive_source(manifest, 'Win64', REPOSITORY.at_root(root), CommandIO.system())
        assert not (root / manifest['source_dir']).exists()

    def test_archive_digest_successfully_publishes_required_files(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        directory = tmp_path_factory.mktemp('case')
        root = Path(directory)
        archive_path = root / 'source.zip'
        with zipfile.ZipFile(archive_path, 'w') as archive:
            archive.writestr('tracy-profiler.exe', b'profiler')
            archive.writestr('tracy-capture.exe', b'capture')
        manifest = self.make_tool_manifest(sha256=dependency_sources.compute_sha256(archive_path))
        with mock.patch.object(dependency_sources.urllib.request, 'urlretrieve', side_effect=lambda _url, destination: shutil.copy2(archive_path, destination)):
            dependency_installer.prepare_manifest(manifest, platform_name='Win64', configurations=['Debug', 'Release'], cmake_command='cmake', repository=REPOSITORY.at_root(root), command_io=CommandIO.system(), environment=None)
        package_dir = root / manifest['source_dir']
        assert (package_dir / 'tracy-profiler.exe').is_file()
        assert (package_dir / 'tracy-capture.exe').is_file()

    def test_prepared_archive_does_not_download_again(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        manifest = self.make_tool_manifest()
        directory = tmp_path_factory.mktemp('case')
        root = Path(directory)
        package_dir = root / manifest['source_dir']
        package_dir.mkdir(parents=True)
        for file_name in manifest['source']['platforms']['Win64']['required_files']:
            (package_dir / file_name).touch()
        with mock.patch.object(dependency_sources.urllib.request, 'urlretrieve') as urlretrieve:
            dependency_sources.ensure_archive_source(manifest, 'Win64', REPOSITORY.at_root(root), CommandIO.system())
        urlretrieve.assert_not_called()

    def test_platform_directory_and_executable_permissions_are_applied(
        self, tmp_path_factory: pytest.TempPathFactory
    ) -> None:
        root = Path(tmp_path_factory.mktemp('case'))
        archive_path = root / 'source.zip'
        executable = 'tracy-profiler.app/Contents/MacOS/tracy-profiler'
        with zipfile.ZipFile(archive_path, 'w') as archive:
            archive.writestr(executable, b'profiler')
            archive.writestr('tracy-capture', b'capture')
        manifest = self.make_tool_manifest(
            sha256=dependency_sources.compute_sha256(archive_path)
        )
        manifest['source_dirs_by_platform'] = {
            'MacOS': 'packages/tracy-tools/0.14.1/MacOS'
        }
        manifest['source']['platforms']['MacOS'] = {
            'url': 'https://example.invalid/macos-0.14.1.zip',
            'archive_name': 'macos-0.14.1.zip',
            'sha256': dependency_sources.compute_sha256(archive_path),
            'required_files': [executable],
            'executable_files': [executable],
        }
        with mock.patch.object(
            dependency_sources.urllib.request,
            'urlretrieve',
            side_effect=lambda _url, destination: shutil.copy2(archive_path, destination),
        ), mock.patch.object(Path, 'chmod', autospec=True, side_effect=Path.chmod) as chmod:
            dependency_sources.ensure_archive_source(
                manifest, 'MacOS', REPOSITORY.at_root(root), CommandIO.system()
            )
        installed = root / manifest['source_dirs_by_platform']['MacOS'] / executable
        assert installed.is_file()
        chmod.assert_any_call(installed, installed.stat().st_mode | 0o111)
        # Windows chmod only controls read-only state; POSIX persists execute bits.
        if os.name == 'posix':
            assert installed.stat().st_mode & 0o111 == 0o111

    def test_optional_tool_package_skips_unsupported_platform(self) -> None:
        manifest = self.make_tool_manifest()
        output = io.StringIO()
        with mock.patch('sys.stdout', output):
            dependency_installer.prepare_manifest(manifest, platform_name='Linux', configurations=['Debug', 'Release'], cmake_command='cmake', repository=REPOSITORY, command_io=CommandIO.system(), environment=None)
        assert 'Skipping tracy-tools' in output.getvalue()

    def test_status_query_is_read_only_and_reports_missing_files(self, tmp_path_factory: pytest.TempPathFactory) -> None:
        manifest = self.make_tool_manifest()
        directory = tmp_path_factory.mktemp('case')
        root = Path(directory)
        status = dependency_manifests.query_manifest_status(manifest, 'Win64', REPOSITORY.at_root(root))
        assert not status['prepared']
        assert status['version'] == '0.14.1'
        assert status['missing_files'] == ['tracy-profiler.exe', 'tracy-capture.exe']
        assert not (root / 'packages').exists()

class TestRelocatedManifest:

    def test_every_relocated_manifest_validates(self) -> None:
        manifests = dependency_manifests.load_manifests(REPOSITORY)
        assert manifests, "No dependency manifests were discovered."
        dependency_manifests.validate_manifests(manifests)
        names = [manifest["name"] for manifest in manifests]
        assert len(names) == len(set(names)), "Dependency manifest names must be unique."

    def test_tracy_tools_manifest_is_pinned_for_supported_hosts(self) -> None:
        manifest = next(
            item
            for item in dependency_manifests.load_manifests(REPOSITORY)
            if item['name'] == 'tracy-tools'
        )
        assert manifest['repair_command'] == 'DevTool.bat dependency prepare tracy tracy-tools'
        assert manifest['repair_commands_by_platform']['MacOS'] == './DevTool dependency prepare tracy tracy-tools'
        assert (REPOSITORY_ROOT / 'DevTool.bat').is_file()
        assert (REPOSITORY_ROOT / 'DevTool').is_file()
        source = manifest['source']['platforms']['MacOS']
        assert source['archive_name'] == 'macos-0.14.1.zip'
        assert source['sha256'] == (
            '971e2d8a742a57dc081cb2e36cc6200d565be7555c39a2f6439f9d65e2b416cb'
        )
        assert source['profiler_path'] in source['required_files']
        assert manifest['source_dirs_by_platform']['MacOS'].endswith('/0.14.1/MacOS')

    def test_slang_macos_archive_is_pinned_to_verified_arm64_sdk(self) -> None:
        manifest = next(
            item
            for item in dependency_manifests.load_manifests(REPOSITORY)
            if item['name'] == 'slang'
        )
        source = manifest['source']['platforms']['MacOS']
        assert source['archive_name'] == 'slang-2026.5.2-macos-aarch64.tar.gz'
        assert source['sha256'] == (
            'e21cac48c01fbfae100648e68f90216f881aa414678066f37cc4bc0e98ac3f6a'
        )
        required = set(source['required_files'])
        assert {
            'bin/slangc',
            'include/slang.h',
            'lib/libslang.dylib',
            'lib/libslang-compiler.0.2026.5.2.dylib',
            'lib/libslang-glslang-2026.5.2.dylib',
        } <= required
        assert manifest['required_files_by_platform']['MacOS'] == source['required_files']
