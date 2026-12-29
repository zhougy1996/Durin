import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from plugin_cases import DEPENDENCY_EDITOR, ROOT, write_case

sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinBuildTool"))
from durin_build_tool import plugin_inventory
from durin_build.json_contract import SCHEMA_DIR, schema_validator
from durin_build.plugin_config import enumerate_plugin_build, resolve_plugins


@pytest.fixture
def workspace(tmp_path):
    write_case(tmp_path, DEPENDENCY_EDITOR.items())
    return tmp_path


def write_project(root, name, modules=None, **fields):
    directory = root / name
    directory.mkdir(exist_ok=True)
    descriptor = directory / f"{name}.dproject"
    if modules:
        fields["ModuleDirs"] = {module: f"Source/{module}" for module in modules}
        for module, settings in modules.items():
            source = directory / "Source" / module
            source.mkdir(parents=True, exist_ok=True)
            (source / f"{module}.dmodule").write_text(json.dumps({"ModuleName": module, **settings}))
    descriptor.write_text(json.dumps({"ProjectName": name, **fields}))
    return descriptor


def update_descriptor(path, **fields):
    path.write_text(json.dumps({**json.loads(path.read_bytes()), **fields}))


def output(workspace, name="Game", variant="DurinEditor"):
    return workspace / name / "Intermediate/Build/Win64" / variant


def prepare(workspace, *projects, variant="DurinEditor", error=None):
    command = [sys.executable, "-I", Path(__file__).with_name("prepare_plugin_workspace.py"),
               "prepare_workspace_build", "--runtime-variant", variant]
    for name in projects:
        command.extend(["--project-file", workspace / name / f"{name}.dproject"])
    result = subprocess.run(command, cwd=workspace, capture_output=True, text=True)
    if error:
        assert result.returncode != 0 and error in result.stderr, result.stderr
    else:
        assert result.returncode == 0, result.stderr
        return json.loads(result.stdout)


@pytest.mark.parametrize("resolve", [enumerate_plugin_build, resolve_plugins])
def test_root_must_be_registered_by_its_own_project(workspace, resolve):
    write_project(workspace, "Engine", {"Helper": {}}, BaseModules=[])
    game = write_project(workspace, "Game", ExtraModules={"DurinEditor": {"Modules": ["Helper"]}})
    with pytest.raises(ValueError, match="Game.dproject.*does not define root module.*Helper.*DurinEditor"):
        resolve(workspace / "Engine", game)


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
def test_generated_plugin_registration_uses_dht_facts(workspace, variant):
    builtin = workspace / "Engine/Plugins/Probe"
    builtin.mkdir(parents=True)
    (workspace / "Engine/BuiltinPlugins.json").write_text('{"Descriptors":["Probe/Probe.dplugin"]}')
    (builtin / "Probe.dplugin").write_text(json.dumps({
        "SchemaVersion": 1, "Id": "Probe", "Modules": [{"Name": "ProbeRuntime", "Path": "."}],
    }))
    (builtin / "ProbeRuntime.dmodule").write_text('{"ModuleName":"ProbeRuntime"}')
    content = write_project(workspace, "Content")
    plugin = content.parent / "Plugins/Assets/Assets.dplugin"
    plugin.parent.mkdir(parents=True)
    plugin.write_text('{"SchemaVersion":1,"Id":"Assets","Content":"Data"}')
    prepare(workspace, "Engine", "Game", "Content", variant=variant)
    build = workspace / "build tree"
    game = output(workspace, "Game", variant)
    runtime = game / "Plugins/Water/WaterRuntime"
    assert (runtime / "WaterRuntimeAPI.h").is_file()
    catalog = game / "PluginCatalog.json"
    modules = json.loads(catalog.read_bytes())["Modules"]
    assert workspace.as_posix() not in catalog.read_text()
    # Registration must use the supplied metadata without parsing the catalog again.
    catalog.write_text("invalid JSON")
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
function(load_project_metadata name)
    include("${{CMAKE_SOURCE_DIR}}/${{name}}/Intermediate/Build/Win64/{variant}/${{name}}.project.cmake")
    get_property(roots GLOBAL PROPERTY DURIN_PLUGIN_ROOTS_${{name}})
    file(WRITE "${{CMAKE_BINARY_DIR}}/${{name}}.txt"
        "${{DURIN_PROJECT_PLUGIN_MODULES}}\n${{roots}}\n${{DURIN_PLUGIN_BINARY_WaterRuntime}}\n"
        "${{DURIN_PLUGIN_SOURCE_WaterRuntime}}\n${{DURIN_MODULE_CMAKE_FILE_WaterRuntime}}")
endfunction()
load_project_metadata(Engine)
load_project_metadata(Game)
load_project_metadata(Content)
get_property(projects GLOBAL PROPERTY DURIN_PLUGIN_PROJECTS)
file(WRITE "${{CMAKE_BINARY_DIR}}/projects" "${{projects}}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    assert set((build / "projects").read_text().split(";")) == {"Engine", "Game", "Content"}
    assert (build / "Engine.txt").read_text().splitlines()[0] == "ProbeRuntime"
    expected = ["FoundationRuntime", "WaterRuntime"]
    if variant == "DurinEditor":
        expected.append("WaterTools")
    assert {m["Name"] for m in modules} == {"ProbeRuntime", *expected}
    owned, roots, binary, source, metadata = (build / "Game.txt").read_text().splitlines()
    assert owned.split(";") == expected
    assert set(roots.split(";")) == {"ProbeRuntime", "FoundationRuntime", "WaterRuntime"}
    assert Path(binary) == build / "Plugins/Game/Water/WaterRuntime"
    assert Path(source) == workspace / "Game/Plugins/Water/Source/WaterRuntime"
    assert Path(metadata) == runtime / "WaterRuntime.module.cmake"
    configured = build / "configured"
    command = ["ninja", "-C", build]

    def check_configurations(count):
        subprocess.run(command, check=True)
        assert configured.read_text() == "x" * count

    check_configurations(1)
    catalog.touch()
    check_configurations(2)
    plugin.touch()
    check_configurations(3)
    (workspace / "Game/Configs/Plugins.json").touch()
    check_configurations(3)
    (workspace / "Game/Plugins/NewPlugin").mkdir()
    check_configurations(4)
    check_configurations(4)


@pytest.mark.parametrize("resolve", [enumerate_plugin_build, resolve_plugins])
def test_root_host_applies_through_ordinary_modules(workspace, resolve):
    engine = workspace / "Engine"
    game = write_project(workspace, "Game", {
        "Root": {"PrivateDependencies": ["Helper"]},
        "Helper": {"PrivateDependencies": ["WaterTools"]},
    }, BaseModules=["Root"], PluginDependencies=["Water"])
    water = game.parent / "Plugins/Water/Water.dplugin"
    plugin = json.loads(water.read_bytes())
    tools = next(mod for mod in plugin["Modules"] if mod["Name"] == "WaterTools")
    tools["Phase"] = "Providers"
    water.write_text(json.dumps(plugin))

    resolve(engine, game, runtime_variant="DurinEditor")
    with pytest.raises(ValueError, match="Runtime-to-Editor dependency.*Root -> Helper -> WaterTools"):
        resolve(engine, game, runtime_variant="DurinGame")

    # A runtime plugin still uses its declared host in an editor build.
    runtime = water.parent / "Source/WaterRuntime/WaterRuntime.dmodule"
    runtime.write_text('{"ModuleName":"WaterRuntime","PrivateDependencies":["Helper"]}')
    with pytest.raises(ValueError, match="Runtime-to-Editor dependency.*WaterRuntime -> Helper -> WaterTools"):
        resolve(engine, game, runtime_variant="DurinEditor")


def test_plugin_expansion_enables_optional_edges_only_after_reaching_target(workspace):
    game = write_project(workspace, "Game", {"Helper": {"PrivateDependencies": ["FoundationRuntime"]}},
                         BaseModules=[], PluginDependencies=["Foundation"])
    plugins = game.parent / "Plugins"
    update_descriptor(plugins / "Foundation/Source/FoundationRuntime/FoundationRuntime.dmodule",
                      OptionalPrivateDependencies=["Helper"])
    resolve_plugins(workspace / "Engine", game)
    update_descriptor(plugins / "Water/Source/WaterRuntime/WaterRuntime.dmodule", DynamicDependencies={"All": ["Helper"]})
    with pytest.raises(ValueError, match="module dependency cycle.*FoundationRuntime -> Helper -> FoundationRuntime"):
        resolve_plugins(workspace / "Engine", game)


@pytest.mark.parametrize("plugin_root", [False, True])
def test_cross_project_dependency_is_enabled_for_its_owner_only_with_plugin_roots(workspace, plugin_root):
    write_project(workspace, "Engine", {"Helper": {}, "Core": {}}, BaseModules=["Core"])
    if plugin_root:
        update_descriptor(workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule",
                          PublicDependencies=["FoundationRuntime", "Helper"])
        prepare(workspace, "Engine", "Game")
    else:
        write_project(workspace, "Other", {"Client": {"PrivateDependencies": ["Helper"]}})
        prepare(workspace, "Other", "Engine")
        assert (output(workspace, "Other") / "Client/Client.module.cmake").exists()
    engine = output(workspace, "Engine")
    assert (engine / "Core/Core.module.cmake").exists()
    assert (engine / "Helper/Helper.module.cmake").exists() == plugin_root


def test_platform_dependencies_enable_modules_without_adding_reflection_edges(workspace):
    game = write_project(workspace, "Game", {
        "SharedHelper": {}, "Bridge": {"PrivateDependencies": ["WaterRuntime"]}, "Dormant": {},
    }, BaseModules=[], PluginDependencies=["Water"])
    runtime = game.parent / "Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"
    update_descriptor(runtime, OptionalPrivateDependencies=["Dormant"],
                      DynamicDependencies={"All": ["SharedHelper"], "Win64": ["Bridge"], "MacOS": ["Missing"]})
    for directory in (runtime.parent, game.parent / "Source/Bridge", game.parent / "Source/SharedHelper",
                      game.parent / "Plugins/Foundation/Source/FoundationRuntime"):
        (directory / "Public").mkdir()
        (directory / "Public/Type.h").write_text(f"DSTRUCT() struct F{directory.name} {{}};")
    prepare(workspace, "Game")
    build = output(workspace)
    for name in ("SharedHelper", "Bridge"):
        assert f"{name}.export" in (build / name / f"{name}.module.cmake").read_text()
    assert not (build / "Dormant/Dormant.module.cmake").exists()
    metadata = (build / "Plugins/Water/WaterRuntime/WaterRuntime.module.cmake").read_text()
    assert "FoundationRuntime.export" in metadata
    assert "Bridge.export" not in metadata and "SharedHelper.export" not in metadata
    with pytest.raises(ValueError, match="missing module missing"):
        resolve_plugins(workspace / "Engine", game, platform="MacOS")

    # A dynamic edge can cross a loading cycle. An ordinary link cannot.
    update_descriptor(runtime, DynamicDependencies={"All": ["SharedHelper"]}, PrivateDependencies=["Bridge"])
    with pytest.raises(ValueError, match="module dependency cycle"):
        resolve_plugins(workspace / "Engine", game, platform="Win64")


def test_inventory_is_exact_and_configuration_isolated(tmp_path):
    selection = tmp_path / "Selection.json"
    selection.write_text(json.dumps(dict(Inputs=[dict(Path="Plugin/Water", Hash="0123456789abcdef")])))
    module, dependency = tmp_path / "Module.dll", tmp_path / "Core.dll"
    module.write_bytes(b"module")
    dependency.write_bytes(b"core")
    inputs = tmp_path / "Inventory.inputs"
    validator = schema_validator(SCHEMA_DIR / "durin-plugin-build.schema.json")
    configurations = ("Debug", "Release")
    for configuration in configurations:
        inputs.write_text(f"engine-build\nWin64\nx64\n{configuration}\nDurinGame\nMSVC-19\nModule\tWater\tCore;\n---\nModule\t{module}\nCore\t{dependency}\n")
        result = plugin_inventory.publish(selection, inputs, tmp_path / configuration)
        validator.validate(result)
        assert result["Binaries"][0]["RuntimeDependencies"] == ["Runtime/Core.dll"]
    for configuration in configurations:
        manifest = json.loads((tmp_path / configuration / "PluginBuild.json").read_bytes())
        assert manifest["Identity"]["Configuration"] == configuration
    inputs.write_text("engine-build\nWin64\nx64\nDebug\nDurinGame\nMSVC-19\n---\n")
    result = plugin_inventory.publish(selection, inputs, tmp_path / "Debug")
    assert result["Binaries"] == []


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
    (project.parent / "Plugins/Water/Source/WaterTools/WaterTools.dmodule").write_text('{"ModuleName":"Wrong"}')
    game = enumerate_plugin_build(engine, project, runtime_variant="DurinGame")
    inputs = {entry["Path"] for entry in game.to_catalog()["Inputs"]}
    assert "Plugin/Water/WaterTools" not in inputs
    assert "Plugin/Water/WaterRuntime" in inputs
    with pytest.raises(ValueError, match="ModuleName mismatch: WaterTools"):
        enumerate_plugin_build(engine, project, runtime_variant="DurinEditor")


def test_missing_startup_tracks_only_selection_and_skips_unselected_modules(workspace):
    project = workspace / "Game/Game.dproject"
    startup = project.parent / "Configs/Plugins.json"
    startup.unlink()
    (project.parent / "Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule").write_text("invalid JSON")
    selection, locations = resolve_plugins(workspace / "Engine", project)
    inputs = {entry["Path"] for entry in selection["Inputs"]}
    assert locations["Startup/Game"] == startup
    assert "Startup/Game" in inputs
    assert "Plugin/Water" in inputs
    assert "Plugin/Water/WaterRuntime" not in inputs
    startup.write_text('{"Plugins":{}}')
    updated, _ = resolve_plugins(workspace / "Engine", project)
    assert updated["Fingerprint"] != selection["Fingerprint"]


def test_required_plugin_cannot_lose_a_disabled_dependency(workspace):
    engine = workspace / "Engine"
    project = write_project(workspace, "Game", PluginDependencies=["Water"])
    startup = project.parent / "Configs/Plugins.json"
    startup.write_text('{"Plugins":{}}')
    selection, _ = resolve_plugins(engine, project)
    assert [entry["Id"] for entry in selection["Plugins"]] == ["Foundation", "Water"]

    startup.write_text('{"Plugins":{"Foundation":false}}')
    with pytest.raises(ValueError, match="Cannot disable project-required plugin Foundation"):
        resolve_plugins(engine, project)


def test_startup_choices_do_not_change_build_catalog(workspace):
    engine = workspace / "Engine"
    game = workspace / "Game/Game.dproject"
    startup = game.parent / "Configs/Plugins.json"
    original = enumerate_plugin_build(engine, game).to_catalog()
    assert "Startup/Game" not in {item["Path"] for item in original["Inputs"]}
    startup.write_text("invalid JSON")
    assert enumerate_plugin_build(engine, game).to_catalog() == original


def test_build_discovers_plugins_in_other_workspace_projects(workspace):
    other = write_project(workspace, "Other", BaseModules=[])
    (workspace / "Game/Plugins").rename(other.parent / "Plugins")
    prepare(workspace, "Game", "Other")
    assert not json.loads((output(workspace) / "PluginCatalog.json").read_bytes())["Modules"]
    catalog = json.loads((output(workspace, "Other") / "PluginCatalog.json").read_bytes())
    assert {m["Owner"] for m in catalog["Modules"]} == {"Water", "Foundation"}
    assert not resolve_plugins(workspace / "Engine", other)[0]["Modules"]


def test_workspace_preparation_cleans_only_owned_variant(workspace):
    write_project(workspace, "Other", {"Dormant": {}}, BaseModules=[])
    stale = output(workspace, "Other") / "Dormant"
    retained = [output(workspace, "Other", "DurinGame") / "Dormant", output(workspace) / "Dormant"]
    for directory in [stale, *retained]:
        directory.mkdir(parents=True)
    prepare(workspace, "Game", "Other")
    assert all((output(workspace, name) / f"{name}.project.cmake").exists() for name in ("Game", "Other"))
    assert not (output(workspace, "Engine") / "Engine.project.cmake").exists()
    assert not stale.exists()
    assert all(directory.is_dir() for directory in retained)


def test_each_descriptor_is_read_once_per_invocation(workspace):
    write_project(workspace, "Engine", {"Probe": {}})
    plugin = workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule"

    def load():
        reads = prepare(workspace, "Engine", "Game")
        assert set(reads) == {str(p.relative_to(workspace)) for p in workspace.rglob("*.d*")
                              if p.suffix in {".dproject", ".dmodule", ".dplugin"}}
        assert set(reads.values()) == {1}
        catalog = json.loads((output(workspace) / "PluginCatalog.json").read_bytes())
        return {item["Path"]: item["Hash"] for item in catalog["Inputs"]}

    before = load()
    plugin.write_bytes(plugin.read_bytes() + b" \r\n")
    after = load()
    assert before["Plugin/Water/WaterRuntime"] != after["Plugin/Water/WaterRuntime"]


def test_disabled_plugin_still_requires_valid_module(workspace):
    (workspace / "Game/Configs/Plugins.json").write_text('{"Plugins":{"Water":false}}')
    update_descriptor(workspace / "Game/Plugins/Water/Source/WaterRuntime/WaterRuntime.dmodule", LinkType="Invalid")
    prepare(workspace, "Game", error="LinkType")
