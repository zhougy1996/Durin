"""Exercise the same DBT entry point from Python, CMake and Ninja."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


TOOL = Path(__file__).resolve().parents[1]
PACKAGE = TOOL / "durin_build_tool"
ROOT = TOOL.parents[3]


def test_module_and_absolute_entry_use_the_same_package(tmp_path):
    module = subprocess.check_output([sys.executable, "-m", "durin_build_tool", "info"], cwd=TOOL)
    script = subprocess.check_output([sys.executable, PACKAGE / "__main__.py", "info"], cwd=tmp_path)
    assert module == script
    info = json.loads(module)
    assert info["tool"] == "DurinBuildTool"
    assert Path(info["packageDir"]) == PACKAGE
    assert Path(info["python"]) == Path(sys.executable)


def test_dispatch_loads_only_the_selected_implementation(tmp_path):
    # Inspect a fresh interpreter, independent of imports during pytest collection.
    probe = """
import sys
sys.path.insert(0, sys.argv[1])
from durin_build_tool.cli import main

def implementations():
    return {name for name in sys.modules if name.startswith(("durin_build_tool.", "durin_build."))
            and name != "durin_build_tool.cli" and not name.startswith("durin_build_tool.commands")}

assert main(["info"]) == 0
assert not implementations(), implementations()
assert main(["cook-compatibility", "--workspace", ".", "--inputs", "missing.txt",
             "--output", "digest", "--header", "header", "--depfile", "deps"]) == 1
assert implementations() == {"durin_build_tool.cook_compatibility", "durin_build_tool.file_utils", "durin_build.build_depfile"}, implementations()
"""
    result = subprocess.run([sys.executable, "-I", "-c", probe, TOOL], cwd=tmp_path, capture_output=True, check=True)
    assert json.loads(result.stdout)["tool"] == "DurinBuildTool"
    assert result.stderr.startswith(b"DurinBuildTool: ")
    assert b"missing.txt" in result.stderr


@pytest.mark.parametrize("args", [[], ["unknown"], ["info", "--unknown"], ["native-test-registry"]])
def test_invalid_command_keeps_stdout_clean(args):
    result = subprocess.run([sys.executable, "-m", "durin_build_tool", *args], cwd=TOOL, capture_output=True)
    assert result.returncode == 2
    assert result.stdout == b""
    assert b"DurinBuildTool" in result.stderr


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_native_registry_reconfigures_for_tool_and_inventory_changes(tmp_path):
    source = tmp_path / "source tree"
    build = tmp_path / "build tree"
    package = source / PACKAGE.relative_to(ROOT)
    shutil.copytree(PACKAGE, package, ignore=shutil.ignore_patterns("__pycache__"))
    rules = source / "CMake"
    (rules / "Testing").mkdir(parents=True)
    for rule in ("BuildRecords.cmake", "DurinBuildTool.cmake", "Testing/NativeTestRegistry.cmake"):
        shutil.copyfile(ROOT / "CMake" / rule, rules / rule)
    tests = source / "Tests"
    tests.mkdir()
    (tests / "Probe.cpp").touch()
    (source / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(RegistryProbe NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
include("{rules.as_posix()}/Testing/NativeTestRegistry.cmake")
add_custom_target(ProbeTests SOURCES Tests/Probe.cpp)
durin_record_native_test(ProbeTests ordinary "World;Core" Engine "" "" "")
durin_record_native_test_inventory("${{CMAKE_SOURCE_DIR}}/Tests")
durin_generate_native_test_registry("${{CMAKE_BINARY_DIR}}/DurinNativeTestRegistry.json")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", source, "-B", build], check=True)
    registry = build / "DurinNativeTestRegistry.json"
    original = registry.read_bytes()
    data = json.loads(original)
    assert data["identity"] == {
        "sourceDir": source.resolve().as_posix(), "binaryDir": build.resolve().as_posix(), "preset": build.name,
    }
    assert data["targets"][0]["domains"] == ["core", "world"]
    command = ["ninja", "-C", build]
    marker = b"Generated native-test registry"
    assert marker not in subprocess.check_output(command)
    for unused in ("commands/cook.py", "target_graph.py", "native_test_graph.py"):
        (package / unused).touch()
        assert marker not in subprocess.check_output(command)
    assert not (build / "DurinNativeTestGraph.tsv").exists()
    assert not (build / "DurinNativeTestDeployment.json").exists()
    for dependency in (
        rules / "BuildRecords.cmake", package / "cli.py", package / "commands/__init__.py",
        package / "commands/native_tests.py", package / "cmake_records.py", package / "native_test_registry.py",
    ):
        dependency.touch()
        assert marker in subprocess.check_output(command)
        assert marker not in subprocess.check_output(command)
    (tests / "Unassigned.mm").touch()
    result = subprocess.run(command, capture_output=True)
    assert result.returncode != 0
    assert b"not assigned to an execution domain" in result.stdout + result.stderr
    assert registry.read_bytes() == original


def test_invalid_plugin_graph_preserves_template_and_emits_no_targets(tmp_path):
    graph = tmp_path / "Targets.tsv"
    graph.write_text("1.0\tWin64\tx64\tDebug\tDurinEditor\tabi\nmodule\tSurface\tWater\tSurface\ntarget\tSurface\tSTATIC_LIBRARY\tunused\n")
    template = tmp_path / "Inventory.inputs.in"
    template.write_text("previous")
    result = subprocess.run(
        [sys.executable, "-I", PACKAGE / "__main__.py", "plugin-inventory-inputs",
         "--graph", graph, "--output", template],
        cwd=tmp_path, capture_output=True,
    )
    assert result.returncode == 1
    assert result.stdout == b""
    assert b"Plugin module Surface has no native binary" in result.stderr
    assert template.read_text() == "previous"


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


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_empty_game_build_does_not_watch_unused_planners(tmp_path):
    package = tmp_path / PACKAGE.relative_to(ROOT)
    shutil.copytree(PACKAGE, package, ignore=shutil.ignore_patterns("__pycache__"))
    build = tmp_path / "build"
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(EmptyGame NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(DURIN_RUNTIME_VARIANT DurinGame)
set(CMAKE_BUILD_TYPE Debug)
set(WIN32 TRUE)
include("{ROOT.as_posix()}/CMake/Deployment/PluginBuild.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/GameReceipt.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/ExportComponent.cmake")
durin_generate_plugin_builds()
durin_generate_game_receipts()
durin_generate_export_component()
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build], check=True)
    for module in ("plugin_inventory_inputs", "game_receipt_inputs", "build_identity",
                   "export_backend", "export_component_inputs", "native_test_registry", "file_utils"):
        (package / f"{module}.py").touch()
    rules = tmp_path / "CMake"
    rules.mkdir()
    (rules / "unused.cmake").touch()
    subprocess.run(["ninja", "-C", build], check=True)
    assert (build / "configured").read_text() == "x"


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_workspace_configures_without_devtool_and_tracks_membership(tmp_path):
    workspace = tmp_path / "workspace with spaces"
    files = _workspace(workspace)
    for tool in (TOOL, TOOL.parent / "DurinBuild"):
        shutil.copytree(tool, workspace / tool.relative_to(ROOT), ignore=shutil.ignore_patterns("__pycache__", "tests"))
    build = tmp_path / "build"
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(WorkspaceProbe NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
include("{ROOT.as_posix()}/CMake/DurinBuildTool.cmake")
include("{ROOT.as_posix()}/CMake/Project/WorkspaceSetup.cmake")
durin_load_workspace_projects(files)
file(WRITE "${{CMAKE_BINARY_DIR}}/projects" "${{files}}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    output = build / "projects"
    assert output.read_text(encoding="utf-8") == ";".join((workspace / f).resolve().as_posix() for f in files)
    command = ["ninja", "-C", build]
    stamp = output.stat().st_mtime_ns
    subprocess.run(command, check=True)
    assert output.stat().st_mtime_ns == stamp
    shared = workspace / "Engine/Source/Programs/DurinBuild"
    # No DHT ProjectSetup in this fixture. Only the workspace reader owns these inputs.
    for module in ("module_config", "plugin_config"):
        (shared / f"durin_build/{module}.py").touch()
    subprocess.run(command, check=True)
    assert output.stat().st_mtime_ns == stamp
    for relative in (
        "schemas/durin-workspace.schema.json", "schemas/durin-project.schema.json",
        "durin_build/__init__.py", "durin_build/workspace.py", "durin_build/project_config.py",
        "durin_build/descriptor_context.py", "durin_build/identifiers.py", "durin_build/json_contract.py",
    ):
        (shared / relative).touch()
        subprocess.run(command, check=True)
        assert output.stat().st_mtime_ns != stamp, relative
        stamp = output.stat().st_mtime_ns
    subprocess.run(command, check=True)
    assert output.stat().st_mtime_ns == stamp
    (workspace / "Durin.dworkspace").write_text(json.dumps({"Projects": files[:1]}), encoding="utf-8")
    subprocess.run(command, check=True)
    assert output.read_text(encoding="utf-8") == (workspace / files[0]).resolve().as_posix()
    (workspace / files[0]).write_text("{}", encoding="utf-8")
    result = subprocess.run(command, capture_output=True)
    assert result.returncode != 0
    assert b"ProjectName" in result.stdout + result.stderr


@pytest.mark.skipif(not shutil.which("cmake") or not shutil.which("ninja"), reason="Requires CMake and Ninja")
def test_cmake_configure_and_incremental_build(tmp_path):
    workspace = tmp_path / "workspace with spaces"
    package = workspace / PACKAGE.relative_to(ROOT)
    shutil.copytree(PACKAGE, package, ignore=shutil.ignore_patterns("__pycache__"))
    build = tmp_path / "build tree"
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(DBTProbe NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
include("{ROOT.as_posix()}/CMake/DurinBuildTool.cmake")
execute_process(COMMAND ${{DURIN_DBT_COMMAND}} info
    OUTPUT_FILE "${{CMAKE_BINARY_DIR}}/info.json" COMMAND_ERROR_IS_FATAL ANY)
add_custom_command(OUTPUT probe.stamp
    COMMAND ${{DURIN_DBT_COMMAND}} info
    COMMAND "${{CMAKE_COMMAND}}" -E touch probe.stamp
    DEPENDS ${{DURIN_DBT_ENTRY_INPUTS}} VERBATIM)
add_custom_target(probe DEPENDS probe.stamp)
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    info = (build / "info.json").read_bytes().strip()
    assert Path(json.loads(info)["packageDir"]) == package.resolve()
    command = ["ninja", "-C", build, "probe"]
    assert info in subprocess.check_output(command)
    assert info not in subprocess.check_output(command)
    (package / "cli.py").touch()
    assert info in subprocess.check_output(command)
