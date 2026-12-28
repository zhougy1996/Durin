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


@pytest.mark.skipif(sys.platform not in ("win32", "darwin"), reason="Export requires Windows or macOS")
def test_export_excludes_build_only_dependencies(tmp_path):
    rules = Path(__file__).resolve().parents[5] / "CMake/Deployment/ExportComponent.cmake"
    # Run the actual DBT commands with imported artifacts and no DevTool checkout.
    programs = Path("Engine/Source/Programs")
    for package in ("DurinBuildTool/durin_build_tool", "DurinBuild/durin_build"):
        relative = programs / package
        shutil.copytree(rules.parents[2] / relative, tmp_path / relative, ignore=shutil.ignore_patterns("__pycache__"))
    (tmp_path / "Durin.dworkspace").write_text('{"Projects":["Engine/Engine.dproject"]}')
    (tmp_path / "Engine/Engine.dproject").write_text('{"ProjectName":"Engine"}')
    presets = tmp_path / "CMakePresets.json"
    presets.write_text('{"version":3,"configurePresets":[]}')
    contracts = tmp_path / "Engine/Source/Developer/GameExport/Contracts"
    contracts.mkdir(parents=True)
    for policy in ("win64-system-v1.json", "macos-system-v1.json"):
        (contracts / policy).touch()
    (tmp_path / "compat").write_text("a" * 64)
    (contracts / "probe.schema.json").write_text("{}")
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(ExportProbe NONE)
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
include("{rules.as_posix()}")
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
set(DURIN_RUNTIME_VARIANT DurinEditor)
set(DURIN_COOK_COMPATIBILITY_FILE "${{CMAKE_SOURCE_DIR}}/compat")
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
foreach(lib IN ITEMS Provider BuildOnly)
    add_library(${{lib}} SHARED IMPORTED)
    set_target_properties(${{lib}} PROPERTIES IMPORTED_LOCATION "${{CMAKE_BINARY_DIR}}/${{lib}}")
endforeach()
add_dependencies(DurinAssetTool BuildOnly)
set_property(TARGET DurinAssetTool PROPERTY DURIN_DYNAMIC_DEPENDENCIES Provider)
durin_generate_export_component()
""", encoding="utf-8")
    build = tmp_path / "build"
    build.mkdir()
    for name in ("DurinExportTool", "DurinAssetTool", "Provider", "BuildOnly"):
        (build / name).touch()
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build], check=True)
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
    assert json.loads(component.read_text())["EngineBuild"] == "source:" + "a" * 64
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
    for count, module in enumerate((package / "export_component_inputs.py", resolver), start=2):
        module.touch()
        assert not run()
        assert configured.read_text() == "x" * count
    (package / "export_component.py").touch()
    assert run()
    assert configured.read_text() == "xxxx"
    assert not run()
    presets.write_text(json.dumps({"version": 3, "configurePresets": [{
        "name": "Game", "binaryDir": "${sourceDir}/Products",
        "cacheVariables": {"DURIN_RUNTIME_VARIANT": "DurinGame", "CMAKE_BUILD_TYPE": "Release",
                           "CMAKE_SYSTEM_NAME": "Windows"},
    }]}))
    assert run()
    assert json.loads((runtime / "ExportBackend.json").read_text())["Games"][0]["Name"] == "Game"
    assert not run()
