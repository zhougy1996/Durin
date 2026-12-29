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
from durin_dev_tool.registry import CommandRegistry


REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
REPOSITORY = RepositoryContext.load(REPOSITORY_ROOT)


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


def test_explanation_survives_schema_validation_and_human_rendering() -> None:
    value = json.loads(report())
    value["explanation"] = {
        "package": "/Game/Mesh", "selection": "included", "policyRule": "",
        "chain": [{"package": "/Game/Root", "via": "Game.DefaultData"},
                  {"package": "/Game/Mesh", "via": "hard export #1 Mesh -> /Game/Mesh.Mesh"}],
        "reuseDecision": "build inputs changed", "changedInputs": ["changed owned-bulk /Game/Mesh"],
    }
    output = io.StringIO()
    cook._render_human(cook._read_report(json.dumps(value)), output)
    for expected in ("Game.DefaultData", "Mesh -> /Game/Mesh.Mesh", "build inputs changed", "changed owned-bulk /Game/Mesh"):
        assert expected in output.getvalue()


@pytest.mark.parametrize(
    "platform, explicit_target, expected",
    [("Win64", None, "win64"), ("MacOS", None, "macos"),
     ("Win64", "macos", "macos"), ("Unsupported", "win64", "win64"),
     ("Unsupported", None, None)],
)
@pytest.mark.parametrize("dry_run", [False, True])
def test_cook_defaults_use_selected_profile_and_forward_game(
    tmp_path: Path, platform: str, explicit_target: str | None, expected: str | None, dry_run: bool,
) -> None:
    project = tmp_path / "Test.dproject"
    project.write_text("{}", encoding="utf-8")
    arguments = ["cook", "--project", str(project), "--output-dir", "Build/Cook", "--format", "json"]
    if dry_run:
        arguments.extend(["--dry-run", "--explain-package", "/Game/Inspected"])
    if explicit_target:
        arguments.extend(["--target", explicit_target])
    _, namespace = CommandRegistry().parse(arguments)
    namespace.target_receipt = tmp_path / "TargetReceipt.json"
    repository = REPOSITORY.at_root(tmp_path)
    selection = cook.client.select_runtime(REPOSITORY)
    selection = replace(selection, repository=repository, profile=replace(selection.profile, platform=platform))
    runner = mock.Mock(return_value=report(target=expected or "win64"))
    resolver = mock.Mock(return_value=tmp_path / "DurinAssetTool")
    with mock.patch.object(cook.client, "select_runtime", return_value=selection):
        keywords = dict(repository_root=tmp_path, repository_context=repository,
                        stdout=io.StringIO(), stderr=io.StringIO(),
                        command_runner=runner, executable_resolver=resolver)
        if expected is None:
            with pytest.raises(DevToolError, match="Cannot infer a Cook target"):
                cook.run(namespace, **keywords)
            runner.assert_not_called()
            resolver.assert_not_called()
        else:
            assert cook.run(namespace, **keywords) == 0
            forwarded = runner.call_args.args[0]
            assert f"--target={expected}" in forwarded
            assert "--profile=game" in forwarded
            assert ("--dry-run" in forwarded) == dry_run
            assert ("--explain-package=/Game/Inspected" in forwarded) == dry_run
            assert "--root=/Game/Inspected" not in forwarded


def test_omitted_package_report_is_successful_and_distinct_from_failure() -> None:
    value = json.loads(report())
    value["packages"][0].update(status="omitted", packageBytes=0, segmentBytes=0)
    decoded = cook._read_report(json.dumps(value))
    output = io.StringIO()
    cook._render_human(decoded, output)
    assert "1 omitted" in output.getvalue()
    assert "failed" not in output.getvalue()


@pytest.mark.parametrize("status", ["ddc-hit", "failed", "cancelled"])
def test_cook_rejects_non_package_outcomes(status: str) -> None:
    value = json.loads(report())
    value["packages"][0]["status"] = status
    with pytest.raises(DevToolError):
        cook._read_report(json.dumps(value))


def test_cook_rejects_duplicate_package_code() -> None:
    value = json.loads(report())
    value["packages"][0]["code"] = "captured"
    with pytest.raises(DevToolError):
        cook._read_report(json.dumps(value))


def test_cook_maps_stable_native_contract_and_renders_json(tmp_path: Path) -> None:
    executable = tmp_path / "DurinAssetTool.exe"
    executable.touch()
    project = tmp_path / "Test.dproject"
    project.write_text("{}", encoding="utf-8")
    _, namespace = CommandRegistry().parse([
        "cook", "--project", str(project), "--output-dir", "Saved/Cooked",
        "--target", "win64", "--target-receipt", str(tmp_path / "TargetReceipt.json"),
        "--root", "/Game/Root", "--root", "/Engine/Default",
        "--no-incremental", "--dry-run", "--format", "json",
    ])
    runner = mock.Mock(return_value=report())
    output = io.StringIO()
    repository = REPOSITORY.at_root(tmp_path)
    selection = replace(cook.client.select_runtime(REPOSITORY), repository=repository)
    with mock.patch.object(cook.client, "select_runtime", return_value=selection):
        assert cook.run(
            namespace,
            repository_root=tmp_path,
            repository_context=repository,
            stdout=output,
            stderr=io.StringIO(),
            executable_resolver=lambda *_args: executable,
            command_runner=runner,
        ) == 0
    arguments = runner.call_args.args[0]
    assert arguments[:2] == [str(executable), "cook"]
    assert [arg for arg in arguments if arg.startswith("--root=")] == [
        "--root=/Game/Root", "--root=/Engine/Default",
    ]
    assert {
        f"--project={project}", f"--output={(tmp_path / 'Saved/Cooked').resolve()}",
        f"--target-receipt={tmp_path / 'TargetReceipt.json'}",
        "--target=win64", "--profile=game", "--json", "--no-incremental", "--dry-run",
    } <= set(arguments)
    assert json.loads(output.getvalue())["schemaVersion"] == 2


def test_cook_rejects_malformed_or_nondeterministic_reports() -> None:
    with pytest.raises(DevToolError, match="malformed JSON"):
        cook._read_report("not-json")
    value = json.loads(report())
    value["packages"] = [
        {**value["packages"][0], "packagePath": "/Game/Z"},
        {**value["packages"][0], "packagePath": "/Game/A"},
    ]
    with pytest.raises(DevToolError, match="not deterministic"):
        cook._read_report(json.dumps(value))


@pytest.mark.parametrize("configuration", ["Debug", "Release"])
def test_target_game_configuration_is_independent_of_host(configuration):
    _, namespace = CommandRegistry().parse(["cook", "--project", "Sandbox/Sandbox.dproject", "--output-dir", "Build/TestCook", "--configuration", configuration, "--format", "json"])
    runner=mock.Mock(return_value=report())
    output=io.StringIO()
    assert cook.run(namespace, repository_root=REPOSITORY_ROOT, repository_context=REPOSITORY,
        stdout=output, stderr=io.StringIO(), command_runner=runner,
        executable_resolver=lambda *_:REPOSITORY_ROOT/'tool.exe')==0
    arguments=runner.call_args.args[0]
    assert f"--configuration={configuration}" in arguments
    assert not any(arg.startswith(("--backend-metadata=", "--allowed-preset=", "--target-receipt=")) for arg in arguments)


def test_content_only_cook_needs_no_game_product():
    _, namespace = CommandRegistry().parse([
        "cook", "--output-dir", "Build/TestCook", "--content-only", "--configuration", "Release",
    ])
    runner = mock.Mock(return_value=report())

    def run():
        return cook.run(namespace, repository_root=REPOSITORY_ROOT, repository_context=REPOSITORY,
                        stdout=io.StringIO(), stderr=io.StringIO(), command_runner=runner,
                        executable_resolver=lambda *_: REPOSITORY_ROOT / "tool.exe")

    assert run() == 0
    arguments = runner.call_args.args[0]
    assert "--configuration=Release" in arguments
    assert not any(arg.startswith(("--allowed-preset=", "--backend-metadata=", "--target-receipt=")) for arg in arguments)
    namespace.target_receipt = Path("TargetReceipt.json")
    with pytest.raises(DevToolError, match="--content-only"):
        run()
    namespace.target_receipt = None
    namespace.configuration = None
    with pytest.raises(DevToolError, match="--configuration"):
        run()
    runner.assert_called_once()
