from __future__ import annotations

import io
import json
import sys
from dataclasses import replace
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

import pytest

from durin_dev_tool import cook
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.errors import DevToolError

from .asset_tool_fixtures import run_asset_tool


@pytest.mark.parametrize("exit_code", [0, 1])
def test_native_report_excludes_diagnostics_on_both_exit_paths(tmp_path, exit_code):
    selection = SimpleNamespace(repository=SimpleNamespace(root=tmp_path),
                                paths=SimpleNamespace(state_directory=tmp_path))
    stderr = io.StringIO()
    child = (
        "import json, sys\n"
        "print('early diagnostic', file=sys.stderr, flush=True)\n"
        "print(json.dumps({'exit': int(sys.argv[1])}), flush=True)\n"
        "print('late diagnostic', file=sys.stderr)\n"
        "sys.exit(int(sys.argv[1]))"
    )
    report = cook.client.capture(
        selection, cook.client.ASSET_EXECUTABLE, ["-c", child, str(exit_code)],
        executable=Path(sys.executable), stderr=stderr, interruption_message="cancelled",
        report_on_failure=True,
    )
    assert json.loads(report) == {"exit": exit_code}
    assert stderr.getvalue().splitlines() == ["early diagnostic", "late diagnostic"]


@pytest.mark.parametrize("structured", [False, True])
def test_native_failure_preserves_report_or_startup_diagnostic(tmp_path, structured):
    log = tmp_path / "cook.log"
    text = '{"status":"failed"}' if structured else "Error: stale plugin build input"
    log.write_text(text, encoding="utf-8")
    stderr = io.StringIO()
    failure = BuildToolError("command failed", exit_code=1, log_path=log)
    with mock.patch.object(cook.client, "invoke_runtime_program", side_effect=failure):
        def capture():
            return cook.client.capture(None, cook.client.ASSET_EXECUTABLE, ["cook"], stderr=stderr,
                                       interruption_message="cancelled", report_on_failure=True)

        if structured:
            assert capture() == text
        else:
            with pytest.raises(BuildToolError):
                capture()
            assert text in stderr.getvalue()


def report(*, status: str = "succeeded", target: str = "win64") -> str:
    return json.dumps(
        {
            "schemaVersion": 2,
            "status": status,
            "code": status,
            "diagnostic": "done",
            "target": target,
            "profile": "game",
            "changedBytes": 12,
            "reusedBytes": 4,
            "peakRetainedBytes": 12,
            "reusedSourceProjections": 1,
            "wallTimeNanoseconds": 20,
            "commitTimeNanoseconds": 5,
            "rollbackTimeNanoseconds": 0,
            "packages": [
                {
                    "packagePath": "/Game/Root",
                    "serializer": "generic-package",
                    "status": "captured",
                    "stage": "capture",
                    "diagnostic": "captured",
                    "packageBytes": 12,
                    "segmentBytes": 0,
                }
            ],
        }
    )


def run_cook(response, *options):
    return run_asset_tool(["cook", "--output-dir", "Saved/Cooked", *options], response)


def test_explanation_survives_schema_validation_and_human_rendering() -> None:
    value = json.loads(report())
    value["explanation"] = {
        "package": "/Game/Mesh", "selection": "included", "policyRule": "",
        "chain": [{"package": "/Game/Root", "via": "Game.DefaultData"},
                  {"package": "/Game/Mesh", "via": "hard export #1 Mesh -> /Game/Mesh.Mesh"}],
        "reuseDecision": "build inputs changed", "changedInputs": ["changed owned-bulk /Game/Mesh"],
    }
    _, output = run_cook(json.dumps(value))
    for expected in ("Game.DefaultData", "Mesh -> /Game/Mesh.Mesh", "build inputs changed", "changed owned-bulk /Game/Mesh"):
        assert expected in output


@pytest.mark.parametrize("platform, explicit, expected", [
    ("Win64", None, "win64"), ("MacOS", None, "macos"),
    ("Win64", "macos", "macos"), ("Unsupported", "win64", "win64"),
    ("Unsupported", None, None),
])
def test_cook_target_selection(platform, explicit, expected, monkeypatch):
    repository = RepositoryContext.load()
    selection = cook.client.select_runtime(repository)
    selection = replace(selection, profile=replace(selection.profile, platform=platform))
    monkeypatch.setattr(cook.client, "select_runtime", lambda *args, **kwargs: selection)
    if expected is None:
        with pytest.raises(DevToolError, match="Cannot infer a Cook target"):
            run_cook(None)
        return
    options = ["--target", explicit] if explicit else []
    native, output = run_cook(report(target=expected), "--format", "json", *options)
    assert f"--target={expected}" in native
    assert "--profile=game" in native
    assert "--dry-run" not in native
    assert json.loads(output)["target"] == expected


def test_cook_preview_preserves_roots_receipt_and_explanation(tmp_path, monkeypatch):
    repository = RepositoryContext.load()
    project = tmp_path / 'Test.dproject'
    project.write_text('{}', encoding='utf-8')
    receipt = tmp_path / "TargetReceipt.json"
    args = [
        "cook", "--project", str(project), "--output-dir", "Saved/Cooked", "--target-receipt", str(receipt),
        "--root", "/Game/Root", "--root", "/Engine/Default", "--no-incremental",
        "--dry-run", "--explain-package", "/Game/Inspected",
    ]
    monkeypatch.setattr(RepositoryContext, "load", lambda *a, **kw: pytest.fail("repository rediscovered"))
    native, _ = run_asset_tool(args, report(), repository=repository)
    assert {f"--project={project}", "--json", "--no-incremental", "--dry-run", "--explain-package=/Game/Inspected",
            f"--target-receipt={receipt}", f"--output={repository.root / 'Saved/Cooked'}"} <= set(native)
    assert [arg for arg in native if arg.startswith("--root=")] == ["--root=/Game/Root", "--root=/Engine/Default"]


def test_omitted_package_report_is_successful_and_distinct_from_failure() -> None:
    value = json.loads(report())
    value["packages"][0].update(status="omitted", packageBytes=0, segmentBytes=0)
    _, output = run_cook(json.dumps(value))
    assert "1 omitted" in output
    assert "failed" not in output


@pytest.mark.parametrize("status", ["ddc-hit", "failed", "cancelled"])
def test_cook_rejects_non_package_outcomes(status: str) -> None:
    value = json.loads(report())
    value["packages"][0]["status"] = status
    with pytest.raises(DevToolError):
        run_cook(json.dumps(value))


def test_cook_rejects_duplicate_package_code() -> None:
    value = json.loads(report())
    value["packages"][0]["code"] = "captured"
    with pytest.raises(DevToolError):
        run_cook(json.dumps(value))


def test_cook_rejects_malformed_or_nondeterministic_reports() -> None:
    with pytest.raises(DevToolError, match="malformed JSON"):
        run_cook("not-json")
    value = json.loads(report())
    value["packages"] = [
        {**value["packages"][0], "packagePath": "/Game/Z"},
        {**value["packages"][0], "packagePath": "/Game/A"},
    ]
    with pytest.raises(DevToolError, match="not deterministic"):
        run_cook(json.dumps(value))


@pytest.mark.parametrize("configuration, options", [
    ("Debug", []), ("Release", []), ("Release", ["--content-only"]),
])
def test_target_configuration_needs_no_game_product(configuration, options):
    native, _ = run_cook(report(), "--configuration", configuration, *options)
    assert f"--configuration={configuration}" in native
    assert not any(arg.startswith(("--backend-metadata=", "--allowed-preset=", "--target-receipt=")) for arg in native)


@pytest.mark.parametrize("options", [[], ["--configuration", "Release", "--target-receipt", "TargetReceipt.json"]])
def test_content_only_requires_configuration_without_receipt(options):
    with pytest.raises(DevToolError, match="--content-only"):
        run_cook(None, "--content-only", *options)
