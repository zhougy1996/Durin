"""Exercise Game receipt planning and incremental publication without compiling the engine."""
import hashlib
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
        "1.0\tMacOS\tarm64\tRelease\tDurinGame\tabi\tSample\tclang\t\n"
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


@pytest.fixture
def receipt_project(tmp_path):
    if not shutil.which("ninja") or not shutil.which("cmake"):
        pytest.skip("Requires CMake and Ninja")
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
    (engine / "Detail.inl").touch()
    (engine / "CMakeLists.txt").write_text("""
# Exercise real target membership without invoking a compiler or archiver.
set(CMAKE_CXX_CREATE_STATIC_LIBRARY "<CMAKE_COMMAND> -E touch <TARGET>")
add_library(Headers STATIC Detail.inl)
set_target_properties(Headers PROPERTIES LINKER_LANGUAGE CXX)
""", encoding="utf-8")
    (workspace / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(Probe NONE)
set(Python_EXECUTABLE "{Path(sys.executable).as_posix()}")
set(DURIN_WORKSPACE_DIR "${{CMAKE_SOURCE_DIR}}")
include("{ROOT.as_posix()}/CMake/Deployment/PluginBuild.cmake")
include("{ROOT.as_posix()}/CMake/Deployment/GameReceipt.cmake")
include("{ROOT.as_posix()}/CMake/Project/ProjectTargets.cmake")
set(DURIN_ENGINE_VERSION_STRING 1.0)
set(DURIN_RUNTIME_VARIANT DurinGame)
set(DURIN_TARGET_PLATFORM Win64)
set(WIN32 TRUE)
set(CMAKE_SYSTEM_PROCESSOR AMD64)
set(CMAKE_CXX_COMPILER "VS/MSVC/14.44.35207/bin/cl.exe")
set(CMAKE_EXECUTABLE_SUFFIX ".exe")
add_executable(DurinLauncher IMPORTED)
set_target_properties(DurinLauncher PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/launcher.exe"
    DURIN_DYNAMIC_DEPENDENCIES Core)
add_library(Core SHARED IMPORTED)
add_subdirectory(Engine)
set(module_name Core)
durin_module_runtime_file("{engine.as_posix()}/extra file" "Data/extra file" RuntimeData MIT "vendor|package")
set_target_properties(Core PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/Core.dll"
    DURIN_DYNAMIC_DEPENDENCIES Headers
    DURIN_MODULE_DESCRIPTOR "{engine.as_posix()}/Core.dmodule"
    DURIN_MODULE_RUNTIME_SOURCES "${{module_runtime_sources}}"
    DURIN_MODULE_RUNTIME_RECORDS "${{module_runtime_records}}"
    DURIN_DECLARED_RUNTIME_FILES "{engine.as_posix()}/data.bin|Data/data.bin|RuntimeData||")
durin_register_game_project(Engine "{engine.as_posix()}/Engine.dproject" "")
durin_register_plugin_catalog(Sample "{engine.as_posix()}/catalog.json")
add_library(Water SHARED IMPORTED)
set_target_properties(Water PROPERTIES IMPORTED_LOCATION "{engine.as_posix()}/Water.dll"
    DURIN_DEPLOY_OWNER Water DURIN_MODULE_DESCRIPTOR "{engine.as_posix()}/Water.dmodule")
durin_register_game_project(Sample "{engine.as_posix()}/Engine.dproject" "")
durin_generate_game_receipts()
""", encoding="utf-8")

    def configure():
        subprocess.run(["cmake", "-G", "Ninja", "-S", workspace, "-B", build,
                        "-DCMAKE_BUILD_TYPE=Debug"], check=True)

    receipt = build / "TargetReceipts/Sample/Debug/TargetReceipt.json"

    def run():
        subprocess.run(["ninja", "-C", build, "SampleGameReceipt"], check=True)
        return json.loads(receipt.read_text(encoding="utf-8"))

    return workspace, build, receipt, configure, run


def test_engine_and_project_publication_edges(receipt_project):
    workspace, build, receipt, configure, run = receipt_project
    configure()
    engine = build / "TargetReceipts/Engine/Debug/TargetReceipt.json"
    subprocess.run(["ninja", "-C", build, "EngineGameReceipt"], check=True)
    assert engine.exists() and not receipt.exists()
    stamp = engine.stat().st_mtime_ns
    subprocess.run(["ninja", "-C", build], check=True)
    assert receipt.exists() and engine.stat().st_mtime_ns == stamp
    first = json.loads(receipt.read_bytes())
    (workspace / "Engine/Core.dll").write_bytes(b"new core")
    updated = run()
    assert updated["Identity"]["EngineBuild"] != first["Identity"]["EngineBuild"]
    assert updated["Identity"]["EngineBuild"] == json.loads(engine.read_bytes())["Identity"]["EngineBuild"]
    assert any(p["Destination"] == "Binaries/Win64/Sample.exe" for p in updated["Products"])


def test_project_does_not_build_unrelated_engine_products(receipt_project):
    workspace, build, _, configure, run = receipt_project
    rules = workspace / "CMakeLists.txt"
    rules.write_text(rules.read_text(encoding="utf-8").replace(
        'Engine.dproject" "")', 'Engine.dproject" "Water")', 1), encoding="utf-8")
    configure()
    (workspace / "Engine/Water.dll").unlink()
    assert run()["Identity"]["Project"] == "Sample"
    assert not (build / "TargetReceipts/Engine/Debug/TargetReceipt.json").exists()


def test_receipt_target_builds_generated_dependencies(receipt_project):
    workspace, _, _, configure, run = receipt_project
    engine = workspace / "Engine"
    # Mirror DHT's stamp, byproducts and target ordering in a subdirectory.
    with (engine / "CMakeLists.txt").open("a", encoding="utf-8") as rules:
        rules.write("""
set(dir "${CMAKE_CURRENT_SOURCE_DIR}/Intermediate/DHT")
set(outputs "${dir}/Item.gen.h" "${dir}/Item.gen.cpp")
add_custom_command(OUTPUT "${dir}/reflection.stamp" BYPRODUCTS ${outputs}
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${dir}"
    COMMAND "${CMAKE_COMMAND}" -E touch ${outputs} "${dir}/reflection.stamp"
    VERBATIM)
add_custom_target(Headers_DHT DEPENDS "${dir}/reflection.stamp" ${outputs})
add_dependencies(Headers Headers_DHT)
set_source_files_properties(${outputs} PROPERTIES HEADER_FILE_ONLY TRUE)
target_sources(Headers PRIVATE ${outputs})
""")
    generated = [engine / "Intermediate/DHT" / name for name in ("Item.gen.h", "Item.gen.cpp")]
    configure()
    run()
    assert all(path.is_file() for path in generated)
    generated[0].unlink()
    run()
    assert generated[0].is_file()


def test_game_receipt_incremental_publication(receipt_project):
    workspace, build, receipt, configure, run = receipt_project
    engine = workspace / "Engine"
    configure()
    assert not receipt.exists()
    first = run()
    validator("target-receipt-v3.schema.json").validate(first)
    assert first["Identity"]["Architecture"] == "x64"
    assert first["Prerequisites"]["MinimumVersion"] == "14.44.35207.0"
    assert {p["Destination"] for p in first["Products"]} == {
        "Binaries/Win64/Sample.exe", "Binaries/Win64/Core.dll", "Data/data.bin", "Data/extra file"}
    assert next(p for p in first["Products"] if p["Destination"] == "Data/extra file")["Provenance"] == "vendor|package"
    stamp = receipt.stat().st_mtime_ns
    run()
    assert receipt.stat().st_mtime_ns == stamp
    for name, destination in (("data.bin", "Data/data.bin"), ("extra file", "Data/extra file"),
                              ("Core.dll", "Binaries/Win64/Core.dll")):
        content = f"updated {name}".encode()
        (engine / name).write_bytes(content)
        updated = run()
        product = next(p for p in updated["Products"] if p["Destination"] == destination)
        assert product["Sha256"] == hashlib.sha256(content).hexdigest()
    assert updated["Identity"]["EngineBuild"] != first["Identity"]["EngineBuild"]
    # Re-publishing the same completed products after a source edit preserves identity.
    (engine / "Detail.inl").write_text("// newer source")
    receipt.unlink()
    assert run() == updated

    # Only the catalog connects Water to the Game closure.
    catalog = engine / "catalog.json"
    catalog.write_text(json.dumps({
        "Inputs": [dict(Path="Plugin/Water", Hash="0123456789abcdef")],
        "Modules": [dict(Name="Water", Owner="Water", Host="Runtime", Phase="Providers")],
    }))
    available = run()
    assert available["BuildInputs"] == [{"Path": "Plugin/Water", "Hash": "0123456789abcdef"}]
    water = next(module for module in available["Modules"] if module["Name"] == "Water")
    assert water["Binary"] == "Binaries/Win64/Water.dll"
    catalog.write_text('{"Modules":[],"Inputs":[]}')
    assert all(module["Name"] != "Water" for module in run()["Modules"])

    rules = workspace / "CMakeLists.txt"
    rules.write_text(rules.read_text(encoding="utf-8").replace("RuntimeData||", "RuntimeData|MIT|bad|field"),
                     encoding="utf-8")
    result = subprocess.run(["cmake", "-S", workspace, "-B", build], capture_output=True)
    assert result.returncode != 0
    assert b"Invalid DURIN_DECLARED_RUNTIME_FILES entry on Core" in result.stderr
