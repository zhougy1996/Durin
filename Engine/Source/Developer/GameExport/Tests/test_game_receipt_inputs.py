"""Exercise Game receipt planning and incremental publication without compiling the engine."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

from test_contracts import validator


ROOT = Path(__file__).resolve().parents[5]
TOOL = ROOT / "Engine/Source/Programs/DurinBuildTool"
sys.path.insert(0, str(TOOL))
from durin_build_tool.game_receipt_inputs import assemble


def test_macos_plan_keeps_link_only_targets_and_checks_redistribution(tmp_path):
    graph = tmp_path / "Targets.tsv"
    facts = (
        "1.0\tMacOS\tarm64\tRelease\tDurinGame\tabi\tSample\tclang\t\tcompat\n"
        "target\tDurinLauncher\tEXECUTABLE\t\t\tSDK::Headers\tRenderer\tlauncher\tlauncher\t\t\n"
        "target\tSDK::Headers\tINTERFACE_LIBRARY\t\t\t\t\tunused\tunused\t\t\n"
        "target\tRenderer\tMODULE_LIBRARY\tPlugin\t\t\t\tlib.dylib\tlib.dylib\tMIT\tvendor\n"
    )
    graph.write_text(facts, encoding="utf-8")
    plan = assemble(graph)
    assert "module\tDurinLauncher\tEngine\tSDK__Headers\tRenderer\n" in plan
    assert "module\tSDK__Headers\tEngine" in plan and "unused" not in plan
    assert "Binaries/MacOS/Sample\t" in plan and "crt\t" not in plan
    assert "NativeLibrary\tlib.dylib\tBinaries/MacOS/lib.dylib\tMIT\tvendor" in plan
    graph.write_text(facts.replace("MIT\tvendor", "\t"), encoding="utf-8")
    with pytest.raises(ValueError, match="Renderer needs license"):
        assemble(graph)


@pytest.mark.skipif(not shutil.which("ninja") or not shutil.which("cmake"), reason="Requires CMake and Ninja")
def test_game_receipt_incremental_publication(tmp_path):
    workspace = tmp_path / "source tree"
    build = tmp_path / "build tree"
    engine = workspace / "Engine"
    for package in (TOOL / "durin_build_tool", TOOL.parent / "DurinBuild/durin_build"):
        shutil.copytree(package, workspace / package.relative_to(ROOT), ignore=shutil.ignore_patterns("__pycache__"))
    for path in ("CMakePresets.json", "Durin.dworkspace", "Engine/Engine.dproject",
                 "Engine/Core.dmodule", "Engine/launcher.exe", "Engine/Core.dll", "Engine/data.bin"):
        (workspace / path).touch()
    (engine / "catalog.json").write_text('{"Modules":[],"Inputs":[]}')
    (engine / "extra file").write_bytes(b"extra")
    (engine / "Water.dll").touch()
    (engine / "Water.dmodule").touch()
    (engine / "compat").write_text("0" * 64)
    inline = engine / "Source/Runtime/Core/Private/Detail.inl"
    inline.parent.mkdir(parents=True)
    inline.write_text("// original")
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(Probe NONE)
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
include("{ROOT.as_posix()}/CMake/Deployment/PluginBuild.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/GameReceipt.cmake")
include("{ROOT.as_posix()}/CMake/Project/ProjectTargets.cmake")
file(APPEND "${{CMAKE_BINARY_DIR}}/configured" "x")
set(DURIN_ENGINE_VERSION_STRING 1.0)
set(DURIN_RUNTIME_VARIANT DurinGame)
set(DURIN_TARGET_PLATFORM Win64)
set(WIN32 TRUE)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_CXX_COMPILER "VS/MSVC/14.44.35207/bin/cl.exe")
set(CMAKE_EXECUTABLE_SUFFIX ".exe")
set(DURIN_COOK_COMPATIBILITY_FILE "{engine.as_posix()}/compat")
add_executable(DurinLauncher IMPORTED)
set_target_properties(DurinLauncher PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/launcher.exe"
    DURIN_DYNAMIC_DEPENDENCIES Core)
add_library(Core SHARED IMPORTED)
durin_collect_native_sources(core_sources "${{CMAKE_SOURCE_DIR}}/Engine/Source/Runtime/Core/Private")
# Exercise real target membership without invoking a compiler or archiver.
set(CMAKE_CXX_CREATE_STATIC_LIBRARY "<CMAKE_COMMAND> -E touch <TARGET>")
add_library(Headers STATIC ${{core_sources}})
set_target_properties(Headers PROPERTIES LINKER_LANGUAGE CXX)
set(module_name Core)
durin_module_runtime_file("{engine.as_posix()}/extra file" "Data/extra file" RuntimeData MIT "vendor|package")
set_target_properties(Core PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/Core.dll"
    DURIN_DYNAMIC_DEPENDENCIES Headers
    DURIN_MODULE_DESCRIPTOR "{engine.as_posix()}/Core.dmodule"
    DURIN_MODULE_RUNTIME_SOURCES "${{module_runtime_sources}}"
    DURIN_MODULE_RUNTIME_RECORDS "${{module_runtime_records}}"
    DURIN_DECLARED_RUNTIME_FILES "{engine.as_posix()}/data.bin|Data/data.bin|RuntimeData||")
durin_register_plugin_catalog(Sample "{engine.as_posix()}/catalog.json")
add_library(Water SHARED IMPORTED)
set_target_properties(Water PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/Water.dll"
    DURIN_DEPLOY_OWNER Water DURIN_MODULE_DESCRIPTOR "{engine.as_posix()}/Water.dmodule")
durin_register_game_project(Sample "{engine.as_posix()}/Engine.dproject" "")
durin_generate_game_receipts()
""", encoding="utf-8")
    subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build,
                    "-DCMAKE_BUILD_TYPE=Debug"], check=True)
    receipt = build / "TargetReceipts/Sample/Debug/TargetReceipt.json"
    assert not receipt.exists()

    def run():
        subprocess.run(["ninja", "-C", build, "SampleGameReceipt"], check=True)
        return json.loads(receipt.read_text(encoding="utf-8"))

    first = run()
    validator("target-receipt-v1.schema.json").validate(first)
    assert first["Identity"]["Architecture"] == "x64"
    assert first["Prerequisites"]["MinimumVersion"] == "14.44.35207.0"
    assert {p["Destination"] for p in first["Products"]} == {
        "Binaries/Win64/Sample.exe", "Binaries/Win64/Core.dll", "Data/data.bin", "Data/extra file"}
    assert next(p for p in first["Products"] if p["Destination"] == "Data/extra file")["Provenance"] == "vendor|package"
    stamp = receipt.stat().st_mtime_ns
    run()
    assert receipt.stat().st_mtime_ns == stamp
    inline.write_text("// changed")
    assert run()["InputFingerprint"] != first["InputFingerprint"]
    inline.write_text("// original")
    assert run()["InputFingerprint"] == first["InputFingerprint"]
    (engine / "Core.dmodule").write_text("changed descriptor")
    assert run()["InputFingerprint"] != first["InputFingerprint"]
    (engine / "data.bin").write_bytes(b"changed data")
    updated = run()
    assert updated["Products"] != first["Products"]
    (engine / "extra file").write_bytes(b"updated")
    assert run()["Products"] != updated["Products"]
    configured = build / "configured"
    assert configured.read_text() == "x"
    package = workspace / TOOL.relative_to(ROOT) / "durin_build_tool"
    depfile_writer = engine / "Source/Programs/DurinBuild/durin_build/build_depfile.py"
    previous = run()
    for module, count in (
        (depfile_writer, 1),
        (package / "target_receipt.py", 1),
        (package / "file_utils.py", 1),
        (package / "game_receipt_inputs.py", 2),
        (package / "build_identity.py", 3),
        (depfile_writer.with_name("deployment_paths.py"), 4),
        (package / "cli.py", 5),
    ):
        with module.open("a", encoding="utf-8") as stream:
            stream.write("\n# updated implementation\n")
        current = run()
        assert current["InputFingerprint"] != previous["InputFingerprint"]
        assert configured.read_text() == "x" * count
        previous = current
    stamp = receipt.stat().st_mtime_ns
    run()
    assert receipt.stat().st_mtime_ns == stamp

    # Only the catalog connects Water to the Game closure.
    catalog = engine / "catalog.json"
    catalog.write_text(json.dumps({
        "Inputs": [dict(Path="Plugin/Water", Hash="0123456789abcdef")],
        "Modules": [dict(Name="Water", Owner="Water", Host="Runtime", Phase="Providers")],
    }))
    water = next(module for module in run()["Modules"] if module["Name"] == "Water")
    assert water["Binary"] == "Binaries/Win64/Water.dll"
    catalog.write_text('{"Modules":[],"Inputs":[]}')
    assert all(module["Name"] != "Water" for module in run()["Modules"])

    rules = workspace / "CMakeLists.txt"
    rules.write_text(rules.read_text(encoding="utf-8").replace("RuntimeData||", "RuntimeData|MIT|bad|field"),
                     encoding="utf-8")
    result = subprocess.run(["cmake", "-S", workspace, "-B", build], capture_output=True)
    assert result.returncode != 0
    assert b"Invalid DURIN_DECLARED_RUNTIME_FILES entry on Core" in result.stderr
