import pytest
from .build_request_fixtures import make_profile, make_preset
from durin_dev_tool.build import errors, models
from durin_dev_tool.build import purge as build_purge


@pytest.fixture
def engine_root(tmp_path):
    project = tmp_path / "Engine"
    project.mkdir()
    (project / "Engine.dproject").touch()
    return tmp_path


class TestCore:

    def test_purge_paths_cover_build_outputs_and_metadata(self, engine_root) -> None:
        root = engine_root
        paths = set(build_purge.collect_purge_paths(make_profile(), [make_preset()], root=root))
        assert root / 'Build/debug' in paths
        assert root / 'Engine/Binaries/Win64/Debug' in paths
        assert root / 'Engine/Binaries/Win64/Debug/ThirdParty' in paths
        assert root / 'Engine/Binaries/Win64/ThirdParty/Debug' in paths
        assert root / 'Engine/Intermediate/Build/Win64/DurinEditor' in paths

    def test_release_purge_reuses_release_third_party_directory(self, engine_root) -> None:
        root = engine_root
        values = dict(make_preset(name='release').values)
        cache = dict(values['cacheVariables'])
        cache['CMAKE_BUILD_TYPE'] = 'Release'
        preset = models.ConfigurePreset('release', {**values, 'cacheVariables': cache})

        paths = set(build_purge.collect_purge_paths(make_profile(), [preset], root=root))

        assert root / 'Engine/Binaries/Win64/Release' in paths
        assert root / 'Engine/Binaries/Win64/Release/ThirdParty' in paths
        assert root / 'Engine/Binaries/Win64/ThirdParty/Release' in paths

    def test_project_purge_removes_persistent_dht_cache(self, engine_root) -> None:
        root = engine_root
        cache_entry = root / "Engine" / 'Intermediate/Build/Win64/DurinEditor/DHTCache/Engine/export/entry.json'
        cache_entry.parent.mkdir(parents=True)
        cache_entry.write_text('{}', encoding='utf-8')

        paths = build_purge.collect_purge_paths(make_profile(), [make_preset()], root=root)
        build_purge.remove_purge_paths(paths, root=root)

        assert not cache_entry.exists()

    def test_compatible_presets_share_one_runtime_intermediate_purge_root(self, engine_root) -> None:
        root = engine_root
        presets = [
            make_preset(name='debug-tests', testing='ON'),
            make_preset(name='debug-editor', testing='OFF'),
        ]

        paths = build_purge.collect_purge_paths(make_profile(), presets, root=root)

        intermediate = root / "Engine" / 'Intermediate/Build/Win64/DurinEditor'
        assert paths.count(intermediate) == 1

    def test_purge_rejects_checkout_root(self, tmp_path) -> None:
        root = tmp_path
        with pytest.raises(errors.BuildToolError, match='checkout root'):
            build_purge.remove_purge_paths([root], root=root)

    def test_purge_removes_only_selected_artifact(self, tmp_path) -> None:
        root = tmp_path
        artifact = root / 'Build' / 'debug'
        artifact.mkdir(parents=True)
        preserved = root / 'Build' / 'ThirdParty' / 'library.lib'
        preserved.parent.mkdir(parents=True)
        preserved.touch()
        build_purge.remove_purge_paths([artifact], root=root)
        assert not artifact.exists()
        assert preserved.exists()
