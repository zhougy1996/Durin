from collections import Counter
import json
from pathlib import Path
import shutil
import subprocess
import sys
from unittest import mock

import pytest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinBuildTool"))
sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinHeaderTool"))
from durin_build_tool import plugin_inventory
from durin_header_tool import config as configs, io as utils
from durin_header_tool.cli.main import main
from durin_header_tool.config import plugin_build
from durin_build.json_contract import SCHEMA_DIR, JsonContractError
from durin_build.plugin_config import fingerprint, resolve_plugins
from durin_header_tool.generators.project_cmake_file_generator import generate_project_cmake_file
from durin_header_tool.generators.module_cmake_file_generator import generate_all_module_cmake_files_for_project


@pytest.fixture
def workspace(tmp_path, monkeypatch):
    cases = json.loads((ROOT / "Engine/Tests/Native/PluginResolutionTests/Data/Cases.json").read_text(encoding="utf-8"))["Cases"]
    case = next(c for c in cases if c["Name"] == "DependencyEditor")
    for relative, text in case["Files"].items():
        path = tmp_path / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")
    monkeypatch.setattr(configs.project_config, "PROJECT_CONFIGS", {})
    monkeypatch.setattr(configs.module_config, "MODULE_CONFIGS", {})
    monkeypatch.setattr(configs.module_config, "ENABLED_MODULES", {})
    monkeypatch.setattr(configs.environment, "DURIN_ENGINE_PROJECT_DIR", tmp_path / "Engine")
    monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinEditor")
    monkeypatch.setattr(configs, "ARCH", "Win64")
    for name in ("CATALOGS", "LOCATIONS", "DISCOVERY_DIRECTORIES"):
        monkeypatch.setattr(plugin_build, name, {})
    return tmp_path


def test_plugin_ownership_generation_disable_and_variant(workspace, monkeypatch):
    project = workspace / "Game/Game.dproject"
    configs.init_configs([project])
    runtime = configs.get_module_config("WaterRuntime")
    assert runtime.owning_project == "Game"
    assert runtime.owning_plugin == "Water"
    assert configs.get_project_config("Game").module_dirs == {}
    assert "WaterTools" not in configs.collect_enabled_modules_for_project("Game", "DurinGame")
    generate_project_cmake_file("Game")
    generate_all_module_cmake_files_for_project("Game")
    directory = utils.get_module_intermediate_build_dir("WaterRuntime")
    assert directory.parts[-3:] == ("Plugins", "Water", "WaterRuntime")
    assert (directory / "WaterRuntimeAPI.h").exists()
    assert "FoundationRuntime" in utils.get_module_cmake_file_path("WaterRuntime").read_text()
    assert "list(APPEND DURIN_PROJECT_PLUGIN_MODULES WaterRuntime)" in utils.get_project_cmake_file_path("Game").read_text()
    editor_directory = directory
    monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinGame")
    configs.init_configs([project])
    assert "WaterTools" not in configs.module_config.MODULE_CONFIGS
    assert utils.get_module_intermediate_build_dir("WaterRuntime") != editor_directory
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": False}}))
    configs.init_configs([project])
    assert "WaterRuntime" in configs.module_config.MODULE_CONFIGS
    generate_project_cmake_file("Game")
    assert "list(APPEND DURIN_PROJECT_PLUGIN_MODULES WaterRuntime)" in utils.get_project_cmake_file_path("Game").read_text()
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": True}}))
    configs.init_configs([project])
    assert configs.get_module_config("WaterRuntime").owning_plugin == "Water"


def test_plugin_dependency_enables_nonroot_module_in_another_project(workspace):
    engine = workspace / "Engine/Engine.dproject"
    engine.write_text(json.dumps(dict(ProjectName="Engine", ModuleDirs={"Helper": "Source/Helper"}, BaseModules=[])))
    helper = workspace / "Engine/Source/Helper/Helper.dmodule"
    helper.parent.mkdir(parents=True)
    helper.write_text(json.dumps(dict(ModuleName="Helper")))
    runtime = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(runtime.read_text())
    data["PublicDependencies"].append("Helper")
    runtime.write_text(json.dumps(data))
    configs.init_configs([workspace / "Game/Game.dproject"])
    assert configs.collect_enabled_modules_for_project("Engine", "DurinEditor") == {"Helper"}
    assert configs.get_module_config("Helper").owning_plugin == ""


def test_inventory_is_exact_and_configuration_isolated(tmp_path):
    selection = tmp_path / "Selection.json"
    selection.write_text(json.dumps(dict(Inputs=[dict(Path="Plugin/Water", Hash="0123456789abcdef")])))
    module, dependency = tmp_path / "Module.dll", tmp_path / "Core.dll"
    module.write_bytes(b"module")
    dependency.write_bytes(b"core")
    inputs = tmp_path / "Inventory.inputs"
    schema = json.loads((SCHEMA_DIR / "durin-plugin-build.schema.json").read_text())
    for configuration in ("Debug", "Release"):
        inputs.write_text(f"engine-build\nWin64\nx64\n{configuration}\nDurinGame\nMSVC-19\nModule\tWater\tCore;\n---\nModule\t{module}\nCore\t{dependency}\n")
        result = plugin_inventory.publish(selection, inputs, tmp_path / configuration)
        Draft202012Validator(schema).validate(result)
        assert result["Binaries"][0]["RuntimeDependencies"] == ["Runtime/Core.dll"]
    assert (tmp_path / "Debug/PluginBuild.json").read_bytes() != (tmp_path / "Release/PluginBuild.json").read_bytes()
    inputs.write_text("engine-build\nWin64\nx64\nDebug\nDurinGame\nMSVC-19\n---\n")
    result = plugin_inventory.publish(selection, inputs, tmp_path / "Debug")
    assert result["Binaries"] == []
    assert (tmp_path / "Debug/Runtime/Module.dll").exists()  # stale artifacts are not membership


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_plugin_inventory_incremental_publication(tmp_path):
    build = tmp_path / "build tree"
    programs = Path("Engine/Source/Programs")
    for package in ("DurinBuildTool/durin_build_tool", "DurinBuild/durin_build"):
        relative = programs / package
        shutil.copytree(ROOT / relative, tmp_path / relative, ignore=shutil.ignore_patterns("__pycache__"))
    catalog = {"Inputs": [{"Path": "Plugin/Water", "Hash": "0123456789abcdef"}],
               "Modules": [{"Name": "Surface", "Owner": "Water", "Host": "Runtime"}]}
    (tmp_path / "catalog.json").write_text(json.dumps(catalog))
    (tmp_path / "content.json").write_text(json.dumps(dict(catalog, Modules=[])))
    for binary in ("Core", "Surface", "Helper", "Ripple"):
        (tmp_path / binary).write_bytes(binary.encode())
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(PluginProbe NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_ENGINE_VERSION_STRING 1.0)
set(DURIN_TARGET_PLATFORM Win64)
set(DURIN_RUNTIME_VARIANT DurinEditor)
include("{ROOT.as_posix()}/CMake/Project/TargetDependencyClosure.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/PluginBuild.cmake")
foreach(name IN ITEMS Core Surface Helper Ripple)
    add_library(${{name}} SHARED IMPORTED)
    set_property(TARGET ${{name}} PROPERTY IMPORTED_LOCATION "${{CMAKE_SOURCE_DIR}}/${{name}}")
endforeach()
add_library(Bridge INTERFACE)
target_link_libraries(Bridge INTERFACE Helper)
set_property(TARGET Surface PROPERTY INTERFACE_LINK_LIBRARIES "Bridge;Core")
durin_register_plugin_catalog(Game "${{CMAKE_SOURCE_DIR}}/catalog.json")
durin_register_plugin_catalog(Content "${{CMAKE_SOURCE_DIR}}/content.json")
durin_generate_plugin_builds()
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build,
                    "-DCMAKE_BUILD_TYPE=Debug"], check=True)
    output = build / "PluginBuild/Game/Debug"
    manifest = output / "PluginBuild.json"
    staged = output / "Runtime/Helper"

    def run():
        subprocess.run(["ninja", "-C", build, "GamePluginBuild", "ContentPluginBuild"], check=True)

    run()
    assert json.loads(manifest.read_text())["Binaries"] == [
        dict(Module="Surface", Owner="Water", Path="Runtime/Surface",
             RuntimeDependencies=["Runtime/Core", "Runtime/Helper"])]
    content = json.loads((build / "PluginBuild/Content/Debug/PluginBuild.json").read_text())
    assert content["Binaries"] == []
    assert content["Identity"]["EngineBuild"].startswith("1.0:")
    stamp = manifest.stat().st_mtime_ns
    run()
    assert manifest.stat().st_mtime_ns == stamp
    (tmp_path / "Helper").write_bytes(b"updated")
    run()
    assert staged.read_bytes() == b"updated"
    staged.unlink()
    run()
    assert staged.read_bytes() == b"updated"
    configured = build / "configured"
    assert configured.read_text() == "x"
    tool = tmp_path / programs / "DurinBuildTool/durin_build_tool"
    template = output.parent / "Inventory.inputs.in"
    template_stamp = template.stat().st_mtime_ns
    stamp = manifest.stat().st_mtime_ns
    (tool / "plugin_inventory_inputs.py").touch()
    run()
    assert configured.read_text() == "xx"
    assert template.stat().st_mtime_ns == template_stamp
    assert manifest.stat().st_mtime_ns == stamp
    for module, count in (
        (tool / "plugin_inventory.py", 2),
        (tmp_path / programs / "DurinBuild/durin_build/build_depfile.py", 2),
        (tool / "cmake_records.py", 3),
        (tool / "build_identity.py", 4),
        (tool / "cli.py", 5),
        (tool / "file_utils.py", 6),
    ):
        module.touch()
        run()
        assert configured.read_text() == "x" * count
        assert manifest.stat().st_mtime_ns != stamp
        stamp = manifest.stat().st_mtime_ns
        run()
        assert manifest.stat().st_mtime_ns == stamp

    # A catalog-only edit must replace the planned closure in the same build.
    catalog["Inputs"][0]["Hash"] = "fedcba9876543210"
    catalog["Modules"][0]["Name"] = "Ripple"
    (tmp_path / "catalog.json").write_text(json.dumps(catalog))
    run()
    updated = json.loads(manifest.read_text())
    assert updated["Inputs"] == catalog["Inputs"]
    assert updated["Binaries"] == [
        dict(Module="Ripple", Owner="Water", Path="Runtime/Ripple", RuntimeDependencies=[])]
    assert (output / "Runtime/Ripple").read_bytes() == b"Ripple"
    stamp = manifest.stat().st_mtime_ns
    (tmp_path / "Helper").touch()
    run()
    assert manifest.stat().st_mtime_ns == stamp
    (tmp_path / "Ripple").write_bytes(b"new binary")
    run()
    assert (output / "Runtime/Ripple").read_bytes() == b"new binary"


def test_startup_changes_do_not_change_build_catalog(workspace):
    project = workspace / "Game/Game.dproject"
    configs.init_configs([project])
    original = plugin_build.CATALOGS["Game"]
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": True, "Foundation": False}}))
    configs.init_configs([project])
    assert plugin_build.CATALOGS["Game"] == original
    generate_project_cmake_file("Game")
    assert "Configs/Plugins.json" not in utils.get_project_cmake_file_path("Game").read_text()
    (workspace / "Game/Configs/Plugins.json").write_text("invalid JSON")
    configs.init_configs([project])
    assert plugin_build.CATALOGS["Game"] == original
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": True, "Foundation": False}}))
    selection, _ = resolve_plugins(workspace / "Engine", project)
    assert selection["Plugins"] == [] and selection["Modules"] == []
    assert selection["InactivePlugins"] == [dict(Id="Water", Reason="Requires disabled plugin Foundation")]
    module = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": False}}))
    module.write_text('{"ModuleName":"Wrong"}')
    with pytest.raises(ValueError, match="ModuleName mismatch"):
        configs.init_configs([project])


def test_build_discovers_plugins_in_other_workspace_projects(workspace):
    import shutil
    project = workspace / "Game/Game.dproject"
    other = workspace / "Other/Other.dproject"
    other.parent.mkdir()
    other.write_text(json.dumps(dict(ProjectName="Other", BaseModules=[])))
    shutil.move(str(workspace / "Game/Plugins"), str(other.parent / "Plugins"))
    configs.init_configs([project, other])
    assert configs.get_module_config("WaterRuntime").owning_project == "Other"
    assert plugin_build.CATALOGS["Game"]["Modules"] == []
    assert {m["Owner"] for m in plugin_build.CATALOGS["Other"]["Modules"]} == {"Water", "Foundation"}
    assert resolve_plugins(workspace / "Engine", other, project_files=[project])[0]["Modules"] == []
    for project_name in ("Game", "Other"):
        generate_project_cmake_file(project_name)
    watch = f'"{(other.parent / "Plugins").as_posix()}/*"'
    assert watch in utils.get_project_cmake_file_path("Other").read_text()
    assert watch not in utils.get_project_cmake_file_path("Game").read_text()


def test_workspace_preparation_loads_once_and_cleans_only_owned_variant(workspace, monkeypatch):
    game = workspace / "Game/Game.dproject"
    other = workspace / "Other/Other.dproject"
    module = other.parent / "Source/Dormant/Dormant.dmodule"
    module.parent.mkdir(parents=True)
    module.write_text('{"ModuleName":"Dormant"}', encoding="utf-8")
    other.write_text(json.dumps(dict(ProjectName="Other", BaseModules=[],
                                     ModuleDirs={"Dormant": "Source/Dormant"})), encoding="utf-8")
    stale = other.parent / "Intermediate/Build/Win64/DurinEditor/Dormant"
    retained = [
        other.parent / "Intermediate/Build/Win64/DurinGame/Dormant",
        game.parent / "Intermediate/Build/Win64/DurinEditor/Dormant",
    ]
    for directory in [stale, *retained]:
        directory.mkdir(parents=True)
    monkeypatch.setattr(configs, "TOOL_FINGERPRINT", "")
    monkeypatch.setattr(sys, "argv", [
        "DurinHeaderTool", "prepare_workspace_build",
        "--project-file", str(game), "--project-file", str(other),
    ])

    with mock.patch.object(configs, "init_configs", wraps=configs.init_configs) as init_configs:
        main()

    init_configs.assert_called_once_with([game, other])
    assert all(utils.get_project_cmake_file_path(name).is_file() for name in ("Game", "Other"))
    assert not utils.get_project_cmake_file_path("Engine").exists()
    assert not stale.exists()
    assert all(directory.is_dir() for directory in retained)


def test_descriptor_reads_are_shared_only_within_one_invocation(workspace, monkeypatch):
    engine = workspace / "Engine/Engine.dproject"
    game = workspace / "Game/Game.dproject"
    module = engine.parent / "Source/Probe/Probe.dmodule"
    module.parent.mkdir(parents=True)
    module.write_text('{"ModuleName":"Probe"}')
    engine.write_text(json.dumps(dict(ProjectName="Engine", ModuleDirs={"Probe": "Source/Probe"})))
    plugin = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    reads = Counter()
    read_bytes = Path.read_bytes

    def counted(path):
        if path.suffix in {".dmodule", ".dproject", ".dplugin"}:
            reads[path.resolve()] += 1
        return read_bytes(path)

    monkeypatch.setattr(Path, "read_bytes", counted)
    configs.init_configs([game])
    assert "Probe" in configs.collect_enabled_modules_for_project("Engine", "DurinEditor")
    assert {engine.resolve(), game.resolve(), module.resolve(), plugin.resolve()} <= reads.keys()
    assert any(path.suffix == ".dplugin" for path in reads)
    assert set(reads.values()) == {1}

    before = plugin_build.CATALOGS["Game"]
    raw = read_bytes(plugin) + b" \r\n"
    plugin.write_bytes(raw)
    module.write_text('{"ModuleName":"Probe","LinkType":"Static"}')
    reads.clear()
    configs.init_configs([game])
    assert configs.get_module_config("Probe").descriptor.link_type == "Static"
    assert set(reads.values()) == {1}
    after = plugin_build.CATALOGS["Game"]
    assert before != after
    assert {"Path": "Plugin/Water/WaterRuntime", "Hash": fingerprint(raw)} in after["Inputs"]


def test_plugin_read_does_not_bypass_module_schema(workspace):
    path = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(path.read_bytes())
    data["LinkType"] = "Invalid"
    path.write_text(json.dumps(data))
    with pytest.raises(JsonContractError, match="LinkType"):
        configs.init_configs([workspace / "Game/Game.dproject"])
