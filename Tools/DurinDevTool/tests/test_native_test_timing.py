import io
import json
from pathlib import Path

import pytest

from durin_dev_tool.build.native_test_timing import native_test_report
from durin_dev_tool.build.output import BuildOutput


def test_no_report_does_not_modify_environment():
    env = {"GTEST_FILTER": "Suite.*"}
    with native_test_report(None, env, BuildOutput(color="never")) as active:
        assert active is env
    assert env == {"GTEST_FILTER": "Suite.*"}


def test_parallel_processes_preserve_iterations_and_xml(tmp_path):
    report = tmp_path / "custom.xml"
    report.write_text("<testsuite/>")
    stream = io.StringIO()
    env = {"GTEST_SHUFFLE": "1"}
    with native_test_report(report, env, BuildOutput(color="never", stdout=stream)) as active:
        assert active["GTEST_SHUFFLE"] == "1"
        directory = Path(active["DURIN_TEST_TIMING_DIRECTORY"])
        (directory / "a.tsv").write_text(
            "Mesh\nstart\tSuite.Draw\npassed\t1200\tInit\t2\t500\tExit\t2\t300\n"
            "start\tSuite.Draw\nfailed\t2000\tInit\t1\t800\n")
        (directory / "b.tsv").write_text("Other\nstart\tSuite.Draw\nskipped\t4\nsuite\tSuite\tInit\t1\t120\n")
    assert not directory.exists()
    assert env == {"GTEST_SHUFFLE": "1"}
    assert report.read_text() == "<testsuite/>"
    result = json.loads((tmp_path / "custom.xml.timings.json").read_text())
    assert result["suites"] == [
        {"target": "Other", "suite": "Suite", "phases": {"Init": {"calls": 1, "us": 120}}}]
    assert result["phases"] == {"Init": {"calls": 4, "us": 1420}, "Exit": {"calls": 2, "us": 300}}
    assert [(case["target"], case["status"], case["other_us"]) for case in result["cases"]] == [
        ("Mesh", "failed", 1200), ("Mesh", "passed", 400), ("Other", "skipped", 4)]
    assert "2.000 ms" in stream.getvalue()


def test_interrupted_run_retains_active_case_and_original_exception(tmp_path):
    stream = io.StringIO()
    output = BuildOutput(color="never", stdout=stream, stderr=stream)
    report = tmp_path / "batch.xml"
    with pytest.raises(RuntimeError, match="original failure"):
        with native_test_report(report, {}, output) as env:
            directory = Path(env["DURIN_TEST_TIMING_DIRECTORY"])
            (directory / "a.tsv").write_bytes(b"GPU\nstart\tSuite.First\npassed\t30\nstart\tSuite.Lost\nfail")
            (directory / "b.tsv").write_text("Other\nmalformed\n")
            raise RuntimeError("original failure")
    result = json.loads((tmp_path / "batch.xml.timings.json").read_text())
    assert [case["status"] for case in result["cases"]] == ["passed", "incomplete"]
    assert "us" not in result["cases"][1]
    assert "Unfinished native test: GPU Suite.Lost" in stream.getvalue()
    assert "Could not read" in stream.getvalue()


def test_report_replacement_does_not_reuse_prior_events(tmp_path):
    report = tmp_path / "batch.xml"
    output = BuildOutput(color="never")
    with native_test_report(report, {}, output) as env:
        directory = Path(env["DURIN_TEST_TIMING_DIRECTORY"])
        (directory / "a.tsv").write_text("Old\nstart\tSuite.Gone\npassed\t5\n")
    with native_test_report(report, {}, output) as env:
        assert Path(env["DURIN_TEST_TIMING_DIRECTORY"]) != directory
    assert json.loads((tmp_path / "batch.xml.timings.json").read_text())["cases"] == []
