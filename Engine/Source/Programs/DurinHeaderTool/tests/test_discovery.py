import json
import os
from pathlib import Path
import shutil
import subprocess
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))

from durin_header_tool import config
from durin_header_tool.discovery import check_manifest, discover, write_depfile
from durin_build import build_depfile


def test_depfile_format_and_unchanged_discovery_timestamp(tmp_path, monkeypatch):
    monkeypatch.chdir(tmp_path)
    target = Path("build #$/output file.json")
    files = ["src/z $.hpp", "src/a #.h"]
    expected = r"build\ \#$$/output\ file.json: src/a\ \#.h src/z\ $$.hpp" + "\n"
    write_depfile(target, iter(files))
    discovery = target.with_suffix(".d")
    published = Path("published.d")
    build_depfile.write_depfile(published, target, map(Path, files))
    assert discovery.read_text(encoding="utf-8") == expected
    assert published.read_bytes() == discovery.read_bytes()

    os.utime(discovery, (1_000_000_000, 1_000_000_000))
    stamp = discovery.stat().st_mtime_ns
    write_depfile(target, reversed(files))
    assert discovery.stat().st_mtime_ns == stamp
    write_depfile(target, [])
    assert discovery.read_text(encoding="utf-8") == r"build\ \#$$/output\ file.json: " + "\n"


def test_discovery_uses_active_source_and_cache(tmp_path, monkeypatch):
    module = config.DurinModuleConfig(module_name="Fixture", module_dir=tmp_path)
    monkeypatch.setattr(config, "get_module_config", lambda name: module)
    monkeypatch.setattr(config, "ARCH", "Win64")
    monkeypatch.setattr(config, "RUNTIME_VARIANT", "DurinEditor")
    manifest = tmp_path / "Discovery.json"
    for name, content in {
        "Public/Identifiers.h": "struct Plain { int DCLASS; }; template<class DSTRUCT> struct T {};",
        "Public/Types.h": "#ifdef _DHT_PARSER\nDCLASS(ExportOnly) class DType {};\n#endif",
        "Private/Editor.hpp": "#if DURIN_WITH_EDITOR\nDENUM() enum E {};\n#endif",
        "Public/Strings.h": '// DCLASS()\nconst char* s = "DSTRUCT()";',
        "Public/Macros.h": "#define DCLASS(...)\n#define DECLARE DCLASS()",
        "Public/Inactive.h": "#if 0\nDENUM()\n#endif",
        "Private/Linux/Foreign.h": "DCLASS()",
        "Tests/Outside.h": "DCLASS()",
    }.items():
        path = tmp_path / name
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(content, encoding="utf-8")
    discover(["Fixture"], manifest)
    assert module.reflect_headers == ["Private/Editor.hpp", "Public/Types.h"]
    before = manifest.stat().st_mtime_ns
    check_manifest(manifest)
    assert manifest.stat().st_mtime_ns == before
    manifest.with_suffix(".cache").write_text("truncated", encoding="utf-8")
    discover(["Fixture"], manifest)
    assert module.reflect_headers == ["Private/Editor.hpp", "Public/Types.h"]
    monkeypatch.setattr(config, "RUNTIME_VARIANT", "DurinGame")
    discover(["Fixture"], manifest)
    assert module.reflect_headers == ["Public/Types.h"]
    (tmp_path / "Private/Types.hpp").write_text("DENUM() enum E {};", encoding="utf-8")
    with pytest.raises(ValueError, match="Types.gen.cpp"):
        discover(["Fixture"], manifest)
    assert json.loads(manifest.read_bytes()) == {"Fixture": ["Public/Types.h"]}


def test_check_uses_configured_roots_without_loading_projects(tmp_path, monkeypatch):
    folder = tmp_path / "module with spaces"
    header = folder / "Private/Nested/Type.hpp"
    header.parent.mkdir(parents=True)
    header.write_text("// ordinary", encoding="utf-8")
    module = config.DurinModuleConfig(module_name="Fixture", module_dir=folder)
    monkeypatch.setattr(config, "get_module_config", lambda name: module)
    monkeypatch.setattr(config, "ARCH", "Win64")
    monkeypatch.setattr(config, "RUNTIME_VARIANT", "DurinGame")
    manifest = tmp_path / "Discovery.json"
    discover(["Fixture"], manifest)
    header.write_text("#if !DURIN_WITH_EDITOR\nDENUM() enum E {};\n#endif", encoding="utf-8")
    # No project descriptors or third-party packages are available to this check.
    command = [sys.executable, "-S", str(ROOT / "durin_header_tool/__main__.py"),
               "check_discovery", "--discovery", str(manifest), "--runtime-variant", "DurinGame",
               "--tool-fingerprint", config.TOOL_FINGERPRINT]
    subprocess.run(command, cwd=tmp_path, check=True)
    assert json.loads(manifest.read_bytes()) == {"Fixture": ["Private/Nested/Type.hpp"]}
    assert "Nested/Type.hpp" in manifest.with_suffix(".d").read_text(encoding="utf-8")


def _configure_ninja(tmp_path, workspace):
    cmake, ninja = shutil.which("cmake"), shutil.which("ninja")
    if not cmake or not ninja:
        pytest.skip("This integration test requires CMake and Ninja")
    project = tmp_path / "test project"
    build = tmp_path / "build tree"
    public = project / "Fixture/Public"
    public.mkdir(parents=True)
    header = public / "Item.h"
    header.write_text("// ordinary", encoding="utf-8")
    (project / "Dependency.export").touch()
    (project / "Engine.dproject").write_text(json.dumps({
        "ProjectName": "Engine", "ModuleDirs": {"Fixture": "Fixture"},
    }), encoding="utf-8")
    (project / "Fixture/Fixture.dmodule").write_text(json.dumps({
        "ModuleName": "Fixture", "RuntimeFiles": [
            dict(Source="a file", Destination="Data/a file", Kind="RuntimeData"),
            dict(Source="LICENSE", Destination="Licenses/example", Kind="License",
                 License="MIT", Provenance="package|${literal}"),
        ],
    }), encoding="utf-8")
    tool = workspace / "Engine/Source/Programs/DurinHeaderTool"
    (project / "dht.py").write_text(f"""
from pathlib import Path
import sys
sys.path.insert(0, {str(tool)!r})
from durin_header_tool import config
from durin_header_tool.cli.main import main
config.environment.DURIN_ENGINE_PROJECT_DIR = Path(__file__).parent
main()
""", encoding="utf-8")
    (project / "CMakeLists.txt").write_text(f"""
cmake_minimum_required(VERSION 3.24)
project(Fixture NONE)
set(DURIN_WORKSPACE_DIR "{workspace.as_posix()}")
set(DURIN_TARGET_PLATFORM Win64)
set(DURIN_RUNTIME_VARIANT DurinEditor)
include("{ROOT.parents[3].as_posix()}/CMake/Project/ProjectSetup.cmake")
foreach(input durin_build/workspace.py durin_build/plugin_config.py durin_build/project_config.py durin_build/module_config.py
              durin_build/build_depfile.py durin_build/descriptor_context.py durin_build/deployment_paths.py durin_build/identifiers.py
              durin_build/json_contract.py schemas/durin-project.schema.json schemas/durin-module.schema.json)
    if(NOT "${{DURIN_WORKSPACE_DIR}}/Engine/Source/Programs/DurinBuild/${{input}}" IN_LIST DURIN_DHT_TOOL_INPUTS)
        message(FATAL_ERROR "Missing DHT fingerprint input ${{input}}")
    endif()
endforeach()
set(DHT_MAIN "{Path(sys.executable).as_posix()}" "${{CMAKE_SOURCE_DIR}}/dht.py")
set(manifest "${{CMAKE_BINARY_DIR}}/DHTDiscovery.json")
list(APPEND DURIN_DHT_CONTEXT_ARGS --discovery "${{manifest}}")
durin_watch_reflection("${{manifest}}" ${{DURIN_DHT_CONTEXT_ARGS}})
execute_process(COMMAND ${{DHT_MAIN}} prepare_workspace_build ${{DURIN_DHT_CONTEXT_ARGS}}
    --project-file "${{CMAKE_SOURCE_DIR}}/Engine.dproject" COMMAND_ERROR_IS_FATAL ANY)
file(GLOB headers CONFIGURE_DEPENDS "Fixture/Public/*.h")
include("{ROOT.parents[3].as_posix()}/CMake/Project/ProjectTargets.cmake")
set(DURIN_DHT_LOG_LEVEL INFO)
add_subdirectory(Fixture)
""", encoding="utf-8")
    (project / "Fixture/CMakeLists.txt").write_text("""
set(_durin_module_cmake_file "${CMAKE_SOURCE_DIR}/Intermediate/Build/Win64/DurinEditor/Fixture/Fixture.module.cmake")
include("${_durin_module_cmake_file}")
file(WRITE "${CMAKE_BINARY_DIR}/records" "${module_runtime_records}")
file(WRITE "${CMAKE_BINARY_DIR}/runtime_sources" "${module_runtime_sources}")
file(WRITE "${CMAKE_BINARY_DIR}/sources" "${module_generated_srcs}")
if(module_generated_srcs)
    list(APPEND module_export_dependencies "${CMAKE_SOURCE_DIR}/Dependency.export")
    durin_add_module_dht()
    add_custom_target(generate ALL DEPENDS Fixture_DHT)
endif()
""", encoding="utf-8")
    subprocess.run([cmake, "-G", "Ninja", "-S", project, "-B", build], check=True)
    return project, build, header, ninja


def test_ninja_separates_tool_and_cache_fingerprints(tmp_path):
    workspace = tmp_path / "workspace"
    programs = workspace / "Engine/Source/Programs"
    for package in ("DurinHeaderTool/durin_header_tool", "DurinBuild/durin_build", "DurinBuild/schemas"):
        shutil.copytree(ROOT.parent / package, programs / package, ignore=shutil.ignore_patterns("__pycache__"))
    shutil.copyfile(ROOT.parents[3] / "requirements.txt", workspace / "requirements.txt")
    project, build, header, ninja = _configure_ninja(tmp_path, workspace)
    header.write_text("DSTRUCT() struct FItem { GENERATED_BODY() };", encoding="utf-8")
    module = project / "Intermediate/Build/Win64/DurinEditor/Fixture"

    def run():
        log = subprocess.check_output([ninja, "-C", build])
        assert b"Generating export metadata" in log and b"Generating reflection files" in log
        tool = (build / "DHT.fingerprint").read_text().strip()
        assert json.loads((build / "DHTContext.json").read_bytes())["Identity"]["Tool"] == tool
        cache = json.loads((build / "DHTDiscovery.cache").read_bytes())["context"][0]
        for phase in ("export", "reflection"):
            state = module / "DHTState" / f"{phase}-state.json"
            assert json.loads(state.read_bytes())["Payload"]["ToolFingerprint"] == cache
        return tool, cache

    dht = programs / "DurinHeaderTool/durin_header_tool"
    shared = programs / "DurinBuild/durin_build"
    tool, cache = run()
    for path, invalidates_cache in (
        (shared / "build_depfile.py", False),
        (dht / "generators/module_cmake_file_generator.py", False),
        (dht / "io/output_lock.py", False),
        (workspace / "requirements.txt", False),
        (dht / "parser/reflection_parser.py", True),
        (dht / "cache/phase_inputs.py", True),
        (shared / "runtime_variant_config.py", True),
    ):
        path.write_bytes(path.read_bytes() + b"\n")
        previous_tool, previous_cache = tool, cache
        tool, cache = run()
        assert tool != previous_tool, path
        assert (cache != previous_cache) == invalidates_cache, path
    assert b"[DHT]" not in subprocess.check_output([ninja, "-C", build])


def test_ninja_refreshes_graph_in_one_build(tmp_path):
    project, build, header, ninja = _configure_ninja(tmp_path, ROOT.parents[3])
    public = header.parent

    base = (project / "Fixture").resolve().as_posix()
    assert (build / "runtime_sources").read_text() == f"{base}/a file;{base}/LICENSE"
    assert (build / "records").read_text() == (
        f"file\tFixture\t{base}/a file\tData/a file\tRuntimeData\t\t\n"
        f"file\tFixture\t{base}/LICENSE\tLicenses/example\tLicense\tMIT\tpackage|${{literal}}\n"
    )

    def run():
        subprocess.run([ninja, "-C", build], check=True)
        return (build / "sources").read_text(encoding="utf-8")

    # An existing tree may have an older path-only input list when Ninja
    # updates its configure dependencies for the first time after an upgrade.
    (build / "DHTDiscovery.inputs").write_text(json.dumps([header.as_posix()]), encoding="utf-8")
    assert not run()
    inputs = build / "DHTDiscovery.inputs"
    assert "modules" in json.loads(inputs.read_bytes())
    inputs.unlink()
    assert not run()
    assert "modules" in json.loads(inputs.read_bytes())
    configured = (build / "sources").stat().st_mtime_ns
    header.write_text("// still ordinary", encoding="utf-8")
    assert not run()
    assert (build / "sources").stat().st_mtime_ns == configured
    declaration = "DSTRUCT() struct FItem { GENERATED_BODY() };"
    header.write_bytes(("\ufeff#if 1\r\n" + declaration + "\r\n#endif\r\n").encode())
    assert "Item.gen.cpp" in run()
    output = project / "Intermediate/Build/Win64/DurinEditor/Fixture/DHT"
    assert (output / "Item.gen.cpp").exists()
    header = header.rename(header.with_name("item.h"))
    assert "item.gen.cpp" in run()
    assert (output / "item.gen.cpp").exists()
    assert (output / "item.gen.h").exists()
    assert len(list(output.glob("*.gen.cpp"))) == 2
    context = build / "DHTContext.json"
    context.unlink()
    assert "item.gen.cpp" in run()
    assert json.loads(context.read_bytes())["ProjectFiles"] == {"Engine": (project / "Engine.dproject").resolve().as_posix()}
    configured = (build / "sources").stat().st_mtime_ns
    snapshot_time = context.stat().st_mtime_ns
    stamps = [output / f"Fixture.{kind}.stamp" for kind in ("export", "reflection")]
    before_edit = [stamp.stat().st_mtime_ns for stamp in stamps]
    header.write_text("\n" + declaration, encoding="utf-8")
    assert "item.gen.cpp" in run()
    assert (build / "sources").stat().st_mtime_ns == configured
    assert context.stat().st_mtime_ns == snapshot_time
    assert all(stamp.stat().st_mtime_ns > old for stamp, old in zip(stamps, before_edit))
    # Both phases consume upstream exports even when the local export is unchanged.
    (project / "Dependency.export").touch()
    log = subprocess.check_output([ninja, "-C", build])
    assert b"Generating export metadata" in log and b"Generating reflection files" in log
    assert (build / "sources").stat().st_mtime_ns == configured
    idle = subprocess.run([ninja, "-C", build], check=True, stdout=subprocess.PIPE)
    assert b"[DHT]" not in idle.stdout
    header.write_text("// ordinary again", encoding="utf-8")
    assert not run()
    assert not output.exists()
    added = public / "Added.h"
    added.write_text("// added", encoding="utf-8")
    assert not run()
    added.write_text(declaration, encoding="utf-8")
    assert "Added.gen.cpp" in run()
    renamed = added.rename(public / "Renamed.h")
    assert "Renamed.gen.cpp" in run()
    renamed.unlink()
    assert not run()
    assert not output.exists()
