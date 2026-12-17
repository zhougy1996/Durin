import json

import pytest

from durin_dev_tool.build import scaffolding
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.build.workspace_manifest import load_workspace_manifest, write_cmake
from durin_dev_tool.json_contract import JsonContractError
from .test_build_scaffolding import TestModuleScaffolding as _ModuleScaffolding
from .build_request_fixtures import parse_build_request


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
    assert entries[1].test_root == tmp_path / "Sandbox/Tests/Native"
    write_cmake(tmp_path, tmp_path / "generated.cmake")
    generated = (tmp_path / "generated.cmake").read_text()
    assert '"name": "Sandbox"' in generated
    assert "DURIN_WORKSPACE_PROJECT_FILES" in generated


@pytest.mark.parametrize("value", ["../outside", ".", "/absolute", "Tests;Other"])
def test_test_root_rejects_unbounded_paths(tmp_path, value):
    workspace(tmp_path)
    path = tmp_path / "Sandbox/Sandbox.dproject"
    data = json.loads(path.read_text())
    data["Tests"]["Native"]["Root"] = value
    path.write_text(json.dumps(data))
    with pytest.raises(BuildToolError, match="Tests.Native.Root"):
        load_workspace_manifest(tmp_path)


@pytest.mark.parametrize("projects", [
    ["Engine/Engine.dproject", "Engine/Engine.dproject"],
    ["Sandbox/Sandbox.dproject", "Engine/Engine.dproject"],
    ["Engine/Engine.dproject", "../Elsewhere/Other.dproject"],
])
def test_manifest_rejects_invalid_membership(tmp_path, projects):
    workspace(tmp_path)
    (tmp_path / "Durin.dworkspace").write_text(json.dumps({"Projects": projects}))
    with pytest.raises((BuildToolError, JsonContractError)):
        load_workspace_manifest(tmp_path)


def test_project_creation_updates_manifest_and_preserves_root_cmake(tmp_path):
    workspace(tmp_path)
    original = (tmp_path / "CMakeLists.txt").read_bytes()
    request = parse_build_request(["create", "project", "MyGame", "--path", "MyGame"])
    plan = scaffolding.plan_project_creation(request, tmp_path)
    scaffolding.execute_plan(plan)
    assert (tmp_path / "CMakeLists.txt").read_bytes() == original
    entries = load_workspace_manifest(tmp_path)
    assert entries[-1].name == "MyGame"
    assert entries[-1].test_root == tmp_path / "MyGame/Tests/Native"
