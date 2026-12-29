"""Exercise the same DBT entry point from Python, CMake and Ninja."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

from build_probe import PACKAGE, ROOT, TOOL, check_reconfigure, configure, copy_tool


def test_module_and_absolute_entry_use_the_same_package(tmp_path):
    module = subprocess.check_output([sys.executable, "-m", "durin_build_tool", "info"], cwd=TOOL)
    script = subprocess.check_output([sys.executable, PACKAGE / "__main__.py", "info"], cwd=tmp_path)
    for info in map(json.loads, (module, script)):
        assert info["tool"] == "DurinBuildTool"
        assert Path(info["packageDir"]) == PACKAGE
        assert Path(info["python"]) == Path(sys.executable)


def test_invalid_command_keeps_stdout_clean():
    result = subprocess.run([sys.executable, "-m", "durin_build_tool", "unknown"], cwd=TOOL, capture_output=True)
    assert result.returncode == 2
    assert not result.stdout
    assert b"DurinBuildTool" in result.stderr


def test_native_registry_reconfigures_for_tool_and_inventory_changes(ninja_workspace):
    source, build = ninja_workspace
    package = copy_tool(source, "BuildRecords.cmake", "DurinBuildTool.cmake", "Testing/NativeTestRegistry.cmake")
    tests = source / "Tests"
    tests.mkdir()
    (tests / "Probe.cpp").touch()
    configure(source, build, f"""
include("{source.as_posix()}/CMake/Testing/NativeTestRegistry.cmake")
add_custom_target(ProbeTests SOURCES Tests/Probe.cpp)
durin_record_native_test(ProbeTests ordinary "World;Core" Engine "" "" "")
durin_record_native_test_inventory("${{CMAKE_SOURCE_DIR}}/Tests")
durin_generate_native_test_registry("${{CMAKE_BINARY_DIR}}/DurinNativeTestRegistry.json")
""")
    registry = build / "DurinNativeTestRegistry.json"
    original = registry.read_bytes()
    data = json.loads(original)
    assert data["identity"] == {
        "sourceDir": source.resolve().as_posix(), "binaryDir": build.resolve().as_posix(), "preset": build.name,
    }
    assert data["targets"][0]["domains"] == ["core", "world"]
    check_reconfigure(build, ignored=[
        package / "commands/game_receipt.py", package / "target_graph.py", package / "native_test_graph.py",
    ], changed=[
        source / "CMake/BuildRecords.cmake", package / "cli.py", package / "commands/__init__.py",
        package / "commands/native_tests.py", package / "cmake_records.py", package / "native_test_registry.py",
    ])
    (tests / "Unassigned.mm").touch()
    result = subprocess.run(["ninja", "-C", build], capture_output=True)
    assert result.returncode != 0
    assert b"not assigned to an execution domain" in result.stdout + result.stderr
    assert registry.read_bytes() == original


def _workspace(root):
    files = ["Engine/Engine.dproject", "Game Files/Game.dproject"]
    for relative in files:
        path = root / relative
        path.parent.mkdir(parents=True)
        path.write_text(json.dumps({"ProjectName": path.stem}), encoding="utf-8")
        (path.parent / "CMakeLists.txt").touch()
    (root / "Durin.dworkspace").write_text(json.dumps({"Projects": files}), encoding="utf-8")
    return files


def test_invalid_workspace_does_not_emit_partial_results(tmp_path):
    files = _workspace(tmp_path)
    (tmp_path / files[1]).write_text('{"ProjectName": "Mismatch"}', encoding="utf-8")
    result = subprocess.run(
        [sys.executable, "-I", PACKAGE / "__main__.py", "workspace-projects", "--root", tmp_path],
        cwd=tmp_path, capture_output=True,
    )
    assert result.returncode == 1
    assert result.stdout == b""
    assert b"Mismatch.dproject" in result.stderr
    assert b"Traceback" not in result.stderr


def test_empty_game_build_does_not_watch_unused_planners(ninja_workspace):
    workspace, build = ninja_workspace
    package = copy_tool(workspace)
    configure(workspace, build, f"""
set(DURIN_RUNTIME_VARIANT DurinGame)
set(CMAKE_BUILD_TYPE Debug)
set(WIN32 TRUE)
include("{ROOT.as_posix()}/CMake/Deployment/PluginBuild.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/GameReceipt.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/ExportComponent.cmake")
durin_generate_plugin_builds()
durin_generate_game_receipts()
durin_generate_export_component()
""")
    unused = ("plugin_inventory_inputs", "game_receipt_inputs", "build_identity",
              "export_backend", "export_component_inputs", "native_test_registry", "file_utils")
    (workspace / "CMake").mkdir()
    check_reconfigure(build, ignored=[workspace / "CMake/unused.cmake", *(package / f"{m}.py" for m in unused)])


def test_workspace_configures_without_devtool_and_tracks_membership(ninja_workspace):
    workspace, build = ninja_workspace
    files = _workspace(workspace)
    copy_tool(workspace)
    shared = workspace / (TOOL.parent / "DurinBuild").relative_to(ROOT)
    shutil.copytree(TOOL.parent / "DurinBuild", shared, ignore=shutil.ignore_patterns("__pycache__", "tests"))
    configure(workspace, build, f"""
include("{ROOT.as_posix()}/CMake/DurinBuildTool.cmake")
include("{ROOT.as_posix()}/CMake/Project/WorkspaceSetup.cmake")
durin_load_workspace_projects(files)
file(WRITE "${{CMAKE_BINARY_DIR}}/projects" "${{files}}")
""")
    output = build / "projects"
    assert output.read_text(encoding="utf-8") == ";".join((workspace / f).resolve().as_posix() for f in files)
    command = ["ninja", "-C", build]
    check_reconfigure(build, ignored=[
        shared / "durin_build/module_config.py", shared / "durin_build/plugin_config.py",
    ], changed=[shared / path for path in (
        "schemas/durin-workspace.schema.json", "schemas/durin-project.schema.json",
        "durin_build/__init__.py", "durin_build/workspace.py", "durin_build/project_config.py",
        "durin_build/descriptor_context.py", "durin_build/identifiers.py", "durin_build/json_contract.py",
    )])
    (workspace / "Durin.dworkspace").write_text(json.dumps({"Projects": files[:1]}), encoding="utf-8")
    subprocess.run(command, check=True)
    assert output.read_text(encoding="utf-8") == (workspace / files[0]).resolve().as_posix()
    (workspace / files[0]).write_text("{}", encoding="utf-8")
    result = subprocess.run(command, capture_output=True)
    assert result.returncode != 0
    assert b"ProjectName" in result.stdout + result.stderr


def test_cmake_configure_and_incremental_build(ninja_workspace):
    workspace, build = ninja_workspace
    package = copy_tool(workspace)
    configure(workspace, build, f"""
include("{ROOT.as_posix()}/CMake/DurinBuildTool.cmake")
execute_process(COMMAND ${{DURIN_DBT_COMMAND}} info
    OUTPUT_FILE "${{CMAKE_BINARY_DIR}}/info.json" COMMAND_ERROR_IS_FATAL ANY)
add_custom_command(OUTPUT probe.stamp
    COMMAND ${{DURIN_DBT_COMMAND}} info
    COMMAND "${{CMAKE_COMMAND}}" -E touch probe.stamp
    DEPENDS ${{DURIN_DBT_ENTRY_INPUTS}} VERBATIM)
add_custom_target(probe DEPENDS probe.stamp)
""")
    assert Path(json.loads((build / "info.json").read_bytes())["packageDir"]) == package.resolve()
    command = ["ninja", "-C", build, "probe"]
    stamp = build / "probe.stamp"
    subprocess.run(command, check=True)
    previous = stamp.stat().st_mtime_ns
    subprocess.run(command, check=True)
    assert stamp.stat().st_mtime_ns == previous
    (package / "cli.py").touch()
    subprocess.run(command, check=True)
    assert stamp.stat().st_mtime_ns != previous
