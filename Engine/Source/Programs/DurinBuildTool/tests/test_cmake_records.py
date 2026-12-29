"""Malformed CMake inputs must fail through the public DBT diagnostic path."""
import json
import shutil
import subprocess

import pytest

from build_probe import ROOT


IDENTITY = "1.0\tMacOS\tarm64\tDebug\tDurinGame\tabi"
GAME = IDENTITY + "\tDemo\tclang\t\n"
PREAMBLE = IDENTITY.replace("\t", "\n") + "\n"
REGISTRY = ["native-test-registry", "--records", "data.tsv", "--output", "out", "--source-dir", ".", "--binary-dir", "."]
PLUGIN_PLAN = ["plugin-inventory-inputs", "--graph", "data.tsv", "--output", "inventory.tsv"]
PLUGIN = ["plugin-inventory", "--inputs", "data.tsv", "--catalog", "catalog.json", "--output", "out"]
GAME_PLAN = ["game-receipt-inputs", "--graph", "data.tsv"]
GAME_PUBLISH = ["target-receipt", "--inputs", "data.tsv", "--workspace", ".", "--artifacts", ".",
                "--project", "Demo.dproject", "--catalog", "catalog.json", "--output", "out"]
EXPORT = ["export-component-inputs", "--graph", "data.tsv", "--platform", "Win64", "--cmake", "cmake", "--output", "out"]


@pytest.mark.parametrize("command,content,line,reason", [
    (REGISTRY, "target\tX\tordinary\tcore\t\t\t\t\t.\t\t\n", 1, "expected 11 fields"),
    (REGISTRY, "inventory\t.\t\nbogus\tvalue\n", 2, "Unexpected native-test record"),
    (EXPORT, "EXECUTABLE\t\tFALSE\ttool\tdlls\nSHARED_LIBRARY\t\tTRUE\tlib\n", 2, "expected 5 fields"),
    (PLUGIN, "1.0\nWin64\n---\n", 4, "incomplete header"),
    (PLUGIN_PLAN, IDENTITY.replace("Debug", "Profile"), 1, "Configuration"),
    (PLUGIN_PLAN, IDENTITY + "\nmodule\tSurface\tWater\tSurface\ntarget\tSurface\tSTATIC_LIBRARY\tunused\n",
     2, "Plugin module Surface has no native binary"),
    (PLUGIN, PREAMBLE.replace("DurinGame", "Other") + "---\n", 5, "RuntimeVariant"),
    (GAME_PLAN, GAME.replace("Debug", "Shipping"), 1, "Configuration"),
    (GAME_PLAN, GAME.replace("DurinGame", "DurinEditor"), 1, "RuntimeVariant"),
    (GAME_PUBLISH, PREAMBLE.replace("MacOS", "Win64") + "Demo\n", 3, "Architecture"),
    (GAME_PUBLISH, PREAMBLE.replace("Debug", "$<CONFIG>") + "Demo\n", 4, "Configuration"),
    (PLUGIN, PREAMBLE, 7, "Missing '---'"),
    (PLUGIN, PREAMBLE + "X\tEngine\tY\n---\nX\tx.dll\n", 7, "missing binary Y"),
    (PLUGIN, PREAMBLE + "---\nX\tx.dll\nY\ty.dll\n", 9, "Missing plugin binary file"),
    (GAME_PLAN, GAME + "file\tDemo\tsrc\t../outside\tLicense\tBSD\tvendor\n", 2, "Invalid deployment destination"),
    (GAME_PUBLISH, PREAMBLE + "Demo\nmodule\tCore\tEngine\t\t\nfile\tCore\tsrc\tData//file\tRuntimeData\t\t\n",
     9, "Invalid deployment destination"),
    (GAME_PUBLISH, PREAMBLE + "Demo\ninput\tfile.cpp\n", 8, "Unknown build input record"),
    (GAME_PUBLISH, PREAMBLE + "Demo\nproduct\tUnknown\tNativeLibrary\tlib\tLib/lib\t\t\n", 8, "Unknown module"),
])
def test_bad_records_report_location_before_publication(tmp_path, dbt, command, content, line, reason):
    (tmp_path / "data.tsv").write_text(content, encoding="utf-8")
    (tmp_path / "x.dll").write_bytes(b"binary")
    inventory = tmp_path / "inventory.tsv"
    if command == PLUGIN_PLAN:
        inventory.write_text("previous")
    error = dbt(*command, expected=1)
    assert f"data.tsv:{line}:" in error
    assert reason in error
    assert not (tmp_path / "out").exists()
    if command == PLUGIN_PLAN:
        assert inventory.read_text() == "previous"


def test_plugin_identity_preserves_editor_shipping_and_raw_architecture(tmp_path, dbt):
    graph = "1.0\tWin64\tAMD64\t$<CONFIG>\tDurinEditor\tabi\n"
    path = tmp_path / "data.tsv"
    path.write_text(graph, encoding="utf-8")
    dbt(*PLUGIN_PLAN)
    template = (tmp_path / "inventory.tsv").read_text(encoding="utf-8")
    path.write_text(template.replace("$<CONFIG>", "Shipping"), encoding="utf-8")
    (tmp_path / "catalog.json").write_text('{"Inputs":[],"Modules":[]}')
    dbt(*PLUGIN)
    assert json.loads((tmp_path / "out/PluginBuild.json").read_text())["Identity"] == {
        "EngineBuild": "1.0", "Platform": "Win64", "Architecture": "AMD64",
        "Configuration": "Shipping", "RuntimeVariant": "DurinEditor", "ToolchainABI": "abi",
    }


def test_plan_preserves_empty_columns_lists_and_expressions(tmp_path, dbt):
    graph = GAME + "target\tCore\tSHARED_LIBRARY\t\tCore.dmodule\tA;B\t\t$<TARGET_FILE:Core>\tlib.dylib\t\t\n"
    (tmp_path / "data.tsv").write_bytes(graph.replace("\n", "\r\n").encode("utf-8-sig"))
    assert dbt(*GAME_PLAN) == (
        PREAMBLE + "Demo\nmodule\tCore\tEngine\tA;B\t\n"
        "product\tCore\tNativeLibrary\t$<TARGET_FILE:Core>\tBinaries/MacOS/lib.dylib\t\t\n"
    )


requires_cmake = pytest.mark.skipif(not shutil.which("cmake"), reason="Requires CMake")


def write_record(tmp_path, fields):
    script = tmp_path / "write.cmake"
    script.write_text(f"""
cmake_minimum_required(VERSION 3.24)
include("{ROOT.as_posix()}/CMake/BuildRecords.cmake")
durin_tsv_record(row {fields})
file(WRITE "data.tsv" "${{row}}")
""", encoding="utf-8")
    return subprocess.run(["cmake", "-P", script], cwd=tmp_path, capture_output=True, text=True)


@requires_cmake
def test_cmake_writer_preserves_field_boundaries(tmp_path):
    result = write_record(tmp_path, '"" "A;B" "" "path with spaces" "$<TARGET_FILE:Core>" ""')
    result.check_returncode()
    assert (tmp_path / "data.tsv").read_text(encoding="utf-8") == "\tA;B\t\tpath with spaces\t$<TARGET_FILE:Core>\t\n"


@requires_cmake
@pytest.mark.parametrize("delimiter", [r"\t", r"\r", r"\n"])
def test_cmake_writer_rejects_delimiters(tmp_path, delimiter):
    result = write_record(tmp_path, f'"target" "a{delimiter}b"')
    assert result.returncode != 0
    assert "field 2" in result.stderr
