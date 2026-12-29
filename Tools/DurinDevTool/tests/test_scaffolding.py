import io
import json
import os
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool.context import CommandIO, RepositoryContext
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.registry import CommandRegistry
from durin_dev_tool.scaffolding import handler, planning, templates, transaction, workspace
from durin_dev_tool.scaffolding.models import LinkType, ModuleCreationRequest, ModuleKind, ProjectCreationRequest
from durin_dev_tool.shell import run_shell, split_shell_command
from durin_dev_tool.workspace.descriptors import load_workspace_descriptors

from .scaffolding_fixtures import SANDBOX, create_workspace


@pytest.fixture
def root(tmp_path):
    create_workspace(tmp_path, with_manifest=False)
    return tmp_path


def snapshot(root):
    return {p.relative_to(root): p.read_bytes() if p.is_file() else None for p in root.rglob("*")}


@pytest.mark.parametrize("command", [
    "create module Sample --project Sandbox/Sandbox.dproject --kind developer --link static --enable base --dry-run",
    "create project Sample --path Examples/Sample --dry-run",
])
def test_direct_and_shell_create_dispatch(command):
    repo_root = Path(__file__).resolve().parents[3]
    registry = CommandRegistry()
    spec, namespace = registry.parse(split_shell_command(command))
    lines = iter((command, "exit"))
    stdout, stderr = io.StringIO(), io.StringIO()
    with mock.patch.object(handler, "execute_create_request") as execute:
        assert registry.execute(spec, namespace, repository_root=repo_root, stdout=stdout, stderr=stderr) == 0
        assert run_shell(
            registry=registry, repository_root=repo_root, stdout=stdout, stderr=stderr,
            input_func=lambda _prompt: next(lines),
        ) == 0
    direct, shell = (call.args[0] for call in execute.call_args_list)
    assert direct == shell
    assert direct.dry_run
    if namespace.create_command == "module":
        assert isinstance(direct, ModuleCreationRequest)
        assert direct.module_kind is ModuleKind.DEVELOPER
        assert direct.link_type is LinkType.STATIC
        assert direct.enablements == ("base",)
    else:
        assert isinstance(direct, ProjectCreationRequest)


def test_missing_project_registration(root):
    (root / "CMakeLists.txt").write_text("add_subdirectory(Engine)\n")
    with pytest.raises(DevToolError, match="Sandbox.*exactly one"):
        workspace.discover_workspace_projects(root)


def test_target_check_prunes_outputs_before_descent_and_keeps_custom_sources(root):
    engine = root / "Engine"
    skipped = [
        engine / name for name in (
            "Binaries", "DerivedDataCache", "Saved", "Build", "External",
            "Source/Feature/iNTERMEDIATE", "Source/.git",
        )
    ]
    for directory in skipped:
        directory.mkdir(parents=True)
        (directory / "CMakeLists.txt").write_text("add_library(Generated STATIC)\n")
    source = engine / "Source/Binaries"
    source.mkdir()
    (source / "CMakeLists.txt").write_text("add_executable(CustomTool tool.cpp)\n")

    discovery = workspace.discover_workspace_projects(root)
    with mock.patch.object(os, "scandir", wraps=os.scandir) as scan:
        workspace.require_available_cmake_target("Generated", discovery)
    visited = {Path(call.args[0]) for call in scan.call_args_list}
    assert source in visited
    assert visited.isdisjoint(skipped)
    with pytest.raises(DevToolError, match="CustomTool"):
        workspace.require_available_cmake_target("customtool", discovery)


def test_root_target_collision_needs_no_project_scan(root):
    root_cmake = root / "CMakeLists.txt"
    with root_cmake.open("a") as stream:
        stream.write("add_library(RootTarget STATIC)\n")
    with mock.patch.object(os, "walk", side_effect=AssertionError("unexpected project scan")):
        discovery = workspace.discover_workspace_projects(root)
        with pytest.raises(DevToolError, match="RootTarget"):
            workspace.require_available_cmake_target("roottarget", discovery)


def test_template_roots_and_variable_validation(tmp_path):
    for name in ("first", "second"):
        folder = tmp_path / name
        folder.mkdir()
        (folder / "value.template").write_text(name + " {{VALUE}}")
    first = templates.TemplateRenderer(tmp_path / "first")
    second = templates.TemplateRenderer(tmp_path / "second")
    assert first.render("value.template", {"VALUE": "root"}) == b"first root"
    assert second.render("value.template", {"VALUE": "root"}) == b"second root"
    with pytest.raises(DevToolError, match="missing VALUE"):
        first.render("value.template", {})
    with pytest.raises(DevToolError, match="unknown EXTRA"):
        first.render("value.template", {"VALUE": "root", "EXTRA": "value"})


def test_invalid_plan_and_failed_validation_leave_workspace_unchanged(tmp_path):
    root = tmp_path
    (root / "CMakeLists.txt").write_bytes(b"add_subdirectory(Engine)\n")
    before = snapshot(root)
    with pytest.raises(DevToolError, match='unbalanced'):
        transaction.ordered_plan(root, (root,), replacements=((root / 'CMakeLists.txt', b'add_subdirectory(Engine\n'),))
    assert snapshot(root) == before

    validation_plan = transaction.ordered_plan(
        root, (root,), directories=(root / 'Generated',),
        files=((root / 'Generated' / 'Gameplay.dmodule', b'{}'),),
        replacements=((root / 'CMakeLists.txt', b'add_subdirectory(Generated)'),),
    )
    with pytest.raises(DevToolError, match='ModuleName'):
        transaction.execute_plan(validation_plan)
    assert snapshot(root) == before
    with pytest.raises(DevToolError, match='outside'):
        transaction.ordered_plan(root, (root,), files=((root.parent / 'outside.txt', b'no'),))


@pytest.mark.parametrize("creation_request, output", [
    (ModuleCreationRequest("Utility", SANDBOX, dry_run=True), "Source/Runtime/Utility/Utility.dmodule"),
    (ProjectCreationRequest("MyGame", Path("MyGame"), dry_run=True), "MyGame/MyGame.dproject"),
])
def test_dry_run_reports_changes_without_writing(root, creation_request, output):
    before = snapshot(root)
    stdout = io.StringIO()
    handler.execute_create_request(
        creation_request, CommandIO(color="never", stdout=stdout, stderr=io.StringIO()),
        repository=RepositoryContext.load(), root=root,
    )
    assert snapshot(root) == before
    assert output in stdout.getvalue()
    assert "replace file:" in stdout.getvalue()


def test_runtime_defaults_and_base_registration(root):
    request = ModuleCreationRequest("Gameplay", SANDBOX, private_dependencies=("Core",))
    transaction.execute_plan(planning.plan_module_creation(request, root))
    folder = root / "Sandbox/Source/Runtime/Gameplay"
    descriptor = json.loads((folder / "Gameplay.dmodule").read_bytes())
    project = json.loads((root / SANDBOX).read_bytes())
    assert descriptor["LinkType"] == "Shared"
    assert descriptor["PCH"] == "Self"
    assert descriptor["PrivateDependencies"] == ["Core"]
    assert project["ModuleDirs"]["Gameplay"] == "Source/Runtime/Gameplay"
    assert project["BaseModules"] == ["Sandbox", "Gameplay"]
    assert (folder / "Private/GameplayModule.cpp").is_file()
    assert (folder / "Private/PCH.Gameplay.h").is_file()
    assert (folder / "Public/GameplayAPI.h").is_file()
    assert "add_durin_module(Gameplay)" in (folder / "CMakeLists.txt").read_text()


def test_editor_overrides_preserve_dependency_categories_and_profiles(root):
    args = [
        "create", "module", "SceneEditor", "--project", SANDBOX.as_posix(), "--kind", "editor",
        "--link", "static", "--pch", "SharedPCH_Core", "--deps", "Core", "--public-deps", "Sandbox",
        "--optional-deps", "DurinEd", "--optional-public-deps", "AssetCore",
        "--enable", "DurinEditor", "--enable", "DurinGame",
    ]
    request = handler.request_from_namespace(CommandRegistry().parse(args)[1])
    transaction.execute_plan(planning.plan_module_creation(request, root))
    folder = root / "Sandbox/Source/Editor/SceneEditor"
    descriptor = json.loads((folder / "SceneEditor.dmodule").read_bytes())
    project = json.loads((root / SANDBOX).read_bytes())
    assert descriptor["LinkType"] == "Static"
    assert descriptor["PCH"] == "SharedPCH_Core"
    assert not (folder / "Private/PCH.SceneEditor.h").exists()
    assert descriptor["PrivateDependencies"] == ["Core"]
    assert descriptor["PublicDependencies"] == ["Sandbox"]
    assert descriptor["OptionalPrivateDependencies"] == ["DurinEd"]
    assert descriptor["OptionalPublicDependencies"] == ["AssetCore"]
    assert project["ExtraModules"]["DurinEditor"]["Modules"] == ["SceneEditor"]
    assert project["ExtraModules"]["DurinGame"]["Modules"] == ["SceneEditor"]
    assert "SceneEditor" not in project["BaseModules"]


@pytest.mark.parametrize("kind, destination, expected_path", [
    (ModuleKind.DEVELOPER, None, "Source/Developer/Tools"),
    (ModuleKind.EDITOR, Path("Source/World Tools"), "Source/World Tools"),
])
def test_editor_only_modules_default_to_editor_profile(root, kind, destination, expected_path):
    request = ModuleCreationRequest("Tools", SANDBOX, destination, module_kind=kind)
    transaction.execute_plan(planning.plan_module_creation(request, root))
    project = json.loads((root / SANDBOX).read_bytes())
    assert project["ModuleDirs"]["Tools"] == expected_path
    assert "Tools" not in project["BaseModules"]
    assert project["ExtraModules"]["DurinEditor"]["Modules"] == ["Tools"]
    assert project["ExtraModules"]["DurinGame"]["Modules"] == []


def test_absolute_module_path_and_disabled_registration(root):
    folder = root / "Sandbox/Code/Tools"
    request = ModuleCreationRequest("Tools", SANDBOX, folder, module_kind=ModuleKind.DEVELOPER, enablements=("none",))
    transaction.execute_plan(planning.plan_module_creation(request, root))
    project = json.loads((root / SANDBOX).read_bytes())
    assert project["ModuleDirs"]["Tools"] == "Code/Tools"
    assert (folder / "Tools.dmodule").is_file()
    assert "Tools" not in project["BaseModules"]
    assert all("Tools" not in profile["Modules"] for profile in project["ExtraModules"].values())


def test_invalid_module_destinations(root):
    (root / "Sandbox/Existing").mkdir()
    for path, error in [
        (root.parent / "Outside", "inside"),
        (Path("Source/Runtime/Sandbox/Nested"), "overlaps module"),
        (Path("Existing"), "already exists"),
    ]:
        with pytest.raises(DevToolError, match=error):
            planning.plan_module_creation(ModuleCreationRequest("Tools", SANDBOX, path), root)


def test_project_creation_registers_project_and_initial_module(root):
    cmake = root / "CMakeLists.txt"
    cmake.write_bytes(b"add_subdirectory(Engine)\r\nadd_subdirectory(Sandbox)")
    stdout = io.StringIO()
    handler.execute_create_request(
        ProjectCreationRequest("MyGame", Path("Games With Spaces")),
        CommandIO(color="never", stdout=stdout, stderr=io.StringIO()),
        repository=RepositoryContext.load(), root=root,
    )
    assert 'Created project "MyGame"' in stdout.getvalue()
    folder = root / "Games With Spaces"
    project = json.loads((folder / "MyGame.dproject").read_bytes())
    assert project["BaseModules"] == ["MyGame"]
    module = load_workspace_descriptors(root).find_module("MyGame")
    assert module.owning_project == "MyGame"
    assert module.private_dependencies == ("Core",)
    assert (folder / "Configs").is_dir()
    assert (folder / "Content").is_dir()
    assert (folder / "CMake/MyGameSetup.cmake").is_file()
    assert cmake.read_text().splitlines() == [
        "add_subdirectory(Engine)", "add_subdirectory(Sandbox)", 'add_subdirectory("Games With Spaces")',
    ]


def test_invalid_project_names_and_destinations(root):
    (root / "Existing").mkdir()
    with (root / "CMakeLists.txt").open("a") as stream:
        stream.write("add_subdirectory(Stale)\n")
    before = snapshot(root)
    for name, path, error in [
        ("Sandbox", "Another", "already exists"),
        ("Core", "Another", "Initial module name"),
        ("NewGame", "Games/Nested", "direct child"),
        ("NewGame", "Engine/Nested", "overlaps project"),
        ("NewGame", "Unsafe$Path", "safely"),
        ("NewGame", root.parent / "Outside", "inside"),
        ("NewGame", "Existing", "already exists"),
        ("NewGame", "existing", "case-insensitive"),
        ("NewGame", "Stale", "already has"),
    ]:
        with pytest.raises(DevToolError, match=error):
            planning.plan_project_creation(ProjectCreationRequest(name, Path(path)), root)
    assert snapshot(root) == before
