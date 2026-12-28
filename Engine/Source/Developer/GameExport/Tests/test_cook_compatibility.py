"""Exercise the actual Ninja dependency graph without building the engine."""

import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


ROOT = Path(__file__).resolve().parents[5]


def test_cook_compatibility_tracks_contents_without_reconfiguring(tmp_path):
    cmake, ninja = shutil.which("cmake"), shutil.which("ninja")
    if not cmake or not ninja:
        pytest.skip("Requires CMake and Ninja")
    workspace = tmp_path / "source tree"
    build = tmp_path / "build tree"
    engine = workspace / "Engine"
    programs = Path("Engine/Source/Programs")
    tool = programs / "DurinBuildTool/durin_build_tool"
    shared = programs / "DurinBuild/durin_build"
    for package in (tool, shared):
        shutil.copytree(ROOT / package, workspace / package, ignore=shutil.ignore_patterns("__pycache__"))
    builtin = engine / "BuiltinPlugins.json"
    builtin.write_text('{"Descriptors":[]}')
    source = engine / "Source/Runtime/Fixture/Private/Example.cpp"
    source.parent.mkdir(parents=True)
    source.write_text("// original")
    header = source.with_name("Example.h")
    header.write_text("// header")
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(Fixture NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_WORKSPACE_PROJECT_FILES "${{CMAKE_SOURCE_DIR}}/Engine/Engine.dproject")
set(DURIN_ENGINE_VERSION_STRING "1.0")
set(CMAKE_CXX_COMPILER_ID "Test")
set(CMAKE_CXX_COMPILER_VERSION "2")
set(CMAKE_SIZEOF_VOID_P 8)
add_library(Projects OBJECT CMakeLists.txt)
set_target_properties(Projects PROPERTIES LINKER_LANGUAGE CXX)
include("{ROOT.as_posix()}/CMake/Deployment/CookCompatibility.cmake")
durin_add_cook_compatibility("${{DURIN_WORKSPACE_PROJECT_FILES}}")
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
""", encoding="utf-8")
    subprocess.run([cmake, "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    digest = build / "CookCompatibility.sha256"
    generated = build / "Generated/Cook/CookCompatibility.h"
    assert not digest.exists()

    def run(*files):
        result = subprocess.run([ninja, "-C", build, "CookCompatibility"], check=True, stdout=subprocess.PIPE)
        contract = "1.0\nTest-2-8\n"
        for path in sorted([builtin, *files], key=Path.as_posix):
            name = path.relative_to(workspace).as_posix()
            contract += f"{name}:{hashlib.sha256(path.read_bytes()).hexdigest()}\n"
        expected = hashlib.sha256(contract.encode()).hexdigest()
        assert digest.read_text().strip() == expected
        assert f'"{expected}"' in generated.read_text()
        return result.stdout

    run(source, header)
    source.write_text("// modified")
    run(source, header)
    header.write_text("// modified header")
    run(source, header)
    stamps = [path.stat().st_mtime_ns for path in (digest, generated)]
    source.touch()
    run(source, header)
    assert stamps == [path.stat().st_mtime_ns for path in (digest, generated)]
    marker = b"Computing CookCompatibility"
    assert marker not in run(source, header)
    for module in (tool / "cli.py", tool / "cook_compatibility.py", tool / "file_utils.py", shared / "build_depfile.py"):
        (workspace / module).touch()
        assert marker in run(source, header)
        assert stamps == [path.stat().st_mtime_ns for path in (digest, generated)]
        assert marker not in run(source, header)
    assert (build / "configured").read_text() == "x"
    header = header.rename(header.with_name("Renamed.h"))
    run(source, header)
    header.unlink()
    run(source)
    generated.unlink()
    run(source)
    digest.unlink()
    run(source)
