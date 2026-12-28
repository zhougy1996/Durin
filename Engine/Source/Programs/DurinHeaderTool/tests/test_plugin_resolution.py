import json
import subprocess
import sys
from pathlib import Path

import pytest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinHeaderTool"))
sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinBuild"))
sys.path.insert(0, str(ROOT / "Tools/DurinDevTool"))

from durin_build.json_contract import SCHEMA_DIR
from durin_build.plugin_config import canonical, enumerate_plugin_build, resolve_plugins
from durin_dev_tool.errors import DevToolError
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.config.project_config import read_project_descriptor
from durin_dev_tool.workspace.descriptors import load_module_descriptor, load_project_descriptor
from durin_dev_tool.workspace.manifest import load_workspace_manifest
from durin_dev_tool.workspace.plugins import resolve_plugins as resolve_devtool

CASES = json.loads((ROOT / "Engine/Tests/Native/PluginResolutionTests/Data/Cases.json").read_text(encoding="utf-8"))["Cases"]


def test_project_dependencies_do_not_import_plugin_resolver(tmp_path):
    code = """
import sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
from durin_build.project_config import ProjectDescriptor
path = Path("Game.dproject")
data = {"ProjectName": "Game"}
assert ProjectDescriptor.from_data(path, data).plugin_dependencies == ()
data["PluginDependencies"] = ["Water", "_Base2"]
assert ProjectDescriptor.from_data(path, data).plugin_dependencies == ("Water", "_Base2")
assert "durin_build.plugin_config" not in sys.modules
assert "durin_build.descriptor_context" not in sys.modules
from durin_build.descriptor_context import DescriptorContext
path.write_text('{"ProjectName":"Game"}')
assert DescriptorContext().load_project(path).name == "Game"
assert "durin_build.module_config" not in sys.modules
assert "durin_build.plugin_config" not in sys.modules
"""
    subprocess.run([sys.executable, "-I", "-c", code, ROOT / "Engine/Source/Programs/DurinBuild"],
                   check=True, cwd=tmp_path)


@pytest.mark.parametrize("dependencies", [
    None, "Water", [1], ["9Water"], ["Water-Tools"], ["Water", "water"],
])
def test_invalid_project_plugin_dependencies(tmp_path, dependencies):
    project = tmp_path / "Engine.dproject"
    project.write_text(json.dumps(dict(ProjectName="Engine", PluginDependencies=dependencies)))
    for load in (read_project_descriptor, load_project_descriptor):
        with pytest.raises((ValueError, DevToolError), match="PluginDependencies"):
            load(project)
    for resolve in (enumerate_plugin_build, resolve_plugins):
        with pytest.raises(ValueError, match="Engine.dproject.*PluginDependencies"):
            resolve(tmp_path, project)


@pytest.mark.parametrize("tool,consumer", [
    ("Engine/Source/Programs/DurinHeaderTool", "durin_header_tool.config.plugin_build"),
    ("Tools/DurinDevTool", "durin_dev_tool.workspace.plugins"),
])
def test_tool_finds_shared_resolver_in_isolation(tool, consumer, tmp_path):
    # Neither tool should rely on the other having initialized Python's search path.
    code = """
import importlib, sys
from pathlib import Path
sys.path.insert(0, sys.argv[1])
importlib.import_module(sys.argv[2])
assert Path(sys.modules["durin_build.plugin_config"].__file__).resolve() == Path(sys.argv[3])
"""
    resolver = ROOT / "Engine/Source/Programs/DurinBuild/durin_build/plugin_config.py"
    subprocess.run([sys.executable, "-I", "-c", code, ROOT / tool, consumer, resolver],
                   check=True, cwd=tmp_path)


@pytest.mark.parametrize("case", CASES, ids=lambda case: case["Name"])
def test_shared_native_and_python_contract(case, tmp_path):
    for relative, text in case["Files"].items():
        path = tmp_path / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(text.encode("utf-8"))
    args = (tmp_path / "Engine", tmp_path / "Game/Game.dproject")
    kwargs = dict(runtime_variant=case["Variant"], platform=case.get("Platform", "Win64"))
    if "Error" in case:
        with pytest.raises(ValueError) as caught:
            resolve_plugins(*args, **kwargs)
        with pytest.raises(DevToolError) as dev_error:
            resolve_devtool(*args, **kwargs)
        assert str(dev_error.value) == str(caught.value)
        assert case["Error"] in str(caught.value)
        assert str(tmp_path) in str(caught.value)
        if "Chain" in case:
            assert case["Chain"] in str(caught.value)
    else:
        manifest, locations = resolve_plugins(*args, **kwargs)
        assert canonical(manifest) == case["Manifest"]
        assert str(tmp_path) not in canonical(manifest)
        assert all(path.is_absolute() for path in locations.values())
        assert resolve_devtool(*args, **kwargs)[0] == manifest
        schema = json.loads((SCHEMA_DIR / "durin-plugin-selection.schema.json").read_text())
        Draft202012Validator(schema).validate(manifest)


def test_module_readers_agree_on_declared_and_platform_dependencies(tmp_path):
    path = tmp_path / "Fixture.dmodule"
    runtime_file = {"Source": "Data/a", "Destination": "a", "Kind": "RuntimeData"}
    path.write_text(json.dumps({
        "ModuleName": "Fixture", "LinkType": "Static", "PCH": "SharedPCH_Core",
        "PrivateDependencies": ["A"], "PublicDependencies": ["B"],
        "OptionalPrivateDependencies": ["C"], "OptionalPublicDependencies": ["D"],
        "DynamicDependencies": {"All": ["E"], "Win64": ["F"], "MacOS": ["G"]},
        "RuntimeFiles": [runtime_file],
    }), encoding="utf-8")
    module = DurinModuleConfig.from_file(path, "Game")
    tool = load_module_descriptor(path, "Game")
    assert module.descriptor == tool
    assert tool.owning_project == module.owning_project == "Game"
    assert tool.dependencies == ("A", "B", "C", "D", "E", "F", "G")
    win = tool.dependencies_for("Win64")
    assert win.required == ("A", "B")
    assert win.optional == ("C", "D")
    assert win.dynamic == ("E", "F")
    assert tool.dependencies_for("MacOS").dynamic == ("E", "G")
    assert tool.dependencies_for("Other").dynamic == ("E",)
    assert tool.dependencies_for(None).dynamic == ("E", "F", "G")
    assert tool.runtime_files == (runtime_file,)


@pytest.mark.parametrize("key", [
    "PrivateDependencies", "PublicDependencies", "OptionalPrivateDependencies", "OptionalPublicDependencies",
])
def test_module_readers_reject_case_collisions(tmp_path, key):
    path = tmp_path / "Fixture.dmodule"
    path.write_text(json.dumps({"ModuleName": "Fixture", key: ["Core", "core"]}), encoding="utf-8")
    with pytest.raises(ValueError, match=f"{key}.*duplicate"):
        DurinModuleConfig.from_file(path)
    with pytest.raises(DevToolError, match=f"{key}.*duplicate"):
        load_module_descriptor(path, "Game")


def test_workspace_project_readers_agree():
    projects = load_workspace_manifest(ROOT)
    paths = [project.path for project in projects]
    for project in projects:
        dht = read_project_descriptor(project.path)
        assert project == dht, project.name
        for variant in ("DurinEditor", "DurinGame"):
            extra = project.extra_modules.get(variant)
            expected = set(project.base_modules).union(extra.modules if extra else ())
            assert set(dht.get_enabled_root_modules(variant)) == expected, (project.name, variant)
            result, _ = resolve_plugins(ROOT / "Engine", project.path, runtime_variant=variant, project_files=paths)
            assert isinstance(result["Plugins"], list) and isinstance(result["Modules"], list)


@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
@pytest.mark.parametrize("enabled", [True, False, None])
def test_engine_water_plugin_is_explicitly_selected(tmp_path, variant, enabled):
    project = tmp_path / "WaterValidation.dproject"
    descriptor = dict(ProjectName="WaterValidation", BaseModules=[])
    if enabled is not None:
        (tmp_path / "Configs").mkdir()
        (tmp_path / "Configs/Plugins.json").write_text(json.dumps({"Plugins": {"Water": enabled}}))
    project.write_text(json.dumps(descriptor), encoding="utf-8")
    projects = [entry.path for entry in load_workspace_manifest(ROOT)]
    options = dict(runtime_variant=variant, project_files=projects)
    selection, locations = resolve_plugins(ROOT / "Engine", project, **options)
    build = enumerate_plugin_build(ROOT / "Engine", project, **options)
    catalog = build.to_catalog()
    expected = ["Water"] if enabled else []
    modules = ["Water", "WaterEditor"] if variant == "DurinEditor" else ["Water"]
    assert [item["Id"] for item in selection["Plugins"]] == expected
    assert [item["Name"] for item in selection["Modules"]] == (modules if enabled else [])
    assert [item["Name"] for item in catalog["Modules"]] == modules
    assert [item.descriptor.name for item in build.modules] == modules
    assert all(item.descriptor.owning_project == "Engine" for item in build.modules)
    assert all(item.plugin == "Water" for item in build.modules)
    assert not any(key.startswith("Startup/") for key in build.locations)
    assert locations["Plugin/Water"] == ROOT / "Engine/Plugins/Water/Water.dplugin"
    if enabled:
        assert selection["Modules"][0]["Host"] == "Runtime"
        assert selection["Modules"][0]["Phase"] == "Providers"
        assert locations["Plugin/Water/Water"].name == "Water.dmodule"
    else:
        assert "Plugin/Water/Water" not in locations


@pytest.mark.parametrize("name", ["durin-plugin.schema.json", "durin-plugin-selection.schema.json", "durin-plugin-build.schema.json"])
def test_plugin_schemas(name):
    Draft202012Validator.check_schema(json.loads((SCHEMA_DIR / name).read_text()))


@pytest.mark.parametrize('case', json.loads((ROOT / 'Engine/Tests/Native/PluginResolutionTests/Data/Projects.json').read_text())['Cases'], ids=lambda case: case['Name'])
def test_shared_project_descriptor_contract(case, tmp_path):
    path=tmp_path/'Fixture.dproject'
    path.write_text(case['Source'])
    if not case['Valid']:
        with pytest.raises(ValueError):
            read_project_descriptor(path)
        with pytest.raises(DevToolError):
            load_project_descriptor(path)
    else:
        project = read_project_descriptor(path)
        tool = load_project_descriptor(path)
        assert project.get_enabled_root_modules("DurinGame") == case["Game"]
        assert project.get_enabled_root_modules("DurinEditor") == case["Editor"]
        source = json.loads(case["Source"])
        assert list(tool.base_modules) == source.get("BaseModules", list(source.get("ModuleDirs", {})))
        assert tool == project
        assert project.plugin_dependencies == tuple(source.get("PluginDependencies", []))


@pytest.mark.parametrize("fields", [
    {"ModuleDirs": {"Game": "Source/Game", "game": "Source/Other"}},
    {"BaseModules": ["Game", "game"]},
    {"ExtraModules": {"Editor": {"Modules": []}, "editor": {"Modules": []}}},
    {"ExtraModules": {"Editor": {"Modules": ["Game", "game"]}}},
])
def test_project_readers_reject_case_collisions(tmp_path, fields):
    path = tmp_path / "Fixture.dproject"
    path.write_text(json.dumps({"ProjectName": "Fixture", **fields}), encoding="utf-8")
    with pytest.raises(ValueError, match="duplicate"):
        read_project_descriptor(path)
    with pytest.raises(DevToolError, match="duplicate"):
        load_project_descriptor(path)


def test_project_readers_resolve_test_root_and_preserve_edit_source(tmp_path):
    path = tmp_path / "Fixture.dproject"
    source = '{\r\n  "ProjectName": "Fixture",\r\n  "Tests": {"Native": {"Root": "Tests/Native"}}\r\n}\r\n'
    path.write_bytes(source.encode())
    project = read_project_descriptor(path)
    tool = load_project_descriptor(path)
    assert project == tool
    assert project.native_test_root == tmp_path.resolve() / "Tests/Native"
    assert tool.source_text == source


def test_project_module_ownership_is_one_way():
    projects=json.loads((ROOT/'Engine/Source/Runtime/Projects/Projects.dmodule').read_text())
    core=json.loads((ROOT/'Engine/Source/Runtime/Core/Core.dmodule').read_text())
    dependency_fields=('PublicDependencies','PrivateDependencies','OptionalPublicDependencies','OptionalPrivateDependencies')
    assert {item for key in dependency_fields for item in projects.get(key,[])}=={'Core'}
    assert not ({item for key in dependency_fields for item in core.get(key,[])} & {'Projects','Engine','DurinEd','Renderer'})
    paths=(ROOT/'Engine/Source/Runtime/Core/Private/Misc/Paths.cpp').read_text()
    assert 'FJson' not in paths and 'ParseProjectMounts' not in paths
    assert '"ProjectName"' not in paths and '"ModuleDirs"' not in paths


def test_build_manifest_requires_complete_native_identity():
    validator = Draft202012Validator(json.loads((SCHEMA_DIR / "durin-plugin-build.schema.json").read_text()))
    inventory = dict(SchemaVersion=2, Inputs=[], Binaries=[],
                     Identity=dict(EngineBuild="revision", Platform="Win64", Architecture="x64",
                                   Configuration="Debug", RuntimeVariant="DurinGame", ToolchainABI="msvc-profile"))
    validator.validate(inventory)
    for field in list(inventory["Identity"]):
        invalid = json.loads(json.dumps(inventory))
        del invalid["Identity"][field]
        assert list(validator.iter_errors(invalid))
    inventory["Binaries"] = [dict(Module="Water", Owner="Water", Path="Runtime/Water.dll", RuntimeDependencies=[])]
    validator.validate(inventory)
    for path in ("../Escape.dll", "D:/Escape.dll", "/Escape.dll", "Runtime/../Escape.dll", "Runtime\\Escape.dll"):
        inventory["Binaries"][0]["Path"] = path
        assert list(validator.iter_errors(inventory))


def test_input_order_and_relocation_do_not_change_selection(tmp_path):
    case = next(case for case in CASES if case["Name"] == "DependencyEditor")
    results = []
    for folder, files in (("First", case["Files"].items()), ("Second", reversed(list(case["Files"].items())))):
        root = tmp_path / folder
        for relative, text in files:
            path = root / relative
            path.parent.mkdir(parents=True, exist_ok=True)
            path.write_bytes(text.encode("utf-8"))
        results.append(resolve_plugins(root / "Engine", root / "Game/Game.dproject")[0])
    assert results[0] == results[1]
    descriptor = tmp_path / "Second/Game/Plugins/Water/Water.dplugin"
    descriptor.write_bytes(descriptor.read_bytes() + b"\n")
    assert resolve_plugins(tmp_path / "Second/Engine", tmp_path / "Second/Game/Game.dproject")[0]["Fingerprint"] != results[0]["Fingerprint"]


@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
def test_runtime_plugin_can_consume_real_engine_module_graph(tmp_path, variant):
    projects = []
    for name in ("Engine", "Sandbox"):
        relative = Path(name) / (name + ".dproject")
        data = json.loads((ROOT / relative).read_text())
        if name == "Sandbox":
            data["PluginDependencies"] = ["Probe"]
        target = tmp_path / relative
        target.parent.mkdir(parents=True)
        target.write_text(json.dumps(data))
        projects.append(target)
        for module, directory in data["ModuleDirs"].items():
            relative_module = Path(name) / directory / (module + ".dmodule")
            dest = tmp_path / relative_module
            dest.parent.mkdir(parents=True, exist_ok=True)
            dest.write_bytes((ROOT / relative_module).read_bytes())
    plugin_root = tmp_path / "Sandbox/Plugins/Probe"
    plugin_root.mkdir(parents=True)
    (plugin_root / "Probe.dplugin").write_text(json.dumps(dict(
        SchemaVersion=1, Id="Probe", Modules=[dict(Name="Probe", Path=".")])))
    (plugin_root / "Probe.dmodule").write_text(json.dumps(dict(ModuleName="Probe", PublicDependencies=["Engine"])))
    manifest, _ = resolve_plugins(tmp_path / "Engine", tmp_path / "Sandbox/Sandbox.dproject",
                                  runtime_variant=variant, project_files=projects)
    assert [module["Name"] for module in manifest["Modules"]] == ["Probe"]


def test_discovery_rejects_symbolic_root(tmp_path):
    engine = tmp_path / "Engine"
    engine.mkdir()
    project = engine / "Engine.dproject"
    project.write_text('{"ProjectName":"Engine"}')
    (engine / "BuiltinPlugins.json").write_text('{"Descriptors":["Probe.dplugin"]}')
    target = tmp_path / "Outside"
    target.mkdir()
    try:
        (engine / "Plugins").symlink_to(target, target_is_directory=True)
    except OSError:
        pytest.skip("symbolic link creation unavailable")
    with pytest.raises(ValueError, match="symbolic"):
        resolve_plugins(engine, project)
