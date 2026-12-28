"""Configure a deployment graph without compiling any native targets."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


pytestmark = pytest.mark.skipif(not shutil.which("ninja") or not shutil.which("cmake"), reason="Requires CMake and Ninja")


def test_deployment_traversal(tmp_path):
    rules = Path(__file__).resolve().parents[5] / "CMake/Deployment/RuntimeDependencies.cmake"
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(DeploymentProbe NONE)
include("{rules.as_posix()}")
add_library(Host INTERFACE)
add_library(HostAlias ALIAS Host)
add_library(Linked INTERFACE)
add_library(Provider INTERFACE)
target_link_libraries(Host INTERFACE Linked)
set_property(TARGET Host PROPERTY DURIN_DYNAMIC_DEPENDENCIES Provider)
target_link_libraries(Provider INTERFACE HostAlias Linked)

durin_collect_deployment_targets(game LINKED_FIRST HostAlias Host)
durin_collect_deployment_targets(export DYNAMIC_FIRST Host)
if(NOT game STREQUAL "Host;Linked;Provider" OR NOT export STREQUAL "Host;Provider;Linked")
    message(FATAL_ERROR "Unexpected deployment order: ${{game}} / ${{export}}")
endif()
if(NOT game_LINKED_Host STREQUAL "Linked" OR NOT game_DYNAMIC_Host STREQUAL "Provider"
   OR NOT game_LINKED_Provider STREQUAL "Host;Linked")
    message(FATAL_ERROR "Receipt lost direct edges through a shared dependency or cycle")
endif()
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", tmp_path / "build"], check=True)


@pytest.fixture
def export_build(tmp_path):
    if sys.platform not in ("win32", "darwin"):
        pytest.skip("Export requires Windows or macOS")
    rules = Path(__file__).resolve().parents[5] / "CMake/Deployment/ExportComponent.cmake"
    # Run the actual DBT commands with imported artifacts and no DevTool checkout.
    programs = Path("Engine/Source/Programs")
    for package in ("DurinBuildTool/durin_build_tool", "DurinBuild/durin_build", "DurinBuild/schemas"):
        relative = programs / package
        shutil.copytree(rules.parents[2] / relative, tmp_path / relative, ignore=shutil.ignore_patterns("__pycache__"))
    (tmp_path / "Durin.dworkspace").write_text('{"Projects":["Engine/Engine.dproject"]}')
    (tmp_path / "Engine/Engine.dproject").write_text('{"ProjectName":"Engine"}')
    (tmp_path / "Engine/CMakeLists.txt").touch()
    (tmp_path / "catalog.json").write_text('{"Inputs":[],"Modules":[]}')
    (tmp_path / "CMakePresets.json").write_text('{"version":3,"configurePresets":[]}')
    contracts = tmp_path / "Engine/Source/Developer/GameExport/Contracts"
    contracts.mkdir(parents=True)
    for policy in ("win64-system-v1.json", "macos-system-v1.json"):
        (contracts / policy).touch()
    (tmp_path / "Engine/BuiltinPlugins.json").write_text('{"Descriptors":[]}')
    (contracts.parent / "Public").mkdir()
    (contracts.parent / "Public/Provider.hpp").write_text("// original")
    (contracts / "probe.schema.json").write_text("{}")
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(ExportProbe NONE)
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
include("{rules.parent.as_posix()}/PluginBuild.cmake")
include("{rules.parent.as_posix()}/GameReceipt.cmake")
include("{rules.as_posix()}")
set(DURIN_ENGINE_VERSION_STRING 1.0)
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
set(DURIN_RUNTIME_VARIANT DurinEditor)
include("{rules.parent.as_posix()}/CookCompatibility.cmake")
add_library(Projects OBJECT CMakeLists.txt)
set_target_properties(Projects PROPERTIES LINKER_LANGUAGE CXX)
durin_add_cook_compatibility("${{CMAKE_SOURCE_DIR}}/Engine/Engine.dproject")
if(APPLE)
    set(DURIN_TARGET_PLATFORM MacOS)
else()
    set(DURIN_TARGET_PLATFORM Win64)
endif()
foreach(tool IN ITEMS DurinExportTool DurinAssetTool)
    add_executable(${{tool}} IMPORTED)
    set_target_properties(${{tool}} PROPERTIES IMPORTED_LOCATION "${{CMAKE_BINARY_DIR}}/${{tool}}"
        RUNTIME_OUTPUT_DIRECTORY "${{CMAKE_BINARY_DIR}}/runtime")
endforeach()
foreach(lib IN ITEMS Provider BuildOnly RuntimePlugin EditorPlugin)
    add_library(${{lib}} SHARED IMPORTED)
    set_target_properties(${{lib}} PROPERTIES IMPORTED_LOCATION "${{CMAKE_BINARY_DIR}}/${{lib}}")
endforeach()
add_dependencies(DurinAssetTool BuildOnly)
set_property(TARGET DurinAssetTool PROPERTY DURIN_DYNAMIC_DEPENDENCIES Provider)
durin_register_game_project(Engine "${{CMAKE_SOURCE_DIR}}/Engine/Engine.dproject" "")
durin_register_plugin_catalog(Engine "${{CMAKE_SOURCE_DIR}}/catalog.json")
durin_generate_plugin_builds()
# A target following the naming convention is not necessarily an inventory.
if(NOT TARGET EnginePluginBuild)
    add_custom_target(EnginePluginBuild COMMAND "${{CMAKE_COMMAND}}" -E false)
endif()
durin_generate_export_component()
""", encoding="utf-8")
    build = tmp_path / "build"
    build.mkdir()
    for name in ("DurinExportTool", "DurinAssetTool", "Provider", "BuildOnly", "RuntimePlugin", "EditorPlugin"):
        (build / name).touch()
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build, "-DCMAKE_BUILD_TYPE=Debug"], check=True)
    return build


def test_export_tracks_optional_plugin_inventory(export_build):
    build = export_build
    command = ["ninja", "-C", build, "ExportComponent"]
    inventory = build / "PluginBuild/Engine/Debug/PluginBuild.json"
    subprocess.run(command, check=True)
    assert (build / "runtime/ExportComponent.json").is_file()
    assert not inventory.exists()

    configured = build / "configured"
    planner = build.parent / "Engine/Source/Programs/DurinBuildTool/durin_build_tool/plugin_inventory_inputs.py"
    planner.touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == "x"

    # A content-only plugin has no module roots but still needs an inventory.
    catalog = build.parent / "catalog.json"
    inputs = [{"Path": "Plugin/Content", "Hash": "0123456789abcdef"}]
    catalog.write_text(json.dumps({"Inputs": inputs, "Modules": []}))
    subprocess.run(command, check=True)
    manifest = json.loads(inventory.read_text())
    assert manifest["Inputs"] == inputs
    assert manifest["Binaries"] == []
    assert configured.read_text() == "xx"
    planner.touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == "xxx"

    # Both hosts belong to the inventory. Only Runtime belongs in the export recipe.
    modules = [dict(Name=host + "Plugin", Owner="Content", Host=host) for host in ("Runtime", "Editor")]
    catalog.write_text(json.dumps({"Inputs": inputs, "Modules": modules}))
    subprocess.run(command, check=True)
    manifest = json.loads(inventory.read_text())
    assert [entry["Module"] for entry in manifest["Binaries"]] == ["RuntimePlugin", "EditorPlugin"]
    recipe = build / "ExportComponent.inputs"
    assert "RuntimePlugin" in recipe.read_text()
    assert "EditorPlugin" not in recipe.read_text()

    catalog.write_text('{"Inputs":[],"Modules":[]}')
    subprocess.run(command, check=True)
    assert "RuntimePlugin" not in recipe.read_text()
    before = configured.read_text()
    planner.touch()
    subprocess.run(command, check=True)
    assert configured.read_text() == before


def test_export_excludes_build_only_dependencies(tmp_path, export_build):
    build = export_build
    programs = Path("Engine/Source/Programs")
    presets = tmp_path / "CMakePresets.json"
    files = {Path(line).name for line in (build / "ExportComponent.inputs").read_text().splitlines()}
    assert "Provider" in files
    assert "BuildOnly" not in files
    command = ["ninja", "-C", build, "ExportComponent"]

    def run():
        return b"Publishing ExportComponent" in subprocess.check_output(command)

    assert run()
    runtime = build / "runtime"
    component = runtime / "ExportComponent.json"
    assert (runtime / "Contracts/probe.schema.json").is_file()
    digest = build / "CookCompatibility.sha256"
    original = digest.read_text().strip()
    assert json.loads(component.read_text())["EngineBuild"] == "source:" + original
    (tmp_path / "Engine/Source/Developer/GameExport/Public/Provider.hpp").write_text("// updated")
    assert run()
    assert digest.read_text().strip() != original
    assert json.loads(component.read_text())["EngineBuild"] == "source:" + digest.read_text().strip()
    assert not run()
    (build / "BuildOnly").write_bytes(b"unrelated")
    assert not run()
    (build / "Provider").write_bytes(b"updated")
    assert run()
    assert (runtime / "Provider").read_bytes() == b"updated"
    configured = build / "configured"
    assert configured.read_text() == "x"
    package = tmp_path / programs / "DurinBuildTool/durin_build_tool"
    resolver = tmp_path / programs / "DurinBuild/durin_build/cmake_presets.py"
    backend = build / "ExportBackend.json"
    stamp = backend.stat().st_mtime_ns
    template = build / "ExportComponent.inputs.in"
    template_stamp = template.stat().st_mtime_ns
    for module, reconfigure, publish in (
        (package / "export_component_inputs.py", True, False),
        (package / "export_backend.py", True, False),
        (resolver, True, False),
        (resolver.with_name("workspace.py"), True, False),
        (resolver.parents[1] / "schemas/durin-project.schema.json", True, False),
        (package / "export_component.py", False, True),
        (package / "file_utils.py", True, True),
    ):
        before = configured.read_text()
        module.touch()
        assert run() == publish, module
        assert configured.read_text() == before + ("x" if reconfigure else ""), module
        assert backend.stat().st_mtime_ns == stamp
        assert template.stat().st_mtime_ns == template_stamp
        assert not run()
    presets.write_text(json.dumps({"version": 3, "configurePresets": [{
        "name": "Game", "binaryDir": "${sourceDir}/Products",
        "cacheVariables": {"DURIN_RUNTIME_VARIANT": "DurinGame", "CMAKE_BUILD_TYPE": "Release",
                           "CMAKE_SYSTEM_NAME": "Windows"},
    }]}))
    assert run()
    assert json.loads((runtime / "ExportBackend.json").read_text())["Games"][0]["Name"] == "Game"
    assert not run()
