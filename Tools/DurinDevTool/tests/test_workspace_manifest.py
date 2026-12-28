import json
from collections import Counter
from pathlib import Path

import pytest

from durin_dev_tool.scaffolding import planning, transaction
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.workspace.descriptors import load_workspace_descriptors
from durin_dev_tool.workspace.manifest import load_workspace_manifest
from durin_build import workspace as shared_workspace
from durin_build.descriptor_context import DescriptorContext
from .test_scaffolding import TestModuleScaffolding as _ModuleScaffolding, parse_create_request


def workspace(root):
    _ModuleScaffolding.create_workspace(root)
    for name in ("Engine", "Sandbox"):
        (root / name / "CMakeLists.txt").write_text(f"add_durin_project({name})\n")
        path = root / name / f"{name}.dproject"
        data = json.loads(path.read_text())
        data["Tests"] = {"Native": {"Root": "Tests/Native"}}
        path.write_text(json.dumps(data))
    (root / "Durin.dworkspace").write_text(json.dumps({"Projects": ["Engine/Engine.dproject", "Sandbox/Sandbox.dproject"]}))
    (root / "CMakeLists.txt").write_text("add_durin_workspace()\n")
    return load_workspace_manifest(root)


def test_manifest_is_authoritative_and_preserves_empty_test_project(tmp_path):
    entries = workspace(tmp_path)
    ignored = tmp_path / "Unregistered"
    ignored.mkdir()
    (ignored / "Bad.dproject").write_text("invalid")
    assert [p.name for p in load_workspace_manifest(tmp_path)] == ["Engine", "Sandbox"]
    assert shared_workspace.load_workspace_manifest(tmp_path) == entries
    assert entries[1].native_test_root == tmp_path / "Sandbox/Tests/Native"


@pytest.mark.parametrize("value", ["../outside", ".", "/absolute", "Tests;Other"])
def test_test_root_rejects_unbounded_paths(tmp_path, value):
    workspace(tmp_path)
    path = tmp_path / "Sandbox/Sandbox.dproject"
    data = json.loads(path.read_text())
    data["Tests"]["Native"]["Root"] = value
    path.write_text(json.dumps(data))
    with pytest.raises(DevToolError, match="Tests.Native.Root"):
        load_workspace_manifest(tmp_path)


@pytest.mark.parametrize("projects", [
    ["Engine/Engine.dproject", "Engine/Engine.dproject"],
    ["Sandbox/Sandbox.dproject", "Engine/Engine.dproject"],
    ["Engine/Engine.dproject", "../Elsewhere/Other.dproject"],
])
def test_manifest_rejects_invalid_membership(tmp_path, projects):
    workspace(tmp_path)
    (tmp_path / "Durin.dworkspace").write_text(json.dumps({"Projects": projects}))
    with pytest.raises(DevToolError):
        load_workspace_manifest(tmp_path)


@pytest.mark.parametrize(("relative", "error"), [
    ("Engine/Nested/Nested.dproject", "overlapping"),
    ("Other/engine.dproject", "Duplicate"),
    ("Missing/Missing.dproject", "CMakeLists.txt"),
    ("Bad[Path/Game.dproject", "Unsupported CMake"),
])
def test_shared_membership_errors_reach_devtool(tmp_path, relative, error):
    workspace(tmp_path)
    path = tmp_path / relative
    path.parent.mkdir(parents=True)
    path.write_text(json.dumps({"ProjectName": path.stem}), encoding="utf-8")
    if path.stem != "Missing":
        (path.parent / "CMakeLists.txt").touch()
    (tmp_path / "Durin.dworkspace").write_text(
        json.dumps({"Projects": ["Engine/Engine.dproject", relative]}), encoding="utf-8",
    )
    with pytest.raises(ValueError, match=error) as shared:
        shared_workspace.load_workspace_manifest(tmp_path)
    with pytest.raises(DevToolError) as tool:
        load_workspace_manifest(tmp_path)
    assert str(tool.value) == str(shared.value)


def test_project_creation_updates_manifest_and_preserves_root_cmake(tmp_path):
    workspace(tmp_path)
    original = (tmp_path / "CMakeLists.txt").read_bytes()
    request = parse_create_request(["create", "project", "MyGame", "--path", "MyGame"])
    plan = planning.plan_project_creation(request, tmp_path)
    transaction.execute_plan(plan)
    assert (tmp_path / "CMakeLists.txt").read_bytes() == original
    entries = load_workspace_manifest(tmp_path)
    assert entries[-1].name == "MyGame"
    assert entries[-1].native_test_root == tmp_path / "MyGame/Tests/Native"



@pytest.mark.parametrize("with_manifest", [True, False])
@pytest.mark.parametrize("kind", ["module", "project"])
def test_each_project_is_read_once_per_phase(tmp_path, monkeypatch, with_manifest, kind):
    if with_manifest:
        workspace(tmp_path)
    else:
        _ModuleScaffolding.create_workspace(tmp_path)
    sandbox = tmp_path / "Sandbox/Sandbox.dproject"
    text = json.dumps(json.loads(sandbox.read_bytes()), indent=2)
    sandbox.write_bytes(text.replace("\n", "\r\n").encode())
    expected = Counter([tmp_path / "Engine/Engine.dproject", sandbox])
    reads = Counter()
    original_open = Path.open

    def track_open(path, mode="r", *args, **kwargs):
        if path.suffix == ".dproject" and "r" in mode:
            reads[path] += 1
        return original_open(path, mode, *args, **kwargs)

    monkeypatch.setattr(Path, "open", track_open)
    if kind == "module":
        request = parse_create_request(["create", "module", "Gameplay", "--project", "Sandbox/Sandbox.dproject"])
        plan = planning.plan_module_creation(request, tmp_path)
    else:
        request = parse_create_request(["create", "project", "MyGame", "--path", "MyGame"])
        plan = planning.plan_project_creation(request, tmp_path)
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


def test_final_validation_reads_current_descriptors_and_rolls_back(tmp_path):
    workspace(tmp_path)
    request = parse_create_request(["create", "module", "Gameplay", "--project", "Sandbox/Sandbox.dproject"])
    plan = planning.plan_module_creation(request, tmp_path)
    sandbox = tmp_path / "Sandbox/Sandbox.dproject"
    original = sandbox.read_bytes()
    (tmp_path / "Engine/Engine.dproject").write_text("{}")
    with pytest.raises(DevToolError, match="ProjectName"):
        transaction.execute_plan(plan)
    assert sandbox.read_bytes() == original
    assert not (tmp_path / "Sandbox/Source/Runtime/Gameplay").exists()


@pytest.mark.parametrize("platform", ["Win64", "MacOS"])
def test_workspace_checks_dynamic_references_on_every_platform(tmp_path, platform):
    workspace(tmp_path)
    path = tmp_path / "Sandbox/Source/Runtime/Sandbox/Sandbox.dmodule"
    path.write_text(json.dumps({
        "ModuleName": "Sandbox", "DynamicDependencies": {"All": ["Core"], platform: ["Missing"]},
    }))
    with pytest.raises(DevToolError, match='missing module "Missing"'):
        load_workspace_descriptors(tmp_path)


def test_index_uses_only_project_registrations(tmp_path, monkeypatch):
    workspace(tmp_path)
    original = Path.open

    def project_only(path, *args, **kwargs):
        assert path.suffix != ".dmodule"
        return original(path, *args, **kwargs)

    monkeypatch.setattr(Path, "open", project_only)
    index = shared_workspace.read_workspace_index(tmp_path, DescriptorContext())
    engine, sandbox = index.projects
    assert index.find_project("ENGINE") is engine
    assert index.find_module_owner("core") is engine
    assert index.find_module_owner("Core", exact=True) is engine
    assert index.find_module_owner("core", exact=True) is None
    assert index.find_module_owner("SANDBOX") is sandbox
    assert index.module_path("cOrE") == tmp_path / "Engine/Source/Runtime/Core/Core.dmodule"
    assert index.find_project("Unknown") is None
    assert index.find_module_owner("Unknown") is None
    with pytest.raises(ValueError, match="Unknown"):
        index.module_path("Unknown")


@pytest.mark.parametrize("variant", [None, "DurinGame"])
@pytest.mark.parametrize("root", ["sandbox", "Core"])
def test_root_must_match_a_local_registration(tmp_path, variant, root):
    workspace(tmp_path)
    path = tmp_path / "Sandbox/Sandbox.dproject"
    data = json.loads(path.read_text())
    if variant is None:
        data.pop("ExtraModules")
        data["BaseModules"] = [root]
    else:
        data["ExtraModules"][variant]["Modules"] = [root]
    path.write_text(json.dumps(data))
    with pytest.raises(DevToolError, match=rf"Sandbox.*root module.*{root}.*{variant or 'BaseModules'}"):
        load_workspace_descriptors(tmp_path)


@pytest.mark.parametrize("field", ["PrivateDependencies", "OptionalPublicDependencies", "DynamicDependencies"])
def test_existing_dependencies_require_declared_spelling(tmp_path, field):
    workspace(tmp_path)
    path = tmp_path / "Sandbox/Source/Runtime/Sandbox/Sandbox.dmodule"
    value = {"MacOS": ["core"]} if field == "DynamicDependencies" else ["core"]
    path.write_text(json.dumps({"ModuleName": "Sandbox", field: value}))
    with pytest.raises(DevToolError, match='Sandbox.*core.*Core'):
        load_workspace_descriptors(tmp_path)


def test_create_checks_dependency_spelling_but_detects_case_insensitive_conflicts(tmp_path):
    workspace(tmp_path)
    args = ["--project", "Sandbox/Sandbox.dproject"]
    request = parse_create_request(["create", "module", "Gameplay", *args, "--deps", "core"])
    with pytest.raises(DevToolError, match="Gameplay.*core.*Core"):
        planning.plan_module_creation(request, tmp_path)
    conflict = parse_create_request(["create", "module", "core", *args])
    with pytest.raises(DevToolError, match="already exists"):
        planning.plan_module_creation(conflict, tmp_path)


@pytest.fixture
def plugin_workspace(tmp_path):
    workspace(tmp_path)
    project = tmp_path / "Sandbox/Sandbox.dproject"
    data = json.loads(project.read_bytes())
    data["PluginDependencies"] = ["water"]
    project.write_text(json.dumps(data))
    write = _ModuleScaffolding.write_json
    write(tmp_path / "Engine/BuiltinPlugins.json", {"Descriptors": ["Foundation/Foundation.dplugin"]})
    write(tmp_path / "Engine/Plugins/Foundation/Foundation.dplugin", {
        "SchemaVersion": 1, "Id": "Foundation",
        "Modules": [{"Name": "FoundationRuntime", "Path": "Source"}],
    })
    write(tmp_path / "Sandbox/Plugins/Water/Water.dplugin", {
        "SchemaVersion": 1, "Id": "Water", "Dependencies": ["Foundation"],
        "Modules": [{"Name": "WaterRuntime", "Path": "Source"},
                    {"Name": "WaterTools", "Path": "Editor", "Platforms": ["MacOS"], "Host": "Editor"}],
    })
    write(tmp_path / "Sandbox/Configs/Plugins.json", {"Plugins": {"Foundation": True}})
    return tmp_path


def test_declared_plugin_references_survive_scaffolding_without_startup_selection(plugin_workspace):
    root = plugin_workspace
    (root / "Sandbox/Configs/Plugins.json").write_text("invalid JSON")
    path = root / "Sandbox/Source/Runtime/Sandbox/Sandbox.dmodule"
    path.write_text(json.dumps({
        "ModuleName": "Sandbox", "PublicDependencies": ["WaterRuntime"],
        "DynamicDependencies": {"MacOS": ["WaterTools"]},
    }))
    request = parse_create_request(["create", "module", "Gameplay", "--project", "Sandbox/Sandbox.dproject",
                                    "--deps", "WaterRuntime"])
    transaction.execute_plan(planning.plan_module_creation(request, root))
    result = load_workspace_descriptors(root)
    assert result.find_module("Gameplay").private_dependencies == ("WaterRuntime",)
    assert result.index.find_module_owner("WaterRuntime") is None
    assert result.find_module("WaterTools") is None


def test_builtin_plugin_must_be_declared_directly(plugin_workspace):
    root = plugin_workspace
    path = root / "Sandbox/Source/Runtime/Sandbox/Sandbox.dmodule"
    path.write_text('{"ModuleName":"Sandbox","PrivateDependencies":["FoundationRuntime"]}')
    with pytest.raises(DevToolError, match="missing module.*FoundationRuntime"):
        load_workspace_descriptors(root)
    project = root / "Sandbox/Sandbox.dproject"
    data = json.loads(project.read_bytes())
    data["PluginDependencies"].append("Foundation")
    project.write_text(json.dumps(data))
    load_workspace_descriptors(root)


@pytest.mark.parametrize(("project", "dependency", "error"), [
    ("Sandbox", "waterruntime", "registered spelling.*WaterRuntime"),
    ("Sandbox", "FoundationRuntime", "missing module.*FoundationRuntime"),
    ("Engine", "WaterRuntime", "missing module.*WaterRuntime"),
])
def test_new_module_dependencies_are_project_scoped(plugin_workspace, project, dependency, error):
    request = parse_create_request(["create", "module", "Gameplay", "--project", f"{project}/{project}.dproject",
                                    "--deps", dependency])
    with pytest.raises(DevToolError, match=error):
        planning.plan_module_creation(request, plugin_workspace)


def test_plugin_names_cannot_shadow_ordinary_modules(plugin_workspace):
    root = plugin_workspace
    request = parse_create_request(["create", "module", "waterruntime", "--project", "Engine/Engine.dproject"])
    with pytest.raises(DevToolError, match="already exists"):
        planning.plan_module_creation(request, root)
    path = root / "Sandbox/Plugins/Water/Water.dplugin"
    data = json.loads(path.read_bytes())
    data["Modules"][0]["Name"] = "core"
    path.write_text(json.dumps(data))
    with pytest.raises(DevToolError, match="core.*conflicts"):
        load_workspace_descriptors(root)


def test_plugin_discovery_is_separate_from_workspace_membership(plugin_workspace):
    descriptor = plugin_workspace / "Sandbox/Plugins/Water/Water.dplugin"
    descriptor.write_text('{"SchemaVersion":99}')
    assert len(load_workspace_manifest(plugin_workspace)) == 2
    with pytest.raises(DevToolError, match="Water.dplugin.*unknown schema"):
        load_workspace_descriptors(plugin_workspace)


@pytest.mark.parametrize("with_manifest", [True, False])
@pytest.mark.parametrize("name", ["Core", "core"])
def test_module_conflict_precedes_module_loading(tmp_path, with_manifest, name):
    if with_manifest:
        workspace(tmp_path)
    else:
        _ModuleScaffolding.create_workspace(tmp_path)
    sandbox = tmp_path / "Sandbox/Sandbox.dproject"
    sandbox.write_text(json.dumps({"ProjectName": "Sandbox", "ModuleDirs": {name: "Missing"}}))
    request = parse_create_request(["create", "module", "Gameplay", "--project", "Sandbox/Sandbox.dproject"])
    with pytest.raises(DevToolError, match="Duplicate module name") as error:
        planning.plan_module_creation(request, tmp_path)
    assert str(tmp_path / "Engine/Source/Runtime/Core/Core.dmodule") in str(error.value)
    assert str(sandbox.parent / "Missing" / f"{name}.dmodule") in str(error.value)
