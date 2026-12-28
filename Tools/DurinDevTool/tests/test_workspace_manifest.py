import json
from collections import Counter
from pathlib import Path

import pytest

from durin_dev_tool.scaffolding import planning, transaction
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.workspace.manifest import load_workspace_manifest
from durin_build import workspace as shared_workspace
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
