import json
from collections import Counter
from pathlib import Path

import pytest

from durin_dev_tool.errors import DevToolError
from durin_dev_tool.scaffolding import planning, transaction
from durin_dev_tool.scaffolding.models import ModuleCreationRequest, ProjectCreationRequest
from durin_dev_tool.workspace.descriptors import load_workspace_descriptors
from durin_dev_tool.workspace.manifest import load_workspace_manifest, read_workspace_index
from durin_dev_tool.workspace.plugins import resolve_plugins
from durin_build.descriptor_context import DescriptorContext
from .scaffolding_fixtures import SANDBOX, create_workspace, write_json


MODULE = Path("Sandbox/Source/Runtime/Sandbox/Sandbox.dmodule")


def plan_module(root, *, name="Gameplay", project=SANDBOX, dependencies=()):
    request = ModuleCreationRequest(name, project_path=project, private_dependencies=dependencies)
    return planning.plan_module_creation(request, root)


def plan_project(root):
    return planning.plan_project_creation(ProjectCreationRequest("MyGame", Path("MyGame")), root)


def update_sandbox(root, **fields):
    path = root / SANDBOX
    write_json(path, {**json.loads(path.read_bytes()), **fields})


@pytest.fixture
def workspace(tmp_path):
    create_workspace(tmp_path, with_manifest=True)
    return tmp_path


def test_manifest_is_authoritative_and_preserves_empty_test_project(workspace):
    ignored = workspace / "Unregistered"
    ignored.mkdir()
    (ignored / "Bad.dproject").write_text("invalid")
    entries = load_workspace_manifest(workspace)
    assert [p.name for p in entries] == ["Engine", "Sandbox"]
    assert entries[1].native_test_root == workspace / "Sandbox/Tests/Native"


@pytest.mark.parametrize("value", ["../outside", ".", "/absolute", "Tests;Other"])
def test_test_root_rejects_unbounded_paths(workspace, value):
    update_sandbox(workspace, Tests={"Native": {"Root": value}})
    with pytest.raises(DevToolError, match="Tests.Native.Root"):
        load_workspace_manifest(workspace)


@pytest.mark.parametrize("projects, error", [
    (["Engine/Engine.dproject"] * 2, "Projects"),
    (["Sandbox/Sandbox.dproject", "Engine/Engine.dproject"], "begin with Engine"),
    (["Engine/Engine.dproject", "../Elsewhere/Other.dproject"], "stay inside"),
    (["Engine/Engine.dproject", "Bad[Path/Game.dproject"], "Unsupported CMake"),
])
def test_invalid_manifest_membership(workspace, projects, error):
    write_json(workspace / "Durin.dworkspace", {"Projects": projects})
    with pytest.raises(DevToolError, match=error):
        load_workspace_manifest(workspace)


@pytest.mark.parametrize("relative, error", [
    ("Engine/Nested/Nested.dproject", "overlapping"),
    ("Other/engine.dproject", "Duplicate"),
    ("Missing/Missing.dproject", "CMakeLists.txt"),
])
def test_invalid_member_project(workspace, relative, error):
    path = workspace / relative
    write_json(path, {"ProjectName": path.stem})
    if path.stem != "Missing":
        (path.parent / "CMakeLists.txt").touch()
    write_json(workspace / "Durin.dworkspace", {"Projects": ["Engine/Engine.dproject", relative]})
    with pytest.raises(DevToolError, match=error):
        load_workspace_manifest(workspace)


def test_project_creation_updates_manifest_and_preserves_root_cmake(workspace):
    original = (workspace / "CMakeLists.txt").read_bytes()
    transaction.execute_plan(plan_project(workspace))
    assert (workspace / "CMakeLists.txt").read_bytes() == original
    entries = load_workspace_manifest(workspace)
    assert entries[-1].name == "MyGame"
    assert entries[-1].native_test_root == workspace / "MyGame/Tests/Native"


@pytest.fixture
def descriptor_reads(monkeypatch):
    reads = {".dproject": Counter(), ".dmodule": Counter()}
    original_open = Path.open

    def track_open(path, mode="r", *args, **kwargs):
        if path.suffix in reads and "r" in mode:
            reads[path.suffix][path.resolve()] += 1
        return original_open(path, mode, *args, **kwargs)

    monkeypatch.setattr(Path, "open", track_open)
    return reads


@pytest.mark.parametrize("with_manifest", [True, False])
@pytest.mark.parametrize("kind", ["module", "project"])
def test_each_project_is_read_once_per_phase(tmp_path, descriptor_reads, with_manifest, kind):
    create_workspace(tmp_path, with_manifest=with_manifest)
    sandbox = tmp_path / SANDBOX
    text = json.dumps(json.loads(sandbox.read_bytes()), indent=2)
    sandbox.write_bytes(text.replace("\n", "\r\n").encode())
    expected = Counter([tmp_path / "Engine/Engine.dproject", sandbox])
    reads = descriptor_reads[".dproject"]
    reads.clear()
    plan = plan_module(tmp_path) if kind == "module" else plan_project(tmp_path)
    assert reads == expected

    reads.clear()
    if kind == "project":
        expected[tmp_path / "MyGame/MyGame.dproject"] += 1
    transaction.execute_plan(plan)
    assert reads == expected
    if kind == "module":
        updated = sandbox.read_bytes()
        assert b'\r\n  "ModuleDirs"' in updated
        assert "Gameplay" in json.loads(updated)["ModuleDirs"]


def test_final_validation_reads_current_descriptors_and_rolls_back(workspace):
    plan = plan_module(workspace)
    sandbox = workspace / SANDBOX
    original = sandbox.read_bytes()
    (workspace / "Engine/Engine.dproject").write_text("{}")
    with pytest.raises(DevToolError, match="ProjectName"):
        transaction.execute_plan(plan)
    assert sandbox.read_bytes() == original
    assert not (workspace / "Sandbox/Source/Runtime/Gameplay").exists()


@pytest.mark.parametrize("fields, error", [
    ({"PrivateDependencies": ["core"]}, "Sandbox.*core.*Core"),
    ({"OptionalPublicDependencies": ["core"]}, "Sandbox.*core.*Core"),
    ({"DynamicDependencies": {"MacOS": ["core"]}}, "Sandbox.*core.*Core"),
    ({"DynamicDependencies": {"Win64": ["Core"], "MacOS": ["Missing"]}}, 'missing module "Missing"'),
])
def test_existing_dependencies_require_declared_modules_on_all_platforms(workspace, fields, error):
    write_json(workspace / MODULE, {"ModuleName": "Sandbox", **fields})
    with pytest.raises(DevToolError, match=error):
        load_workspace_descriptors(workspace)


def test_index_uses_only_project_registrations(workspace, descriptor_reads):
    index = read_workspace_index(workspace, DescriptorContext())
    assert index.find_project("ENGINE").name == "Engine"
    assert index.find_module_owner("core").name == "Engine"
    assert index.find_module_owner("core", exact=True) is None
    assert index.module_path("cOrE") == workspace / "Engine/Source/Runtime/Core/Core.dmodule"
    assert descriptor_reads[".dproject"] == Counter([workspace / "Engine/Engine.dproject", workspace / SANDBOX])
    assert not descriptor_reads[".dmodule"]
    with pytest.raises(ValueError, match="Unknown"):
        index.module_path("Unknown")


@pytest.mark.parametrize("fields, error", [
    ({"BaseModules": ["sandbox"]}, "sandbox.*BaseModules"),
    ({"ExtraModules": {"DurinGame": {"Modules": ["Core"]}}}, "Core.*DurinGame"),
])
def test_root_must_match_a_local_registration(workspace, fields, error):
    update_sandbox(workspace, **fields)
    with pytest.raises(DevToolError, match=f"Sandbox.*root module.*{error}"):
        load_workspace_descriptors(workspace)


def test_invalid_plugin_dependency_reaches_devtool(tmp_path):
    project = tmp_path / "Engine.dproject"
    project.write_text('{"ProjectName":"Engine","PluginDependencies":["9Water"]}')
    with pytest.raises(DevToolError, match="Engine.dproject.*PluginDependencies"):
        resolve_plugins(tmp_path, project)


@pytest.fixture
def plugin_workspace(workspace):
    update_sandbox(workspace, PluginDependencies=["water"])
    write_json(workspace / "Engine/BuiltinPlugins.json", {"Descriptors": ["Foundation/Foundation.dplugin"]})
    write_json(workspace / "Engine/Plugins/Foundation/Foundation.dplugin", {
        "SchemaVersion": 1, "Id": "Foundation",
        "Modules": [{"Name": "FoundationRuntime", "Path": "Source"}],
    })
    write_json(workspace / "Sandbox/Plugins/Water/Water.dplugin", {
        "SchemaVersion": 1, "Id": "Water", "Dependencies": ["Foundation"],
        "Modules": [{"Name": "WaterRuntime", "Path": "Source"},
                    {"Name": "WaterTools", "Path": "Editor", "Platforms": ["MacOS"], "Host": "Editor"}],
    })
    return workspace


def test_declared_plugin_references_survive_scaffolding_without_startup_selection(plugin_workspace):
    root = plugin_workspace
    startup = root / "Sandbox/Configs/Plugins.json"
    startup.parent.mkdir(exist_ok=True)
    startup.write_text("invalid JSON")
    write_json(root / MODULE, {
        "ModuleName": "Sandbox", "PublicDependencies": ["WaterRuntime"],
        "DynamicDependencies": {"MacOS": ["WaterTools"]},
    })
    transaction.execute_plan(plan_module(root, dependencies=("WaterRuntime",)))
    result = load_workspace_descriptors(root)
    assert result.find_module("Gameplay").private_dependencies == ("WaterRuntime",)
    assert result.index.find_module_owner("WaterRuntime") is None
    assert result.find_module("WaterTools") is None


def test_builtin_plugin_must_be_declared_directly(plugin_workspace):
    root = plugin_workspace
    write_json(root / MODULE, {"ModuleName": "Sandbox", "PrivateDependencies": ["FoundationRuntime"]})
    with pytest.raises(DevToolError, match="missing module.*FoundationRuntime"):
        load_workspace_descriptors(root)
    update_sandbox(root, PluginDependencies=["Water", "Foundation"])
    load_workspace_descriptors(root)


@pytest.mark.parametrize(("project", "dependency", "error"), [
    ("Sandbox", "core", "Gameplay.*core.*Core"),
    ("Sandbox", "waterruntime", "registered spelling.*WaterRuntime"),
    ("Engine", "WaterRuntime", "missing module.*WaterRuntime"),
])
def test_new_module_dependencies_are_project_scoped(plugin_workspace, project, dependency, error):
    with pytest.raises(DevToolError, match=error):
        plan_module(plugin_workspace, project=Path(f"{project}/{project}.dproject"), dependencies=(dependency,))


def test_plugin_names_cannot_shadow_ordinary_modules(plugin_workspace):
    root = plugin_workspace
    for name in ("core", "waterruntime"):
        with pytest.raises(DevToolError, match="already exists"):
            plan_module(root, name=name, project=Path("Engine/Engine.dproject"))
    path = root / "Sandbox/Plugins/Water/Water.dplugin"
    data = json.loads(path.read_bytes())
    data["Modules"][0]["Name"] = "core"
    write_json(path, data)
    with pytest.raises(DevToolError, match="core.*conflicts"):
        load_workspace_descriptors(root)


def test_plugin_discovery_is_separate_from_workspace_membership(plugin_workspace):
    descriptor = plugin_workspace / "Sandbox/Plugins/Water/Water.dplugin"
    descriptor.write_text('{"SchemaVersion":99}')
    assert len(load_workspace_manifest(plugin_workspace)) == 2
    with pytest.raises(DevToolError, match="Water.dplugin.*unknown schema"):
        load_workspace_descriptors(plugin_workspace)


@pytest.mark.parametrize("with_manifest", [True, False])
def test_module_conflict_precedes_module_loading(tmp_path, with_manifest):
    create_workspace(tmp_path, with_manifest=with_manifest)
    sandbox = tmp_path / SANDBOX
    update_sandbox(tmp_path, ModuleDirs={"core": "Missing"})
    with pytest.raises(DevToolError, match="Duplicate module name") as error:
        plan_module(tmp_path)
    assert str(tmp_path / "Engine/Source/Runtime/Core/Core.dmodule") in str(error.value)
    assert str(sandbox.parent / "Missing/core.dmodule") in str(error.value)
