import argparse
import json
import logging
import shutil
import subprocess
from pathlib import Path
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.cli.command import (
    _project_output_lock_paths,
    add_common_arguments,
    setup_parser,
)
from durin_header_tool.discovery import discover
from durin_header_tool.cli.main import _get_output_lock_paths, init_logging
from durin_header_tool.generators import module_cmake_file_generator
from durin_header_tool.generators import project_cmake_file_generator


@pytest.fixture(scope="module")
def initialized_configs():
    previous_context = (
        configs.ARCH,
        configs.RUNTIME_VARIANT,
        configs.TOOL_FINGERPRINT,
    )
    configs.init_configs()
    discover(["DurinEd", "Engine", "CoreDObject"])
    yield
    (
        configs.ARCH,
        configs.RUNTIME_VARIANT,
        configs.TOOL_FINGERPRINT,
    ) = previous_context


@pytest.mark.usefixtures("initialized_configs")
class TestModuleDependency:
    def test_module_defaults(self, tmp_path: Path):
        path = tmp_path / "Fixture.dmodule"
        path.write_text('{"ModuleName": "Fixture"}', encoding="utf-8")
        module = configs.DurinModuleConfig.from_file(path)
        assert module.descriptor.link_type == "Shared"
        assert module.descriptor.pch == "Self"
        assert module.descriptor.dependencies == ()
        assert module.descriptor.runtime_files == ()
        assert module.active_dependencies().dynamic == ()

    @pytest.mark.parametrize("enabled", [True, False])
    def test_optional_dependencies_join_graph_only_when_enabled(self, tmp_path, enabled):
        modules = {}
        for name, fields in {
            "Root": {"OptionalPrivateDependencies": ["Optional"]},
            "Optional": {"PrivateDependencies": ["RequiredLeaf"], "OptionalPublicDependencies": ["OptionalLeaf"]},
            "RequiredLeaf": {},
            "OptionalLeaf": {},
        }.items():
            path = tmp_path / f"{name}.dmodule"
            path.write_text(json.dumps({"ModuleName": name, **fields}), encoding="utf-8")
            modules[name] = configs.DurinModuleConfig.from_file(path)

        with (
            mock.patch.object(configs.module_config, "get_module_config", side_effect=modules.__getitem__),
            mock.patch.object(configs.module_config, "is_module_enabled_for_active_runtime_variant", return_value=enabled),
        ):
            dependencies = configs.collect_all_dependent_modules("Root", "DurinEditor" if enabled else "DurinGame")

        assert dependencies == ({"Optional", "RequiredLeaf", "OptionalLeaf"} if enabled else set())

    def test_launch_reflection_exports_follow_active_runtime_variant(self):
        editor_exports = configs.collect_all_dependent_module_with_export_file("Launch", "DurinEditor")
        game_exports = configs.collect_all_dependent_module_with_export_file("Launch", "DurinGame")

        assert "DurinEd" in editor_exports
        assert "DurinEd" not in game_exports


@pytest.mark.usefixtures("initialized_configs")
class TestIntermediateLayout:
    @pytest.fixture(autouse=True)
    def isolated_build_context(self, monkeypatch):
        monkeypatch.setattr(configs, "ARCH", "Win64")
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinEditor")
        monkeypatch.setattr(configs, "TOOL_FINGERPRINT", "")

    def test_project_preparation_and_generation_share_module_locks(self):
        project = configs.get_project_config("Engine")
        locks = _project_output_lock_paths(project)
        assert utils.get_dht_project_lock_file_path("Engine") in locks
        assert {utils.get_dht_module_lock_file_path(name) for name in project.module_dirs} <= set(locks)

        parser = argparse.ArgumentParser()
        setup_parser(parser)
        for command in ("generate_module_export_file", "generate_reflection_files"):
            args = parser.parse_args([command, "-m", "Core"])
            assert _get_output_lock_paths(args) == [utils.get_dht_module_lock_file_path("Core")]

    def test_module_state_and_locks_are_isolated_by_variant(self, monkeypatch):
        def paths():
            return utils.get_module_dht_state_dir("Core"), utils.get_dht_module_lock_file_path("Core")

        editor_state, editor_lock = paths()
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinGame")
        game_state, game_lock = paths()
        assert game_state != editor_state
        assert game_lock != editor_lock

    def test_platform_and_runtime_variant_remain_independent_dimensions(self, monkeypatch):
        monkeypatch.setattr(configs, "ARCH", "Linux")
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinGame")
        assert utils.get_project_intermediate_build_dir("Engine") == (
            utils.get_project_intermediate_dir("Engine") / "Build" / "Linux" / "DurinGame"
        )

    @pytest.mark.parametrize("command", ["generate_module_export_file", "generate_reflection_files"])
    def test_cli_accepts_an_optional_cache_fingerprint(self, command):
        parser = argparse.ArgumentParser()
        setup_parser(parser)
        base = [command, "-m", "Fixture", "--tool-fingerprint", "abc123"]
        assert parser.parse_args(base).cache_fingerprint is None
        args = parser.parse_args([*base, "--cache-fingerprint", "def456"])
        assert args.tool_fingerprint == "abc123"
        assert args.cache_fingerprint == "def456"

    def test_cli_quiet_mode_overrides_info_log_level(self):
        parser = argparse.ArgumentParser()
        add_common_arguments(parser)
        args = parser.parse_args(["--log", "DEBUG", "--quiet"])
        assert args.quiet
        with mock.patch("durin_header_tool.cli.main.logging.basicConfig") as configure:
            init_logging(args.log, quiet=args.quiet)
        assert configure.call_args.kwargs["level"] == logging.WARNING

    @pytest.mark.parametrize("variant,editor", [("DurinEditor", 1), ("DurinGame", 0)])
    @pytest.mark.skipif(not shutil.which("cmake"), reason="Requires CMake")
    def test_project_metadata_matches_runtime_variant(self, tmp_path, variant, editor, monkeypatch):
        from durin_header_tool.io import path_helper

        monkeypatch.setattr(configs, "RUNTIME_VARIANT", variant)
        monkeypatch.setattr(path_helper, "get_project_intermediate_dir", lambda _: tmp_path)
        project_cmake_file_generator.generate_project_cmake_file("Engine")
        metadata = utils.get_project_cmake_file_path("Engine")
        script = tmp_path / "check.cmake"
        script.write_text(f"""
cmake_minimum_required(VERSION 3.24)
include("{(ROOT.parents[3] / 'CMake/Deployment/GameReceipt.cmake').as_posix()}")
include("{(ROOT.parents[3] / 'CMake/Deployment/PluginBuild.cmake').as_posix()}")
include("{metadata.as_posix()}")
file(WRITE variant.txt "${{DURIN_PROJECT_INTERMEDIATE_BUILD_DIR}};${{DURIN_PROJECT_RUNTIME_VARIANT}};${{DURIN_WITH_EDITOR}};${{DURIN_WITH_EDITORONLY_DATA}}")
""", encoding="utf-8")
        subprocess.run(["cmake", "-P", script], cwd=tmp_path, check=True)
        expected = tmp_path / "Build" / "Win64" / variant
        assert (tmp_path / "variant.txt").read_text() == f"{expected.as_posix()};{variant};{editor};{editor}"

    @pytest.mark.parametrize("use_symlink", [False, True])
    def test_module_source_paths_follow_cmake_directory(self, tmp_path, use_symlink, monkeypatch):
        cmake = shutil.which("cmake")
        if cmake is None:
            pytest.skip("CMake is required to evaluate generated metadata")
        module_dir = tmp_path / "real" / "Fixture"
        module_dir.mkdir(parents=True)
        (module_dir / "Public").mkdir()
        (module_dir / "Public/Fixture.h").write_text("DSTRUCT() struct FFixture {};", encoding="utf-8")
        cmake_source_dir = module_dir
        if use_symlink:
            alias = tmp_path / "alias"
            try:
                alias.symlink_to(module_dir.parent, target_is_directory=True)
            except OSError as error:
                pytest.skip(f"Directory symlinks unavailable: {error}")
            cmake_source_dir = alias / "Fixture"
        dependency = tmp_path / "Dependency.export.json"
        monkeypatch.setattr(configs, "collect_all_dependent_module_export_files", lambda _: [dependency])
        metadata = generate_metadata(tmp_path, monkeypatch, module_dir=module_dir)
        script = tmp_path / "check.cmake"
        result = tmp_path / "paths.txt"
        script.write_text(
            f'set(CMAKE_CURRENT_SOURCE_DIR "{cmake_source_dir.as_posix()}")\n'
            + metadata.read_text(encoding="utf-8")
            + f'file(WRITE "{result.as_posix()}" "${{module_dir}}\n${{module_config_file}}\n${{module_reflect_headers}}\n${{module_export_dependencies}}\n")\n',
            encoding="utf-8",
        )
        subprocess.run([cmake, "-P", str(script)], check=True, capture_output=True, text=True, timeout=600)
        assert result.read_text(encoding="utf-8").splitlines() == [
            cmake_source_dir.as_posix(),
            (cmake_source_dir / "Fixture.dmodule").as_posix(),
            (cmake_source_dir / "Public/Fixture.h").as_posix(),
            dependency.as_posix(),
        ]


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_project_output_layout_and_regeneration(tmp_path):
    rules = tmp_path / "ProjectOutputs.cmake"
    shutil.copyfile(ROOT.parents[3] / "CMake/Project/ProjectOutputs.cmake", rules)
    (tmp_path / "CMakeLists.txt").write_text("""
cmake_minimum_required(VERSION 3.24)
project(Layout NONE)
include(ProjectOutputs.cmake)
set(DURIN_WORKSPACE_DIR "${CMAKE_SOURCE_DIR}/workspace tree")
set(DURIN_OUTPUT_CONFIG "$<CONFIG>")
set(DURIN_THIRDPARTY_OUTPUT_CONFIG Release)
function(probe name DURIN_ARCH DURIN_PROJECT_RUNTIME_VARIANT)
    set(DURIN_PROJECT_DIR "${DURIN_WORKSPACE_DIR}/${name}")
    durin_set_project_output_paths()
    file(GENERATE OUTPUT "${CMAKE_BINARY_DIR}/${name}.txt" CONTENT
        "${DURIN_PROJECT_APP_CONFIG_FILE}|${DURIN_PROJECT_RUNTIME_OUTPUT_DIR}|${DURIN_PROJECT_LIB_OUTPUT_ROOT}|${DURIN_PROJECT_SYMBOL_OUTPUT_ROOT}|${DURIN_PROJECT_EXTERNAL_RUNTIME_DIR}|${DURIN_PROJECT_TEST_OUTPUT_ROOT}")
endfunction()
probe(Engine Win64 DurinEditor)
probe(Sandbox MacOS DurinGame)
file(APPEND "${CMAKE_BINARY_DIR}/configured" "x")
""", encoding="utf-8")
    build = tmp_path / "build"
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build, "-DCMAKE_BUILD_TYPE=Debug"], check=True)
    workspace = (tmp_path / "workspace tree").as_posix()
    for name, arch, variant in (("Engine", "Win64", "DurinEditor"), ("Sandbox", "MacOS", "DurinGame")):
        root = f"{workspace}/{name}/Binaries/{arch}"
        assert (build / f"{name}.txt").read_text(encoding="utf-8").split("|") == [
            f"{variant}.yaml", f"{root}/Debug/Runtime/{variant}", f"{root}/Debug/Lib",
            f"{root}/Debug/Symbols", f"{root}/Release/ThirdParty",
            f"{workspace}/Engine/Binaries/{arch}/Debug/Tests/{variant}",
        ]
    rules.touch()
    for _ in range(2):
        subprocess.run(["ninja", "-C", build], check=True)
        assert (build / "configured").read_text() == "xx"


def generate_metadata(tmp_path, monkeypatch, *, module_dir=None, **fields):
    from durin_header_tool.io import path_helper

    descriptor = (module_dir or tmp_path) / "Fixture.dmodule"
    descriptor.write_text(json.dumps({"ModuleName": "Fixture", **fields}), encoding="utf-8")
    module = configs.DurinModuleConfig.from_file(descriptor)
    monkeypatch.setattr(configs, "get_module_config", lambda _: module)
    monkeypatch.setattr(path_helper, "get_project_intermediate_build_dir", lambda _: tmp_path / "build")
    if module_dir is not None:
        discover(["Fixture"])
    module_cmake_file_generator.generate_module_cmake_file(module)
    return utils.get_module_cmake_file_path("Fixture")


@pytest.mark.skipif(not shutil.which("cmake"), reason="Requires CMake")
def test_cmake_separates_enabled_link_dependencies_from_dynamic_modules(tmp_path, monkeypatch):
    monkeypatch.setattr(configs, "ARCH", "Win64")
    monkeypatch.setattr(configs, "is_module_enabled_for_active_runtime_variant", lambda dep: dep != "Missing")
    metadata = generate_metadata(
        tmp_path, monkeypatch, PublicDependencies=["B", "A"], OptionalPublicDependencies=["Missing", "C"],
        PrivateDependencies=["D"], OptionalPrivateDependencies=["E"],
        DynamicDependencies={"All": ["Renderer"], "Win64": ["VulkanRHI"]},
        RuntimeFiles=[dict(Source="runtime.bin", Destination="Resources/runtime.bin", Kind="RuntimeData")],
    )
    script = tmp_path / "check.cmake"
    script.write_text(f"""
function(durin_module_runtime_file source destination kind)
    file(WRITE runtime.txt "${{destination}};${{kind}}")
endfunction()
include("{metadata.as_posix()}")
file(WRITE groups.txt "${{module_public_dependencies}}|${{module_optional_public_dependencies}}|"
                      "${{module_private_dependencies}}|${{module_optional_private_dependencies}}|${{module_dynamic_dependencies}}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-P", script], cwd=tmp_path, check=True)
    assert (tmp_path / "groups.txt").read_text() == "B;A|C|D|E|Renderer;VulkanRHI"
    assert (tmp_path / "runtime.txt").read_text() == "Resources/runtime.bin;RuntimeData"


def test_runtime_file_source_cannot_escape_its_module(tmp_path, monkeypatch):
    with pytest.raises(ValueError, match="escapes module"):
        generate_metadata(tmp_path, monkeypatch, RuntimeFiles=[
            dict(Source="../outside", Destination="Resources/file", Kind="RuntimeData")])


@pytest.mark.parametrize("destination", ["../outside", "/absolute", "C:/file", "Data\\file", "Data//file",
                                         "Data/./file", "Data/file.", "Data/a|b", "Data/a;b", "Data/a\tb"])
def test_runtime_file_rejects_invalid_deployment_paths(tmp_path, monkeypatch, destination):
    with pytest.raises(ValueError, match="Invalid deployment destination"):
        generate_metadata(tmp_path, monkeypatch, RuntimeFiles=[
            dict(Source="runtime.bin", Destination=destination, Kind="RuntimeData")])
