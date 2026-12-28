"""Malformed CMake inputs must fail through the public DBT diagnostic path."""
import json
from pathlib import Path
import shutil
import subprocess
import sys

import pytest


ENTRY = Path(__file__).resolve().parents[1] / "durin_build_tool/__main__.py"
IDENTITY = "1.0\tMacOS\tarm64\tDebug\tDurinGame\tabi"
GAME = IDENTITY + "\tDemo\tclang\t\tcook\n"
PREAMBLE = IDENTITY.replace("\t", "\n") + "\n"
REGISTRY = ["native-test-registry", "--records", "data.tsv", "--output", "out", "--source-dir", ".", "--binary-dir", "."]
PLUGIN_PLAN = ["plugin-inventory-inputs", "--graph", "data.tsv", "--output", "out"]
PLUGIN = ["plugin-inventory", "--inputs", "data.tsv", "--catalog", "catalog.json", "--output", "out"]
GAME_PLAN = ["game-receipt-inputs", "--graph", "data.tsv"]
GAME_PUBLISH = ["target-receipt", "--inputs", "data.tsv", "--workspace", ".", "--artifacts", ".",
                "--project", "Demo.dproject", "--catalog", "catalog.json", "--output", "out"]
EXPORT = ["export-component-inputs", "--graph", "data.tsv", "--platform", "Win64", "--cmake", "cmake", "--output", "out"]


@pytest.mark.parametrize("command,content,line,reason", [
    (REGISTRY, "target\tX\tordinary\tcore\t\t\t\t\t.\t\t\n", 1, "expected 11 fields"),
    (REGISTRY, "inventory\t.\t\nbogus\tvalue\n", 2, "Unexpected native-test record"),
    (EXPORT, "EXECUTABLE\t\tFALSE\ttool\tdlls\nSHARED_LIBRARY\t\tTRUE\tlib\n", 2, "expected 5 fields"),
    (PLUGIN_PLAN, "", 1, "incomplete header"),
    (PLUGIN_PLAN, "1.0\tWin64\n", 1, "expected 6 fields"),
    (PLUGIN, "1.0\nWin64\n---\n", 4, "incomplete header"),
    (PLUGIN_PLAN, IDENTITY.replace("Debug", "Profile"), 1, "Configuration"),
    (PLUGIN, PREAMBLE.replace("Debug", "$<CONFIG>") + "---\n", 4, "Configuration"),
    (PLUGIN, PREAMBLE.replace("DurinGame", "Other") + "---\n", 5, "RuntimeVariant"),
    (GAME_PLAN, GAME.replace("Debug", "Shipping"), 1, "Configuration"),
    (GAME_PLAN, GAME.replace("DurinGame", "DurinEditor"), 1, "RuntimeVariant"),
    (GAME_PUBLISH, PREAMBLE.replace("MacOS", "Win64") + "Demo\n", 3, "Architecture"),
    (GAME_PUBLISH, PREAMBLE.replace("Debug", "$<CONFIG>") + "Demo\n", 4, "Configuration"),
    (PLUGIN, PREAMBLE, 7, "Missing '---'"),
    (PLUGIN, PREAMBLE + "X\tEngine\tY\n---\nX\tx.dll\n", 7, "missing binary Y"),
    (PLUGIN, PREAMBLE + "---\nX\tx.dll\nY\ty.dll\n", 9, "Missing plugin binary file"),
    (GAME_PLAN, GAME + "input\n", 2, "expected 1 field"),
    (GAME_PLAN, GAME + "input\t\n", 2, "Missing input"),
    (GAME_PLAN, GAME + "file\tDemo\tsrc|dest|License|BSD|publisher|id\n", 2, "expected 6 fields"),
    (GAME_PLAN, GAME + "file\tDemo\tsrc\t../outside\tLicense\tBSD\tvendor\n", 2, "Invalid deployment destination"),
    (GAME_PUBLISH, PREAMBLE + "Demo\nmodule\tCore\tEngine\t\t\nfile\tCore\tsrc\tData//file\tRuntimeData\t\t\n",
     9, "Invalid deployment destination"),
    (GAME_PUBLISH, PREAMBLE + "Demo\ninput\n", 8, "expected 1 field"),
    (GAME_PUBLISH, PREAMBLE + "Demo\nproduct\tUnknown\tNativeLibrary\tlib\tLib/lib\t\t\n", 8, "Unknown module"),
])
def test_bad_records_report_location_before_publication(tmp_path, command, content, line, reason):
    (tmp_path / "data.tsv").write_text(content, encoding="utf-8")
    (tmp_path / "x.dll").write_bytes(b"binary")
    (tmp_path / "catalog.json").write_text('{"Inputs":[],"Modules":[]}')
    result = subprocess.run([sys.executable, "-I", ENTRY, *command], cwd=tmp_path, capture_output=True)
    assert result.returncode == 1
    assert result.stdout == b""
    assert result.stderr.startswith(f"DurinBuildTool: data.tsv:{line}: ".encode())
    assert reason.encode() in result.stderr
    assert b"Traceback" not in result.stderr
    assert not (tmp_path / "out").exists()


def test_plugin_identity_preserves_editor_shipping_and_raw_architecture(tmp_path):
    graph = "1.0\tWin64\tAMD64\t$<CONFIG>\tDurinEditor\tabi\n"
    path = tmp_path / "data.tsv"
    path.write_text(graph, encoding="utf-8")
    subprocess.run([sys.executable, "-I", ENTRY, *PLUGIN_PLAN], cwd=tmp_path, check=True)
    template = tmp_path / "out"
    assert template.read_text() == graph.replace("\t", "\n") + "---\n"
    path.write_text(template.read_text().replace("$<CONFIG>", "Shipping"), encoding="utf-8")
    template.unlink()
    (tmp_path / "catalog.json").write_text('{"Inputs":[],"Modules":[]}')
    subprocess.run([sys.executable, "-I", ENTRY, *PLUGIN], cwd=tmp_path, check=True)
    assert json.loads((tmp_path / "out/PluginBuild.json").read_text())["Identity"] == {
        "EngineBuild": "1.0", "Platform": "Win64", "Architecture": "AMD64",
        "Configuration": "Shipping", "RuntimeVariant": "DurinEditor", "ToolchainABI": "abi",
    }


def test_plan_preserves_empty_columns_lists_and_expressions(tmp_path):
    graph = GAME + "target\tCore\tSHARED_LIBRARY\t\tCore.dmodule\tA;B\t\t$<TARGET_FILE:Core>\tlib.dylib\t\t\n"
    (tmp_path / "data.tsv").write_bytes(graph.replace("\n", "\r\n").encode("utf-8-sig"))
    result = subprocess.run([sys.executable, "-I", ENTRY, *GAME_PLAN], cwd=tmp_path, capture_output=True, check=True)
    assert result.stderr == b""
    assert result.stdout == (
        PREAMBLE + "Demo\ncompat-file\tcook\nmodule\tCore\tEngine\tA;B\t\n"
        "product\tCore\tNativeLibrary\t$<TARGET_FILE:Core>\tBinaries/MacOS/lib.dylib\t\t\n"
    ).encode()


WRITER = Path(__file__).resolve().parents[5] / "CMake/BuildRecords.cmake"


@pytest.mark.skipif(not shutil.which("cmake"), reason="Requires CMake")
def test_cmake_writer_preserves_field_boundaries(tmp_path):
    script = tmp_path / "write.cmake"
    script.write_text(f"""
cmake_minimum_required(VERSION 3.24)
include("{WRITER.as_posix()}")
durin_tsv_record(row "" "A;B" "" "path with spaces" "$<TARGET_FILE:Core>" "")
file(WRITE "data.tsv" "${{row}}")
""", encoding="utf-8")
    subprocess.run(["cmake", "-P", script], cwd=tmp_path, check=True)
    assert (tmp_path / "data.tsv").read_text(encoding="utf-8") == "\tA;B\t\tpath with spaces\t$<TARGET_FILE:Core>\t\n"


@pytest.mark.skipif(not shutil.which("cmake"), reason="Requires CMake")
@pytest.mark.parametrize("fields,index", [
    (r'"a\tb" "value"', 1),
    (r'"target" "a\rb" ""', 2),
    (r'"target" "" "a\nb"', 3),
])
def test_cmake_writer_rejects_delimiters(tmp_path, fields, index):
    script = tmp_path / "write.cmake"
    script.write_text(f"""
cmake_minimum_required(VERSION 3.24)
include("{WRITER.as_posix()}")
durin_tsv_record(row {fields})
""", encoding="utf-8")
    result = subprocess.run(["cmake", "-P", script], cwd=tmp_path, capture_output=True, text=True)
    assert result.returncode != 0
    assert f"Invalid control character in TSV field {index}" in result.stderr
