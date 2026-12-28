"""Exercise the actual Ninja dependency graph without building the engine."""

import hashlib
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


ROOT = Path(__file__).resolve().parents[5]
PROGRAMS = Path("Engine/Source/Programs")
TOOL = PROGRAMS / "DurinBuildTool/durin_build_tool"
SHARED = PROGRAMS / "DurinBuild/durin_build"
DHT = PROGRAMS / "DurinHeaderTool/durin_header_tool"
SCHEMAS = PROGRAMS / "DurinBuild/schemas"
MARKER = b"Computing CookCompatibility"


def _configure(tmp_path, *, with_dht=False):
    cmake, ninja = shutil.which("cmake"), shutil.which("ninja")
    if not cmake or not ninja:
        pytest.skip("Requires CMake and Ninja")
    workspace = tmp_path / "source tree"
    build = tmp_path / "build tree"
    engine = workspace / "Engine"
    packages = [TOOL, SHARED]
    setup = ""
    if with_dht:
        packages.extend([DHT, SCHEMAS])
        workspace.mkdir()
        shutil.copyfile(ROOT / "requirements.txt", workspace / "requirements.txt")
        setup = f'include("{ROOT.as_posix()}/CMake/Project/ProjectSetup.cmake")'
    for package in packages:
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
{setup}
include("{ROOT.as_posix()}/CMake/Deployment/CookCompatibility.cmake")
durin_add_cook_compatibility("${{DURIN_WORKSPACE_PROJECT_FILES}}")
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
""", encoding="utf-8")
    subprocess.run([cmake, "-G", "Ninja", "-S", workspace, "-B", build], check=True)
    return workspace, build, ninja, source, header, builtin


def test_cook_compatibility_tracks_contents_without_reconfiguring(tmp_path):
    workspace, build, ninja, source, header, builtin = _configure(tmp_path)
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
    assert MARKER not in run(source, header)
    for module in (TOOL / "cli.py", TOOL / "cook_compatibility.py", TOOL / "file_utils.py", SHARED / "build_depfile.py"):
        (workspace / module).touch()
        assert MARKER in run(source, header)
        assert stamps == [path.stat().st_mtime_ns for path in (digest, generated)]
        assert MARKER not in run(source, header)
    assert (build / "configured").read_text() == "x"
    public = workspace / "Engine/Source/Developer/Example/Public"
    public.mkdir(parents=True)
    added = [public / f"Extra.{extension}" for extension in ("hpp", "inl", "cc", "cxx")]
    for path in added:
        path.write_text("// added")
    assert MARKER in run(source, header, *added)
    configured = (build / "configured").read_text()
    for path in added:
        path.write_text("// changed")
        assert MARKER in run(source, header, *added)
    assert (build / "configured").read_text() == configured
    for path in added:
        path.unlink()
    assert MARKER in run(source, header)
    header = header.rename(header.with_name("Renamed.h"))
    run(source, header)
    header.unlink()
    run(source)
    generated.unlink()
    run(source)
    digest.unlink()
    run(source)


def test_dht_fingerprint_and_cook_compatibility_invalidate_independently(tmp_path):
    workspace, build, ninja, *_ = _configure(tmp_path, with_dht=True)
    digest = build / "CookCompatibility.sha256"
    generated = build / "Generated/Cook/CookCompatibility.h"
    fingerprint = build / "DHT.fingerprint"
    configured = build / "configured"

    def run():
        return subprocess.check_output([ninja, "-C", build, "CookCompatibility"])

    def outputs():
        return [(p.read_bytes(), p.stat().st_mtime_ns) for p in (digest, generated)]

    def edit(path, *, reconfigure, recompute):
        before = fingerprint.read_bytes()
        count = configured.read_text()
        source = workspace / path
        source.write_bytes(source.read_bytes() + b"\n")
        log = run()
        assert configured.read_text() == count + ("x" if reconfigure else ""), path
        assert (fingerprint.read_bytes() != before) == reconfigure, path
        assert (MARKER in log) == recompute, path

    assert MARKER in run()
    initial = outputs()
    for path in (
        DHT / "generators/module_cmake_file_generator.py",
        DHT / "generators/project_cmake_file_generator.py",
        Path("requirements.txt"), SHARED / "deployment_paths.py", DHT / "__main__.py",
        DHT / "io/output_lock.py", DHT / "cache/phase_state.py", SCHEMAS / "durin-workspace.schema.json",
        SCHEMAS / "durin-plugin-build.schema.json", SCHEMAS / "durin-plugin-selection.schema.json",
    ):
        edit(path, reconfigure=True, recompute=False)
        assert outputs() == initial, path

    # The depfile writer belongs to both DHT and the DBT command.
    edit(SHARED / "build_depfile.py", reconfigure=True, recompute=True)
    assert outputs() == initial
    edit(TOOL / "cook_compatibility.py", reconfigure=False, recompute=True)
    assert outputs() == initial

    for path in (
        DHT / "generators/module_export_file_generator.py",
        DHT / "generators/module_reflection_files_generator.py",
        DHT / "parser/reflection_parser.py", SHARED / "module_config.py", SCHEMAS / "durin-module.schema.json",
    ):
        previous = digest.read_text()
        edit(path, reconfigure=True, recompute=True)
        assert digest.read_text() != previous
        assert f'"{digest.read_text().strip()}"' in generated.read_text()

    previous = digest.read_text()
    writer = workspace / DHT / "writers/new_writer.py"
    writer.write_text("# new generator")
    assert MARKER in run()
    assert digest.read_text() != previous
    writer.unlink()
    assert MARKER in run()
    assert digest.read_text() == previous
    assert MARKER not in run()
