"""Configure a deployment graph without compiling any native targets."""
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
    # Backend generation is independent of the binary recipe under test.
    generator = tmp_path / "Engine/Scripts/Build/export_component.py"
    generator.parent.mkdir(parents=True)
    generator.touch()
    (tmp_path / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(ExportProbe NONE)
include("{rules.as_posix()}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_RUNTIME_VARIANT DurinEditor)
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
    subprocess.run(["cmake", "-G", "Ninja", "-S", tmp_path, "-B", build], check=True)
    files = {Path(line).name for line in (build / "ExportComponent.inputs").read_text().splitlines()}
    assert "Provider" in files
    assert "BuildOnly" not in files
