import json
import re
import subprocess
import sys
from pathlib import Path

import pytest
from jsonschema import Draft202012Validator

ROOT = Path(__file__).resolve().parents[1]

from durin_header_tool.io.json_helper import load_json_descriptor
from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR
from durin_build.module_config import MODULE_SCHEMA
from durin_build.project_config import PROJECT_SCHEMA

WORKSPACE_ROOT = ROOT.parents[3]
DEV_TOOL_ROOT = WORKSPACE_ROOT / "Tools" / "DurinDevTool"
if str(DEV_TOOL_ROOT) not in sys.path:
    sys.path.insert(0, str(DEV_TOOL_ROOT))

from durin_dev_tool.errors import DevToolError
from durin_dev_tool.workspace.manifest import load_workspace_manifest
from durin_dev_tool.workspace.descriptors import load_module_descriptor, load_project_descriptor


def _write_json(path: Path, value: object) -> Path:
    path.write_text(json.dumps(value, ensure_ascii=False), encoding="utf-8")
    return path


@pytest.mark.parametrize("schema_path", sorted(SCHEMA_DIR.glob("*.schema.json")), ids=lambda path: path.name)
def test_descriptor_schema_is_valid_draft_2020_12(schema_path):
    schema = json.loads(schema_path.read_text(encoding="utf-8"))
    Draft202012Validator.check_schema(schema)


def test_all_tracked_descriptors_match_their_schema():
    projects = load_workspace_manifest(WORKSPACE_ROOT)
    patterns = [f"{project.path.parent.relative_to(WORKSPACE_ROOT).as_posix()}/**/*.dmodule" for project in projects]
    tracked = subprocess.run(
        ["git", "-c", f"safe.directory={WORKSPACE_ROOT.as_posix()}", "-C", str(WORKSPACE_ROOT),
         "ls-files", "--", *patterns],
        check=True, capture_output=True, text=True,
    )
    module_paths = sorted(WORKSPACE_ROOT / path for path in tracked.stdout.splitlines())

    assert module_paths
    for path in module_paths:
        load_json_descriptor(path, MODULE_SCHEMA)


@pytest.mark.parametrize("fields, diagnostic", [
    ({"ConfigFilePath": "injected"}, "ConfigFilePath"),
    ({"PrivateDependencies": "Core"}, "$.PrivateDependencies"),
    ({"PrivateDependencies": ["Core", 7]}, "$.PrivateDependencies[1]"),
    ({"PCH": None}, "$.PCH"),
    ({"PrivateDependencies": ["Core", "Core"]}, "$.PrivateDependencies"),
    ({"OptionalPublicDependencies": ["Core", "core"]}, "duplicate"),
])
def test_invalid_module_descriptor_reports_field(tmp_path, fields, diagnostic):
    path = _write_json(tmp_path / "Invalid.dmodule", {"ModuleName": "Invalid", **fields})
    with pytest.raises(ValueError, match=re.escape(diagnostic)):
        DescriptorContext().load_module(path, "Game")


def test_module_dependencies_by_platform(tmp_path):
    runtime_file = {"Source": "Data/a", "Destination": "a", "Kind": "RuntimeData"}
    path = _write_json(tmp_path / "Fixture.dmodule", {
        "ModuleName": "Fixture", "LinkType": "Static", "PCH": "SharedPCH_Core",
        "PrivateDependencies": ["A"], "PublicDependencies": ["B"],
        "OptionalPrivateDependencies": ["C"], "OptionalPublicDependencies": ["D"],
        "DynamicDependencies": {"All": ["E"], "Win64": ["F"], "MacOS": ["G"]},
        "RuntimeFiles": [runtime_file],
    })
    module = DescriptorContext().load_module(path, "Game")
    assert module.link_type == "Static" and module.pch == "SharedPCH_Core"
    assert set(module.dependencies) == {"A", "B", "C", "D", "E", "F", "G"}
    win = module.dependencies_for("Win64")
    assert set(win.required) == {"A", "B"}
    assert set(win.optional) == {"C", "D"}
    assert set(win.dynamic) == {"E", "F"}
    assert set(module.dependencies_for("MacOS").dynamic) == {"E", "G"}
    assert set(module.dependencies_for("Other").dynamic) == {"E"}
    assert module.runtime_files == (runtime_file,)


@pytest.mark.parametrize("fields", [
    {"ModuleDirs": {"Game": "Source/Game", "game": "Source/Other"}},
    {"BaseModules": ["Game", "game"]},
    {"ExtraModules": {"Editor": {"Modules": []}, "editor": {"Modules": []}}},
    {"ExtraModules": {"Editor": {"Modules": ["Game", "game"]}}},
])
def test_project_rejects_case_collisions(tmp_path, fields):
    path = _write_json(tmp_path / "Fixture.dproject", {"ProjectName": "Fixture", **fields})
    with pytest.raises(ValueError, match="duplicate"):
        DescriptorContext().load_project(path)


@pytest.mark.parametrize("content, diagnostic", [
    (b'{"ModuleName":"First","ModuleName":"Second"}', 'duplicate field "ModuleName"'),
    (b'{\n  "ModuleName":\n}', "line 3, column 1"),
    (b'{"ModuleName":"\xff"}', "not valid UTF-8"),
])
def test_invalid_json_reports_cause(tmp_path, content, diagnostic):
    path = tmp_path / "Invalid.dmodule"
    path.write_bytes(content)
    with pytest.raises(DevToolError, match=diagnostic):
        load_module_descriptor(path, "Game")


def test_descriptor_models_are_scoped_to_context_path_and_owner(tmp_path):
    project = tmp_path / "Game.dproject"
    original = '{\r\n  "ProjectName": "Game"\r\n}\r\n'
    project.write_bytes(original.encode())
    module = _write_json(tmp_path / "Core.dmodule", {"ModuleName": "Core"})
    context = DescriptorContext()
    assert context.load_project(project).source_text == original
    assert context.load_module(module, "Game").owning_project == "Game"

    _write_json(project, {"ProjectName": "Updated"})
    _write_json(module, {"ModuleName": "Core", "LinkType": "Static"})
    assert context.load_project(tmp_path / "alias/../Game.dproject").source_text == original
    other = context.load_module(module, "Engine")
    assert other.owning_project == "Engine" and other.link_type == "Shared"
    assert context.load_module(module, "Game").owning_project == "Game"
    fresh = DescriptorContext()
    assert fresh.load_project(project).name == "Updated"
    assert fresh.load_module(module, "Game").link_type == "Static"


def test_raw_snapshot_cannot_bypass_project_schema(tmp_path):
    path = _write_json(tmp_path / "Game.dproject", {
        "ProjectName": "Game", "ExtraModules": {"DurinEditor": None},
    })
    context = DescriptorContext()
    context.read(path)
    with pytest.raises(ValueError, match=r"\$\.ExtraModules\.DurinEditor"):
        context.load_project(path)


@pytest.mark.parametrize("schema, filename, fields, load, args", [
    (PROJECT_SCHEMA, "Game.dproject", {"ProjectName": "Game"}, load_project_descriptor, ()),
    (MODULE_SCHEMA, "Game.dmodule", {"ModuleName": "Game"}, load_module_descriptor, ("Game",)),
])
def test_schema_override_is_local_to_reader(tmp_path, schema, filename, fields, load, args):
    path = _write_json(tmp_path / filename, fields)
    _write_json(tmp_path / schema, {"required": ["Other"]})
    with pytest.raises(DevToolError, match="Other"):
        load(path, *args, schema_directory=tmp_path)
    assert load(path, *args).name == "Game"


def test_missing_descriptor_preserves_tool_errors(tmp_path):
    path = tmp_path / "Absent.dmodule"
    with pytest.raises(FileNotFoundError, match="Absent.dmodule"):
        load_json_descriptor(path, MODULE_SCHEMA)
    with pytest.raises(DevToolError, match="Absent.dmodule"):
        load_module_descriptor(path, "Game")


def test_vscode_template_associates_shared_descriptor_schemas():
    settings = json.loads(
        (WORKSPACE_ROOT / "Templates" / "VSCode" / "settings.json").read_text(
            encoding="utf-8"
        )
    )
    associations = {
        tuple(entry["fileMatch"]): entry["url"] for entry in settings["json.schemas"]
    }
    for kind in ("workspace", "project", "module", "plugin"):
        url = associations[(f"*.d{kind}",)]
        assert (WORKSPACE_ROOT / url).resolve() == SCHEMA_DIR / f"durin-{kind}.schema.json"
        assert (WORKSPACE_ROOT / url).is_file()


def prepare_project(project):
    return subprocess.run(
        [sys.executable, ROOT / "durin_header_tool/__main__.py", "prepare_project_build",
         "--project", project, "--runtime-variant", "DurinEditor"],
        cwd=WORKSPACE_ROOT, capture_output=True, text=True, timeout=60,
    )


@pytest.mark.parametrize("invalid_project, diagnostic", [
    (True, "Moduels"),
    (False, "PrivateDependencies[0]"),
])
def test_invalid_descriptor_prevents_metadata_publication(tmp_path, invalid_project, diagnostic):
    project = {"ProjectName": "Game", "ModuleDirs": {"Broken": "Broken"}, "BaseModules": ["Broken"]}
    if invalid_project:
        project["ExtraModules"] = {"DurinEditor": {"Moduels": []}}
    else:
        (tmp_path / "Broken").mkdir()
        _write_json(tmp_path / "Broken/Broken.dmodule", {"ModuleName": "Broken", "PrivateDependencies": [7]})
    result = prepare_project(_write_json(tmp_path / "Game.dproject", project))
    assert result.returncode != 0
    assert diagnostic in result.stderr
    assert not list(tmp_path.rglob("*.cmake"))
    assert not list(tmp_path.rglob("*.stamp"))


def test_prepare_project_build_accepts_valid_mounts(tmp_path: Path):
    project_root = tmp_path / "Mounted"
    module_root = project_root / "Source" / "Mounted"
    module_root.mkdir(parents=True)
    project_path = _write_json(
        project_root / "Mounted.dproject",
        {
            "ProjectName": "Mounted",
            "ModuleDirs": {"Mounted": "Source/Mounted"},
            "BaseModules": ["Mounted"],
            "Mounts": [
                {
                    "VirtualRoot": "/Plugins/Mounted/",
                    "Owner": "Extension",
                    "Root": "Plugins/Mounted",
                    "ContentPath": "Content",
                    "AutoScan": True,
                    "ContentWritable": False,
                    "Dependencies": ["/Engine/"],
                }
            ],
        },
    )
    _write_json(module_root / "Mounted.dmodule", {"ModuleName": "Mounted"})

    result = prepare_project(project_path)
    assert result.returncode == 0, result.stderr
    assert any(project_root.rglob("Mounted.project.cmake"))
