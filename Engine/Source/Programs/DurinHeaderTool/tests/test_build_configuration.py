import argparse
import json
import logging
import shutil
import subprocess
import sys
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.cli.command import (
    _project_output_lock_paths,
    add_common_arguments,
    generate_module_export_file,
    generate_reflection_files,
    prepare_project_build,
    prepare_workspace_build,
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

    def test_config_files_use_explicit_fields_and_preserve_defaults(self, tmp_path: Path):
        module_path = tmp_path / "Fixture.dmodule"
        module_path.write_text(
            json.dumps(
                {
                    "ModuleName": "Fixture",
                    "LinkType": "Static",
                    "PCH": "SharedPCH_Core",
                    "PrivateDependencies": ["Core"],
                    "PublicDependencies": ["ExampleRuntime"],
                    "OptionalPrivateDependencies": ["DurinEd"],
                    "OptionalPublicDependencies": ["ExampleOptional"],
                }
            ),
            encoding="utf-8",
        )
        project_path = tmp_path / "Fixture.dproject"
        project_path.write_text(
            json.dumps(
                {
                    "ProjectName": "Fixture",
                    "ModuleDirs": {"Fixture": "Source/Fixture"},
                    "ExtraModules": {"DurinEditor": {"Modules": ["Fixture"]}},
                    "Mounts": [
                        {
                            "VirtualRoot": "/Plugins/Fixture/",
                            "Owner": "Extension",
                            "Root": "Plugins/Fixture",
                            "ContentPath": "Content",
                            "AutoScan": True,
                            "ContentWritable": False,
                            "Dependencies": ["/Engine/"],
                        }
                    ],
                }
            ),
            encoding="utf-8",
        )

        module_config = configs.module_config.DurinModuleConfig.from_file(module_path)
        project_config = configs.project_config.read_project_descriptor(project_path)

        assert module_config.module_name == "Fixture"
        assert isinstance(module_config.module_name, str)
        descriptor = module_config.descriptor
        assert descriptor.link_type == "Static"
        assert descriptor.pch == "SharedPCH_Core"
        assert descriptor.private_dependencies == ("Core",)
        assert descriptor.public_dependencies == ("ExampleRuntime",)
        assert descriptor.optional_private_dependencies == ("DurinEd",)
        assert descriptor.optional_public_dependencies == ("ExampleOptional",)
        assert module_config.reflect_headers == []
        assert module_config.api_macro == "FIXTURE_API"
        assert descriptor.path == module_path.resolve()
        assert module_config.module_dir == tmp_path.resolve()

        assert project_config.name == "Fixture"
        assert isinstance(project_config.name, str)
        assert project_config.module_dirs == {"Fixture": "Source/Fixture"}
        assert project_config.module_path("Fixture") == tmp_path.resolve() / "Source/Fixture/Fixture.dmodule"
        assert project_config.base_modules == ("Fixture",)
        assert project_config.extra_modules["DurinEditor"].modules == ("Fixture",)
        assert project_config.path == project_path.resolve()
        assert project_config.project_dir == tmp_path.resolve()
        assert not hasattr(project_config, "mounts")

    @pytest.mark.parametrize(
        ("file_name", "contents", "expected"),
        [
            (
                "Invalid.dmodule",
                {"ModuleName": "Invalid", "ConfigFilePath": "injected"},
                "Additional properties are not allowed",
            ),
            (
                "Invalid.dmodule",
                {"ModuleName": "Invalid", "ReflectHeaders": []},
                "Additional properties are not allowed",
            ),
            (
                "Invalid.dproject",
                {"ProjectName": "Invalid", "BaseModules": [False]},
                "is not of type 'string'",
            ),
        ],
    )
    def test_explicit_config_parsers_reject_invalid_fields(
        self,
        tmp_path: Path,
        file_name: str,
        contents: dict[str, object],
        expected: str,
    ):
        path = tmp_path / file_name
        path.write_text(json.dumps(contents), encoding="utf-8")
        parser = (
            configs.module_config.DurinModuleConfig.from_file
            if path.suffix == ".dmodule"
            else configs.project_config.read_project_descriptor
        )
        with pytest.raises(ValueError, match=expected):
            parser(path)

    def test_generic_dataclass_json_parser_is_not_public(self):
        assert not hasattr(utils, "dataclass_from_dict")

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
    def isolated_build_context(self):
        previous_context = (
            configs.ARCH,
            configs.RUNTIME_VARIANT,
            configs.TOOL_FINGERPRINT,
        )
        configs.ARCH = "Win64"
        configs.RUNTIME_VARIANT = "DurinEditor"
        configs.TOOL_FINGERPRINT = ""
        yield
        (
            configs.ARCH,
            configs.RUNTIME_VARIANT,
            configs.TOOL_FINGERPRINT,
        ) = previous_context

    def test_intermediate_path_uses_platform_and_runtime_variant(self):
        assert utils.get_project_intermediate_build_dir("Engine") == (
            utils.get_project_intermediate_dir("Engine") / "Build" / "Win64" / "DurinEditor"
        )

    def test_persistent_phase_state_is_local_to_the_module(self):
        assert utils.get_module_dht_state_dir("Core") == (
            utils.get_module_intermediate_build_dir("Core") / "DHTState"
        )

    def test_locks_use_shared_intermediate_root(self):
        assert utils.get_dht_module_lock_file_path("Core") == (
            utils.get_project_intermediate_dir("Engine")
            / "Build"
            / ".dht-locks"
            / "Win64"
            / "DurinEditor"
            / "modules"
            / "Core.lock"
        )

    def test_module_locks_are_independent_within_a_runtime_variant(self):
        assert utils.get_dht_module_lock_file_path("Core") != utils.get_dht_module_lock_file_path(
            "Engine"
        )

    def test_module_generation_commands_share_their_module_lock(self):
        export_args = SimpleNamespace(function="generate_module_export_file", module="Core")
        reflection_args = SimpleNamespace(function="generate_reflection_files", module="Core")

        assert _get_output_lock_paths(export_args) == _get_output_lock_paths(reflection_args)
        assert _get_output_lock_paths(export_args) == [utils.get_dht_module_lock_file_path("Core")]

    def test_project_preparation_locks_metadata_and_all_owned_modules(self):
        engine_config = configs.get_project_config("Engine")
        lock_paths = _project_output_lock_paths(engine_config)

        assert lock_paths[0] == utils.get_dht_project_lock_file_path("Engine")
        assert lock_paths[1:] == [
            utils.get_dht_module_lock_file_path(module_name)
            for module_name in sorted(set(engine_config.module_dirs) | {m.module_name for m in configs.module_config.MODULE_CONFIGS.values() if m.owning_project == "Engine"})
        ]

    def test_platform_and_runtime_variant_remain_independent_dimensions(self):
        configs.ARCH = "Linux"
        configs.RUNTIME_VARIANT = "DurinGame"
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

    @pytest.mark.parametrize(
        ("arguments", "expected_function"),
        [
            (["prepare_project_build", "--project", "Engine.dproject"], prepare_project_build),
            (["prepare_workspace_build", "--project-file", "Engine.dproject"], prepare_workspace_build),
            (["generate_module_export_file", "--module", "Core"], generate_module_export_file),
            (["generate_reflection_files", "--module", "Core"], generate_reflection_files),
        ],
    )
    def test_cli_dispatches_active_commands_directly(self, arguments, expected_function):
        parser = argparse.ArgumentParser()
        setup_parser(parser)

        assert parser.parse_args(arguments).execute is expected_function

    def test_generated_project_metadata_uses_shared_build_path(self):
        with mock.patch.object(project_cmake_file_generator.utils, "generate_file") as generate_file:
            project_cmake_file_generator.generate_project_cmake_file("Engine")

        output_path, content = generate_file.call_args.args
        expected_root = utils.get_project_intermediate_dir("Engine") / "Build" / "Win64" / "DurinEditor"
        assert output_path == expected_root / "Engine.project.cmake"
        assert f'set(DURIN_PROJECT_INTERMEDIATE_BUILD_DIR "{expected_root.as_posix()}")' in content
        assert "DURIN_PROJECT_INTERMEDIATE_DIR" not in content
        assert 'set(DURIN_PROJECT_RUNTIME_VARIANT "DurinEditor")' in content
        assert "set(DURIN_WITH_EDITOR 1)" in content
        assert "set(DURIN_WITH_EDITORONLY_DATA 1)" in content
        assert "DURIN_PROJECT_RUNTIME_VARIANT_WITH_EDITOR" not in content
        assert "DURIN_PROJECT_BINARY_DIR" not in content
        assert "DURIN_OUTPUT_CONFIG" not in content
        assert "DURIN_THIRDPARTY_OUTPUT_CONFIG" not in content

    def test_game_project_metadata_disables_editor_behavior_and_data(self):
        with (
            mock.patch.object(configs, "RUNTIME_VARIANT", "DurinGame"),
            mock.patch.object(project_cmake_file_generator.utils, "generate_file") as generate_file,
        ):
            project_cmake_file_generator.generate_project_cmake_file("Engine")
        _, content = generate_file.call_args.args
        assert "set(DURIN_WITH_EDITOR 0)" in content
        assert "set(DURIN_WITH_EDITORONLY_DATA 0)" in content
        assert 'set(DURIN_PROJECT_RUNTIME_VARIANT "DurinGame")' in content
        assert "DURIN_PROJECT_RUNTIME_VARIANT_WITH_EDITOR" not in content

    def test_cmake_commands_forward_shared_dht_context(self):
        workspace_root = ROOT.parents[3]
        project_setup = (workspace_root / "CMake" / "Project" / "ProjectSetup.cmake").read_text(encoding="utf-8")
        project_targets = (workspace_root / "CMake" / "Project" / "ProjectTargets.cmake").read_text(encoding="utf-8")
        assert "--config ${CMAKE_BUILD_TYPE}" not in project_setup
        assert project_targets.count("${DURIN_DHT_CONTEXT_ARGS}") == 2

    def test_generated_module_metadata_leaves_source_discovery_to_cmake(self):
        with mock.patch.object(module_cmake_file_generator.utils, "generate_file") as generate_file:
            module_cmake_file_generator.generate_module_cmake_file(configs.get_module_config("Engine"))

        _, content = generate_file.call_args.args
        assert "module_public_srcs" not in content
        assert "module_private_srcs" not in content
        assert "module_definitions_header" not in content
        assert "module_export_dependencies" in content
        assert "module_reflection_export_dependencies" not in content

    @pytest.mark.parametrize("use_symlink", [False, True])
    def test_module_source_paths_follow_cmake_directory(self, tmp_path, use_symlink):
        cmake = shutil.which("cmake")
        if cmake is None:
            pytest.skip("CMake is required to evaluate generated metadata")
        module_dir = tmp_path / "real" / "Fixture"
        module_dir.mkdir(parents=True)
        descriptor = module_dir / "Fixture.dmodule"
        descriptor.write_text(json.dumps({
            "ModuleName": "Fixture",
        }), encoding="utf-8")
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
        module_config = configs.DurinModuleConfig.from_file(descriptor)
        content = []
        with (
            mock.patch.object(configs, "get_module_config", return_value=module_config),
            mock.patch.object(utils, "get_module_dht_output_dir", return_value=tmp_path / "DHT"),
            mock.patch.object(utils, "get_module_export_file_path", return_value=tmp_path / "DHT/Fixture.export.json"),
        ):
            discover(["Fixture"])
            module_cmake_file_generator._append_module_paths_to_cmake_content(content, module_config)
            module_cmake_file_generator._append_module_configs_to_cmake_content(content, module_config)
        script = tmp_path / "check.cmake"
        result = tmp_path / "paths.txt"
        script.write_text(
            f'set(CMAKE_CURRENT_SOURCE_DIR "{cmake_source_dir.as_posix()}")\n'
            + "".join(content)
            + f'file(WRITE "{result.as_posix()}" "${{module_dir}}\n${{module_config_file}}\n${{module_reflect_headers}}\n")\n',
            encoding="utf-8",
        )
        subprocess.run([cmake, "-P", str(script)], check=True, capture_output=True, text=True, timeout=600)
        assert result.read_text(encoding="utf-8").splitlines() == [
            cmake_source_dir.as_posix(),
            (cmake_source_dir / "Fixture.dmodule").as_posix(),
            (cmake_source_dir / "Public/Fixture.h").as_posix(),
        ]

    def test_cmake_declares_tool_and_generated_file_contracts(self):
        workspace_root = ROOT.parents[3]
        build_options = (workspace_root / "CMake" / "Config" / "BuildOptions.cmake").read_text(encoding="utf-8")
        project_setup = (workspace_root / "CMake" / "Project" / "ProjectSetup.cmake").read_text(encoding="utf-8")
        project_targets = (workspace_root / "CMake" / "Project" / "ProjectTargets.cmake").read_text(encoding="utf-8")

        assert "DURIN_DHT_TOOL_FINGERPRINT_FILE" in project_setup
        assert "--tool-fingerprint ${DURIN_DHT_TOOL_FINGERPRINT}" in project_setup
        commands = [part.split(")", 1)[0].split() for part in project_targets.split("add_custom_command(")[1:]]
        for command, output in (
            ("generate_module_export_file", "${module_export_file}"),
            ("generate_reflection_files", "${module_generated_srcs}"),
        ):
            block = next(tokens for tokens in commands if command in tokens)
            assert "JOB_POOL" not in block
            assert "${DURIN_DHT_CONTEXT_ARGS}" in block
            assert "${DURIN_DHT_LOG_LEVEL}" in block
            assert block[block.index("BYPRODUCTS") + 1].strip('"') == output
            inputs = block[block.index("DEPENDS") + 1:]
            assert "${module_export_dependencies}" in inputs
            assert ("${module_export_file}" in inputs) == (command == "generate_reflection_files")
        assert 'durin_collect_native_sources(module_public_srcs "${module_dir}/Public")' in project_targets
        assert 'durin_collect_native_sources(module_private_srcs "${module_dir}/Private")' in project_targets
        assert "set(DURIN_DHT_LOG_LEVEL INFO CACHE STRING" in build_options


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


def test_link_dependency_groups_preserve_order_and_skip_disabled_modules(tmp_path, monkeypatch):
    descriptor = tmp_path / "Fixture.dmodule"
    descriptor.write_text(json.dumps({
        "ModuleName": "Fixture",
        "PublicDependencies": ["B", "A"],
        "OptionalPublicDependencies": ["Missing", "C"],
        "PrivateDependencies": ["D"],
        "OptionalPrivateDependencies": ["E"],
    }))
    module = configs.DurinModuleConfig.from_file(descriptor)
    monkeypatch.setattr(configs, "is_module_enabled_for_active_runtime_variant", lambda dep: dep != "Missing")
    content = []
    module_cmake_file_generator._append_module_configs_to_cmake_content(content, module)
    assert "".join(content) == (
        "set(module_dynamic_dependencies )\n"
        "# Public dependencies for this module\nset(module_public_dependencies\n    B\n    A\n)\n\n"
        "# Optional public dependencies for this module\nset(module_optional_public_dependencies\n    C\n)\n\n"
        "# Private dependencies for this module\nset(module_private_dependencies\n    D\n)\n\n"
        "# Optional private dependencies for this module\nset(module_optional_private_dependencies\n    E\n)\n\n"
    )


def test_dynamic_runtime_metadata_does_not_add_link_dependencies(tmp_path, monkeypatch):
    from durin_header_tool.config.module_config import DurinModuleConfig
    descriptor=tmp_path/'Fixture.dmodule'
    descriptor.write_text(json.dumps(dict(ModuleName='Fixture', DynamicDependencies={'All':['Renderer'],'Win64':['VulkanRHI']},
        RuntimeFiles=[dict(Source='runtime.bin', Destination='Resources/runtime.bin', Kind='RuntimeData')])))
    module=DurinModuleConfig.from_file(descriptor)
    monkeypatch.setattr(configs, 'ARCH', 'Win64')
    content=[]
    module_cmake_file_generator._append_module_configs_to_cmake_content(content, module)
    text=''.join(content)
    assert 'set(module_dynamic_dependencies Renderer VulkanRHI)' in text
    assert 'durin_module_runtime_file(' in text
    assert '"Resources/runtime.bin" "RuntimeData" "" ""' in text
    assert 'module_private_dependencies' not in text and 'module_public_dependencies' not in text


def test_runtime_file_source_cannot_escape_its_module(tmp_path):
    from durin_header_tool.config.module_config import DurinModuleConfig
    descriptor=tmp_path/'Fixture.dmodule'
    descriptor.write_text(json.dumps(dict(ModuleName='Fixture', RuntimeFiles=[dict(Source='../outside', Destination='Resources/file', Kind='RuntimeData')])))
    module=DurinModuleConfig.from_file(descriptor)
    with pytest.raises(ValueError, match='escapes module'):
        module_cmake_file_generator._append_module_configs_to_cmake_content([], module)


@pytest.mark.parametrize("destination", ["../outside", "/absolute", "C:/file", "Data\\file", "Data//file",
                                         "Data/./file", "Data/file.", "Data/a|b", "Data/a;b", "Data/a\tb"])
def test_runtime_file_rejects_invalid_deployment_paths(tmp_path, destination):
    from durin_header_tool.config.module_config import DurinModuleConfig

    descriptor = tmp_path / "Fixture.dmodule"
    descriptor.write_text(json.dumps(dict(ModuleName="Fixture", RuntimeFiles=[
        dict(Source="runtime.bin", Destination=destination, Kind="RuntimeData")])))
    module = DurinModuleConfig.from_file(descriptor)
    with pytest.raises(ValueError, match="Invalid deployment destination"):
        module_cmake_file_generator._append_module_configs_to_cmake_content([], module)
