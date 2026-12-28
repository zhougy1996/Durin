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
from durin_build.plugin_config import PluginBuildResult, enumerate_plugin_build, fingerprint, resolve_plugins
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
    monkeypatch.setattr(configs.project_config, "WORKSPACE", configs.WorkspaceIndex(()))
    monkeypatch.setattr(configs.module_config, "MODULE_CONFIGS", {})
    monkeypatch.setattr(configs.module_config, "ENABLED_MODULES", {})
    monkeypatch.setattr(configs.environment, "DURIN_ENGINE_PROJECT_DIR", tmp_path / "Engine")
    monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinEditor")
    monkeypatch.setattr(configs, "ARCH", "Win64")
    monkeypatch.setattr(plugin_build, "BUILD_RESULTS", {})
    return tmp_path


def test_plugin_ownership_generation_disable_and_variant(workspace, monkeypatch):
    project = workspace / "Game/Game.dproject"
    configs.init_configs([project])
    runtime = configs.get_module_config("WaterRuntime")
    result = plugin_build.BUILD_RESULTS["Game"]
    assert isinstance(result, PluginBuildResult)
    entry = next(m for m in result.modules if m.descriptor.name == "WaterRuntime")
    assert entry.descriptor is runtime.descriptor
    assert (entry.plugin, entry.host, entry.phase) == ("Water", "Runtime", "Providers")
    assert result.locations["Project/Game"] == project
    assert "Project/Game" not in result.inputs
    assert project.parent / "Plugins" in result.discovery_directories
    assert runtime.owning_project == "Game"
    assert runtime.owning_plugin == "Water"
    assert configs.get_project_config("Game").module_dirs == {}
    assert configs.project_config.WORKSPACE.find_module_owner("WaterRuntime") is None
    assert "WaterTools" not in configs.collect_enabled_modules_for_project("Game", "DurinGame")
    generate_project_cmake_file("Game")
    catalog = utils.get_project_intermediate_build_dir("Game") / "PluginCatalog.json"
    assert json.loads(catalog.read_bytes()) == result.to_catalog()
    assert set(result.to_catalog()) == {"Modules", "Inputs"}
    assert workspace.as_posix() not in catalog.read_text(encoding="utf-8")
    generate_all_module_cmake_files_for_project("Game")
    directory = utils.get_module_intermediate_build_dir("WaterRuntime")
    assert directory.parts[-3:] == ("Plugins", "Water", "WaterRuntime")
    assert (directory / "WaterRuntimeAPI.h").exists()
    assert "FoundationRuntime" in utils.get_module_cmake_file_path("WaterRuntime").read_text()
    assert 'durin_register_plugin_module("Game" "WaterRuntime"' in utils.get_project_cmake_file_path("Game").read_text()
    editor_directory = directory
    monkeypatch.setattr(configs, "RUNTIME_VARIANT", "DurinGame")
    configs.init_configs([project])
    assert "WaterTools" not in configs.module_config.MODULE_CONFIGS
    assert utils.get_module_intermediate_build_dir("WaterRuntime") != editor_directory
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": False}}))
    configs.init_configs([project])
    assert "WaterRuntime" in configs.module_config.MODULE_CONFIGS
    generate_project_cmake_file("Game")
    assert 'durin_register_plugin_module("Game" "WaterRuntime"' in utils.get_project_cmake_file_path("Game").read_text()
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": True}}))
    configs.init_configs([project])
    assert configs.get_module_config("WaterRuntime").owning_plugin == "Water"


@pytest.mark.parametrize("resolve", [enumerate_plugin_build, resolve_plugins])
@pytest.mark.parametrize("root", ["Helper", "Missing"])
def test_root_must_be_registered_by_its_own_project(workspace, resolve, root):
    engine = workspace / "Engine"
    (engine / "Engine.dproject").write_text(json.dumps({
        "ProjectName": "Engine", "ModuleDirs": {"Helper": "Source"}, "BaseModules": [],
    }))
    (engine / "Source").mkdir()
    (engine / "Source/Helper.dmodule").write_text('{"ModuleName":"Helper"}')
    game = workspace / "Game/Game.dproject"
    game.write_text(json.dumps({
        "ProjectName": "Game", "ExtraModules": {"DurinEditor": {"Modules": [root]}},
    }))
    with pytest.raises(ValueError, match=rf"Game.dproject.*does not define root module.*{root}.*DurinEditor"):
        resolve(engine, game)


def test_builtin_module_is_registered_by_engine_only(workspace):
    engine = workspace / "Engine"
    game = workspace / "Game/Game.dproject"
    plugin = engine / "Plugins/Probe"
    plugin.mkdir(parents=True)
    (engine / "BuiltinPlugins.json").write_text('{"Descriptors":["Probe/Probe.dplugin"]}')
    (plugin / "Probe.dplugin").write_text(json.dumps({
        "SchemaVersion": 1, "Id": "Probe", "Modules": [{"Name": "ProbeRuntime", "Path": "."}],
    }))
    (plugin / "ProbeRuntime.dmodule").write_text('{"ModuleName":"ProbeRuntime"}')
    configs.init_configs([game])
    runtime = configs.get_module_config("ProbeRuntime")
    assert runtime.owning_project == "Engine"
    for name in ("Engine", "Game"):
        result = plugin_build.BUILD_RESULTS[name]
        entry = next(m for m in result.modules if m.plugin == "Probe")
        assert entry.descriptor is runtime.descriptor
        content = []
        plugin_build.append_plugin_cmake(content, name)
        cmake = "".join(content)
        assert f'durin_register_plugin_module("{name}" "ProbeRuntime" "Probe" "Runtime"' in cmake
        assert (utils.get_module_cmake_file_path("ProbeRuntime").as_posix() in cmake) == (name == "Engine")
        assert (plugin / "ProbeRuntime.dmodule").as_posix() in cmake


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
def test_generated_plugin_registration_uses_dht_facts(workspace, monkeypatch, variant):
    monkeypatch.setattr(configs, "RUNTIME_VARIANT", variant)
    builtin = workspace / "Engine/Plugins/Builtin"
    builtin.mkdir(parents=True)
    (workspace / "Engine/BuiltinPlugins.json").write_text('{"Descriptors":["Builtin/Builtin.dplugin"]}')
    (builtin / "Builtin.dplugin").write_text(json.dumps({
        "SchemaVersion": 1, "Id": "Builtin", "Platforms": ["MacOS"],
        "Modules": [{"Name": "Probe", "Path": "Custom"}],
    }))
    builtin_source = builtin / "Custom/Public/Detail.inl"
    editor_source = workspace / "Game/Plugins/Water/Source/WaterTools/Private/Editor.hpp"
    ignored = (workspace / "Engine/Plugins/Unlisted/Private/Test.cpp",
               workspace / "Game/Plugins/Water/Intermediate/Private/Noise.hpp",
               workspace / "Game/Plugins/Water/Nested/Other.dplugin")
    for path in (builtin_source, editor_source, *ignored):
        path.parent.mkdir(parents=True, exist_ok=True)
        path.touch()
    content = workspace / "Content/Content.dproject"
    plugin = content.parent / "Plugins/Assets/Assets.dplugin"
    plugin.parent.mkdir(parents=True)
    content.write_text('{"ProjectName":"Content"}')
    plugin.write_text('{"SchemaVersion":1,"Id":"Assets","Content":"Data"}')
    configs.init_configs([workspace / "Game/Game.dproject", content])
    build = workspace / "build tree"
    for name in ("Engine", "Game", "Content"):
        generate_project_cmake_file(name)
        metadata = utils.get_project_cmake_file_path(name)
        assert "CMAKE_BINARY_DIR" not in metadata.read_text()

    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(Registration NONE)
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
set(DURIN_WORKSPACE_DIR "{ROOT.as_posix()}")
set(DURIN_RUNTIME_VARIANT {variant})
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_ENGINE_VERSION_STRING "1.0")
include("${{DURIN_WORKSPACE_DIR}}/CMake/Deployment/PluginBuild.cmake")
include("${{DURIN_WORKSPACE_DIR}}/CMake/Deployment/GameReceipt.cmake")
function(_durin_read_plugin_catalog)
    message(FATAL_ERROR "Generated metadata must not parse the catalog again")
endfunction()
function(load_project_metadata name)
    include("${{CMAKE_SOURCE_DIR}}/${{name}}/Intermediate/Build/Win64/{variant}/${{name}}.project.cmake")
    get_property(modules GLOBAL PROPERTY DURIN_PLUGIN_MODULES_${{name}})
    get_property(owners GLOBAL PROPERTY DURIN_PLUGIN_OWNERS_${{name}})
    get_property(roots GLOBAL PROPERTY DURIN_PLUGIN_ROOTS_${{name}})
    file(WRITE "${{CMAKE_BINARY_DIR}}/${{name}}.txt"
        "${{modules}}\n${{owners}}\n${{roots}}\n${{DURIN_PLUGIN_BINARY_WaterRuntime}}\n"
        "${{DURIN_PLUGIN_SOURCE_WaterRuntime}}\n${{DURIN_MODULE_CMAKE_FILE_WaterRuntime}}")
endfunction()
load_project_metadata(Engine)
load_project_metadata(Game)
load_project_metadata(Content)
include("${{DURIN_WORKSPACE_DIR}}/CMake/Deployment/CookCompatibility.cmake")
add_library(Projects OBJECT CMakeLists.txt)
set_target_properties(Projects PROPERTIES LINKER_LANGUAGE CXX)
durin_add_cook_compatibility("${{CMAKE_SOURCE_DIR}}/Engine/Engine.dproject;${{CMAKE_SOURCE_DIR}}/Game/Game.dproject;${{CMAKE_SOURCE_DIR}}/Content/Content.dproject")
get_property(projects GLOBAL PROPERTY DURIN_PLUGIN_PROJECTS)
file(WRITE "${{CMAKE_BINARY_DIR}}/projects" "${{projects}}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    assert (build / "projects").read_text() == "Engine;Game;Content"
    inputs = set((build / "CookCompatibility.inputs").read_text(encoding="utf-8").splitlines()[2:])
    for path in (builtin / "Builtin.dplugin", plugin, builtin_source, editor_source):
        assert path.as_posix() in inputs
    assert not inputs.intersection(path.as_posix() for path in ignored)
    modules = plugin_build.BUILD_RESULTS["Game"].modules
    assert (build / "Game.txt").read_text().splitlines() == [
        ";".join(m.descriptor.name for m in modules), ";".join(m.plugin for m in modules),
        "FoundationRuntime;WaterRuntime",
        (build / "Plugins/Game/Water/WaterRuntime").as_posix(),
        (workspace / "Game/Plugins/Water/Source/WaterRuntime").as_posix(),
        utils.get_module_cmake_file_path("WaterRuntime").as_posix(),
    ]
    configured = build / "configured"
    command = ["ninja", "-C", build]
    subprocess.run(command, check=True)
    assert configured.read_text() == "x"
    (utils.get_project_intermediate_build_dir("Game") / "PluginCatalog.json").touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == "xx"
    plugin.touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == "xxx"
    (workspace / "Game/Configs/Plugins.json").touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == "xxx"
    cook = [*command, "CookCompatibility"]
    subprocess.run(cook, check=True)
    digest = build / "CookCompatibility.sha256"
    previous = digest.read_bytes()
    editor_source.write_text("// changed")
    subprocess.run(cook, check=True)
    assert digest.read_bytes() != previous
    assert configured.read_text() == "xxx"
    builtin_source.unlink()
    subprocess.run(cook, check=True)
    assert builtin_source.as_posix() not in (build / "CookCompatibility.inputs").read_text(encoding="utf-8")


@pytest.mark.parametrize("resolve", [enumerate_plugin_build, resolve_plugins])
@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
def test_project_roots_are_selected_once_per_variant(workspace, monkeypatch, resolve, variant):
    calls = Counter()
    select = configs.ProjectDescriptor.get_enabled_root_modules

    def counted(project, runtime_variant):
        calls[project.name, runtime_variant] += 1
        return select(project, runtime_variant)

    monkeypatch.setattr(configs.ProjectDescriptor, "get_enabled_root_modules", counted)
    resolve(workspace / "Engine", workspace / "Game/Game.dproject", runtime_variant=variant)
    assert calls == Counter((name, target) for name in ("Engine", "Game")
                            for target in ("DurinEditor", "DurinGame"))


@pytest.mark.parametrize("resolve", [enumerate_plugin_build, resolve_plugins])
def test_root_host_applies_through_ordinary_modules(workspace, resolve):
    engine = workspace / "Engine"
    project = workspace / "Game/Game.dproject"
    project.write_text(json.dumps({
        "ProjectName": "Game", "ModuleDirs": {"Root": "Source", "Helper": "Source"},
        "BaseModules": ["Root"], "PluginDependencies": ["Water"],
    }))
    source = project.parent / "Source"
    source.mkdir()
    (source / "Root.dmodule").write_text('{"ModuleName":"Root","PrivateDependencies":["Helper"]}')
    (source / "Helper.dmodule").write_text('{"ModuleName":"Helper","PrivateDependencies":["WaterTools"]}')
    water = project.parent / "Plugins/Water/Water.dplugin"
    plugin = json.loads(water.read_bytes())
    tools = next(mod for mod in plugin["Modules"] if mod["Name"] == "WaterTools")
    tools["Phase"] = "Providers"
    water.write_text(json.dumps(plugin))

    resolve(engine, project, runtime_variant="DurinEditor")
    with pytest.raises(ValueError, match="Runtime-to-Editor dependency.*Root -> Helper -> WaterTools"):
        resolve(engine, project, runtime_variant="DurinGame")

    # A runtime plugin still uses its declared host in an editor build.
    runtime = water.parent / "Source/WaterRuntime/WaterRuntime.dmodule"
    runtime.write_text('{"ModuleName":"WaterRuntime","PrivateDependencies":["Helper"]}')
    with pytest.raises(ValueError, match="Runtime-to-Editor dependency.*WaterRuntime -> Helper -> WaterTools"):
        resolve(engine, project, runtime_variant="DurinEditor")


def test_plugin_expansion_enables_optional_edges_only_after_reaching_target(workspace):
    project = workspace / "Game/Game.dproject"
    project.write_text(json.dumps({
        "ProjectName": "Game", "ModuleDirs": {"Helper": "Source"}, "BaseModules": [],
        "PluginDependencies": ["Foundation"],
    }))
    source = project.parent / "Source"
    source.mkdir()
    (source / "Helper.dmodule").write_text(json.dumps({
        "ModuleName": "Helper", "PrivateDependencies": ["FoundationRuntime"],
    }))
    plugins = project.parent / "Plugins"
    foundation = plugins / "Foundation/Source/FoundationRuntime/FoundationRuntime.dmodule"
    foundation.write_text(json.dumps({
        "ModuleName": "FoundationRuntime", "OptionalPrivateDependencies": ["Helper"],
    }))
    resolve_plugins(workspace / "Engine", project)

    # Water activates Helper, making the optional return edge a real link cycle.
    water = plugins / "Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(water.read_bytes())
    data["DynamicDependencies"] = {"All": ["Helper"]}
    water.write_text(json.dumps(data))
    with pytest.raises(ValueError, match="module dependency cycle.*FoundationRuntime -> Helper -> FoundationRuntime"):
        resolve_plugins(workspace / "Engine", project)


def test_plugin_roots_share_one_workspace_traversal_per_variant(workspace):
    engine = workspace / "Engine/Engine.dproject"
    engine.write_text(json.dumps(dict(ProjectName="Engine", ModuleDirs={"Helper": "Source/Helper"}, BaseModules=[])))
    helper = workspace / "Engine/Source/Helper/Helper.dmodule"
    helper.parent.mkdir(parents=True)
    helper.write_text(json.dumps(dict(ModuleName="Helper")))
    runtime = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(runtime.read_text())
    data["PublicDependencies"].append("Helper")
    runtime.write_text(json.dumps(data))
    empty = workspace / "Empty/Empty.dproject"
    empty.parent.mkdir()
    empty.write_text('{"ProjectName":"Empty"}')
    configs.init_configs([workspace / "Game/Game.dproject", empty])
    with mock.patch.object(configs.module_config, "get_module_config", wraps=configs.get_module_config) as lookup:
        for variant in ("DurinEditor", "DurinGame"):
            lookup.reset_mock()
            assert configs.collect_enabled_modules_for_project("Empty", variant) == set()
            expected = {"WaterRuntime", "FoundationRuntime"}
            if variant == "DurinEditor":
                expected.add("WaterTools")
            assert Counter(call.args[0] for call in lookup.call_args_list) == Counter(expected | {"Helper"})
            lookup.reset_mock()
            assert configs.collect_enabled_modules_for_project("Engine", variant) == {"Helper"}
            assert configs.collect_enabled_modules_for_project("Game", variant) == expected
            assert configs.collect_enabled_modules_for_project("Empty", variant) == set()
            lookup.assert_not_called()
    assert configs.get_module_config("Helper").owning_plugin == ""


def test_without_plugin_roots_cross_project_visits_do_not_enable_foreign_modules(workspace):
    engine = workspace / "Engine"
    (engine / "Engine.dproject").write_text(json.dumps({
        "ProjectName": "Engine", "ModuleDirs": {"Helper": "Source", "Core": "Source"},
        "BaseModules": ["Core"],
    }))
    (engine / "Source").mkdir()
    (engine / "Source/Helper.dmodule").write_text('{"ModuleName":"Helper"}')
    (engine / "Source/Core.dmodule").write_text('{"ModuleName":"Core"}')
    other = workspace / "Other/Other.dproject"
    other.parent.mkdir()
    other.write_text('{"ProjectName":"Other","ModuleDirs":{"Client":"Source"}}')
    (other.parent / "Source").mkdir()
    (other.parent / "Source/Client.dmodule").write_text(
        '{"ModuleName":"Client","PrivateDependencies":["Helper"]}'
    )
    configs.init_configs([other])
    assert configs.collect_enabled_modules_for_project("Other", "DurinGame") == {"Client"}
    assert set(configs.module_config.MODULE_CONFIGS) == {"Client", "Helper"}
    assert configs.collect_enabled_modules_for_project("Engine", "DurinGame") == {"Core"}


def test_platform_dependencies_enable_modules_without_adding_reflection_edges(workspace):
    project = workspace / "Game/Game.dproject"
    project.write_text(json.dumps({
        "ProjectName": "Game", "PluginDependencies": ["Water"], "BaseModules": [],
        "ModuleDirs": {name: "Source" for name in ("SharedHelper", "Bridge", "Dormant")},
    }))
    source = project.parent / "Source"
    source.mkdir()
    for name in ("SharedHelper", "Bridge", "Dormant"):
        data = {"ModuleName": name}
        if name == "Bridge":
            data["PrivateDependencies"] = ["WaterRuntime"]
        (source / f"{name}.dmodule").write_text(json.dumps(data))
    runtime = project.parent / "Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(runtime.read_bytes())
    data["OptionalPrivateDependencies"] = ["Dormant"]
    data["DynamicDependencies"] = {"All": ["SharedHelper"], "Win64": ["Bridge"], "MacOS": ["Missing"]}
    runtime.write_text(json.dumps(data))

    configs.init_configs([project])
    enabled = configs.collect_enabled_modules_for_project("Game", "DurinEditor")
    assert {"SharedHelper", "Bridge"} <= enabled
    assert "Dormant" not in enabled
    assert configs.collect_all_dependent_modules("WaterRuntime") == {"FoundationRuntime"}
    resolve_plugins(workspace / "Engine", project, platform="Win64")
    with pytest.raises(ValueError, match="missing module missing"):
        resolve_plugins(workspace / "Engine", project, platform="MacOS")

    # A dynamic edge can cross a loading cycle. An ordinary link cannot.
    del data["DynamicDependencies"]["Win64"]
    data["PrivateDependencies"] = ["Bridge"]
    runtime.write_text(json.dumps(data))
    with pytest.raises(ValueError, match="module dependency cycle"):
        resolve_plugins(workspace / "Engine", project, platform="Win64")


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


def test_game_does_not_load_or_track_editor_module(workspace):
    engine = workspace / "Engine"
    project = workspace / "Game/Game.dproject"
    editor = enumerate_plugin_build(engine, project, runtime_variant="DurinEditor")
    key = "Plugin/Water/WaterTools"
    editor.locations[key].write_text('{"ModuleName":"Wrong"}')

    game = enumerate_plugin_build(engine, project, runtime_variant="DurinGame")
    assert key not in game.inputs
    assert key not in game.locations
    assert "Plugin/Water/WaterRuntime" in game.inputs
    with pytest.raises(ValueError, match="ModuleName mismatch: WaterTools"):
        enumerate_plugin_build(engine, project, runtime_variant="DurinEditor")


def test_missing_startup_tracks_only_selection_and_skips_unselected_modules(workspace):
    project = workspace / "Game/Game.dproject"
    startup = project.parent / "Configs/Plugins.json"
    startup.unlink()
    build = enumerate_plugin_build(workspace / "Engine", project)
    assert "Startup/Game" not in build.locations
    assert "Startup/Game" not in build.inputs
    assert "Plugin/Water/WaterRuntime" in build.inputs

    build.locations["Plugin/Water/WaterRuntime"].write_text("invalid JSON")
    selection, locations = resolve_plugins(workspace / "Engine", project)
    inputs = {entry["Path"]: entry["Hash"] for entry in selection["Inputs"]}
    assert locations["Startup/Game"] == startup
    assert inputs["Startup/Game"] == fingerprint(b"")
    assert "Plugin/Water" in inputs
    assert "Plugin/Water/WaterRuntime" not in locations
    assert "Plugin/Water/WaterRuntime" not in inputs


def test_required_plugin_cannot_lose_a_disabled_dependency(workspace):
    engine = workspace / "Engine"
    project = workspace / "Game/Game.dproject"
    project.write_text('{"ProjectName":"Game","PluginDependencies":["Water"]}')
    startup = project.parent / "Configs/Plugins.json"
    startup.write_text('{"Plugins":{}}')
    selection, _ = resolve_plugins(engine, project)
    assert [entry["Id"] for entry in selection["Plugins"]] == ["Foundation", "Water"]
    assert "InactivePlugins" not in selection

    startup.write_text('{"Plugins":{"Foundation":false}}')
    with pytest.raises(ValueError, match="Cannot disable project-required plugin Foundation"):
        resolve_plugins(engine, project)


def test_startup_changes_do_not_change_build_catalog(workspace):
    project = workspace / "Game/Game.dproject"
    configs.init_configs([project])
    original = plugin_build.BUILD_RESULTS["Game"].to_catalog()
    (workspace / "Game/Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": True, "Foundation": False}}))
    configs.init_configs([project])
    assert plugin_build.BUILD_RESULTS["Game"].to_catalog() == original
    generate_project_cmake_file("Game")
    assert "Configs/Plugins.json" not in utils.get_project_cmake_file_path("Game").read_text()
    (workspace / "Game/Configs/Plugins.json").write_text("invalid JSON")
    configs.init_configs([project])
    assert plugin_build.BUILD_RESULTS["Game"].to_catalog() == original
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
    assert plugin_build.BUILD_RESULTS["Game"].modules == ()
    assert {m.plugin for m in plugin_build.BUILD_RESULTS["Other"].modules} == {"Water", "Foundation"}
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

    before = plugin_build.BUILD_RESULTS["Game"].to_catalog()
    raw = read_bytes(plugin) + b" \r\n"
    plugin.write_bytes(raw)
    module.write_text('{"ModuleName":"Probe","LinkType":"Static"}')
    reads.clear()
    configs.init_configs([game])
    assert configs.get_module_config("Probe").descriptor.link_type == "Static"
    assert set(reads.values()) == {1}
    after = plugin_build.BUILD_RESULTS["Game"].to_catalog()
    assert before != after
    assert {"Path": "Plugin/Water/WaterRuntime", "Hash": fingerprint(raw)} in after["Inputs"]


def test_plugin_read_does_not_bypass_module_schema(workspace):
    path = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    data = json.loads(path.read_bytes())
    data["LinkType"] = "Invalid"
    path.write_text(json.dumps(data))
    with pytest.raises(JsonContractError, match="LinkType"):
        configs.init_configs([workspace / "Game/Game.dproject"])
