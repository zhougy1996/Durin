"""Compiler-free workspaces for testing DBT dependency tracking."""
from pathlib import Path
import shutil
import subprocess
import sys


TOOL = Path(__file__).resolve().parents[1]
PACKAGE = TOOL / "durin_build_tool"
ROOT = TOOL.parents[3]


def copy_tool(workspace, *rules):
    package = workspace / PACKAGE.relative_to(ROOT)
    shutil.copytree(PACKAGE, package, ignore=shutil.ignore_patterns("__pycache__"))
    for rule in rules:
        path = workspace / "CMake" / rule
        path.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(ROOT / "CMake" / rule, path)
    return package


def configure(workspace, build, body):
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(DBTProbe NONE)
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
{body}
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build], check=True)


def check_reconfigure(build, *, changed=(), ignored=()):
    marker = build / "configured"
    command = ["ninja", "-C", build, "build.ninja"]
    before = marker.read_bytes()
    for path in ignored:
        path.touch()
    subprocess.run(command, check=True)
    assert marker.read_bytes() == before
    for path in changed:
        assert path.is_file(), path
        path.touch()
        subprocess.run(command, check=True)
        before += b"x"
        assert marker.read_bytes() == before, path
        subprocess.run(command, check=True)
        assert marker.read_bytes() == before, path
