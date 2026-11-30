from __future__ import annotations

import io
import json
from dataclasses import replace
from pathlib import Path
from unittest import mock

import pytest

from durin_dev_tool import cook
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.context import RepositoryContext
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.registry import CommandRegistry


REPOSITORY_ROOT = Path(__file__).resolve().parents[3]
REPOSITORY = RepositoryContext.load(REPOSITORY_ROOT)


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
            "peakCapturedBytes": 12,
            "rangeReadCount": 0,
            "wallTimeNanoseconds": 20,
            "commitTimeNanoseconds": 5,
            "rollbackTimeNanoseconds": 0,
            "packages": [
                {
                    "packagePath": "/Game/Root",
                    "serializer": "generic-package",
                    "status": "captured",
                    "stage": "capture",
                    "code": "captured",
                    "diagnostic": "captured",
                    "packageBytes": 12,
                    "segmentBytes": 0,
                }
            ],
        }
    )


def test_cook_command_grammar_is_top_level_and_explicit() -> None:
    _, namespace = CommandRegistry().parse(
        [
            "cook",
            "--output-dir",
            "Saved/Cooked",
            "--target",
            "win64",
            "--root",
            "/Game/Root",
            "--root",
            "/Engine/Default",
            "--no-incremental",
            "--dry-run",
            "--format", "json",
        ]
    )
    assert namespace.roots == ["/Game/Root", "/Engine/Default"]
    assert namespace.no_incremental
    assert namespace.dry_run
    assert namespace.output_format == "json"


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


def test_macos_cook_target_is_selected_and_reported() -> None:
    _, namespace = CommandRegistry().parse(
        ["cook", "--output-dir", "Saved/MacCook", "--target", "macos"]
    )
    assert namespace.target == "macos"
    assert cook._read_report(report(target="macos"))["target"] == "macos"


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
    selection = cook.select_runtime(REPOSITORY)
    selection = replace(selection, repository=repository, profile=replace(selection.profile, platform=platform))
    runner = mock.Mock(return_value=report(target=expected or "win64"))
    resolver = mock.Mock(return_value=tmp_path / "DurinAssetTool")
    with mock.patch.object(cook, "select_runtime", return_value=selection):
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


def test_cook_rejects_removed_target_profile_option() -> None:
    with pytest.raises(DevToolError):
        CommandRegistry().parse(["cook", "--output-dir", "Build/Cook", "--target-profile", "game"])


def test_omitted_package_report_is_successful_and_distinct_from_failure() -> None:
    value = json.loads(report())
    value["packages"][0].update(status="omitted", code="omitted", packageBytes=0, segmentBytes=0)
    decoded = cook._read_report(json.dumps(value))
    output = io.StringIO()
    cook._render_human(decoded, output)
    assert "1 omitted" in output.getvalue()
    assert "0 failed" in output.getvalue()


@pytest.mark.parametrize("status", ["ddc-hit", "rebuilt", "reused-output", "unsupported"])
def test_retired_v2_package_statuses_remain_readable(status: str) -> None:
    value = json.loads(report())
    value["packages"][0].update(status=status, code=status)
    assert cook._read_report(json.dumps(value))["packages"][0]["status"] == status


def test_cook_maps_stable_native_contract_and_renders_json(tmp_path: Path) -> None:
    executable = tmp_path / "DurinAssetTool.exe"
    executable.touch()
    project = tmp_path / "Test.dproject"
    project.write_text("{}", encoding="utf-8")
    namespace = type(
        "Namespace",
        (),
        {
            "profile": "",
            "preset": "",
            "project_path": project,
            "output_path": Path("Saved/Cooked"),
            "target": "win64",
            "roots": ["/Game/Root", "/Engine/Default"],
            "no_incremental": True,
            "dry_run": True,
            "output_format": "json",
            "target_receipt": tmp_path / "TargetReceipt.json",
        },
    )()
    calls: list[list[str]] = []

    def command_runner(arguments: list[str], **_kwargs: object) -> str:
        calls.append(arguments)
        return report()

    output = io.StringIO()
    repository = REPOSITORY.at_root(tmp_path)
    selection = replace(cook.select_runtime(REPOSITORY), repository=repository)
    with mock.patch.object(
        RepositoryContext,
        "load",
        side_effect=AssertionError("repository context was rediscovered"),
    ), mock.patch.object(cook, "select_runtime", return_value=selection) as select:
        assert cook.run(
            namespace,
            repository_root=tmp_path,
            repository_context=repository,
            stdout=output,
            stderr=io.StringIO(),
            executable_resolver=lambda *_args: executable,
            command_runner=command_runner,
        ) == 0
    select.assert_called_once_with(repository, profile_name="", preset_name="")
    assert calls == [
        [
            str(executable),
            "cook",
            f"--project={project}",
            f"--output={(tmp_path / 'Saved/Cooked').resolve()}",
            "--target=win64",
            "--profile=game",
            f"--target-receipt={tmp_path / 'TargetReceipt.json'}",
            "--json",
            "--root=/Game/Root",
            "--root=/Engine/Default",
            "--no-incremental",
            "--dry-run",
        ]
    ]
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


def test_failed_cook_reads_complete_report_from_process_log(tmp_path: Path) -> None:
    project = tmp_path / "Test.dproject"
    project.write_text("{}", encoding="utf-8")
    log = tmp_path / "cook.log"
    log.write_text(report(status="failed", target="macos"), encoding="utf-8")
    _, namespace = CommandRegistry().parse(
        ["cook", "--project", str(project), "--output-dir", str(tmp_path / "Cook"),
         "--target", "macos", "--format", "json"]
    )
    namespace.target_receipt = tmp_path / "TargetReceipt.json"
    repository = REPOSITORY.at_root(tmp_path)
    selection = replace(cook.select_runtime(REPOSITORY), repository=repository)
    output = io.StringIO()
    with mock.patch.object(cook, "select_runtime", return_value=selection), \
            mock.patch.object(cook, "invoke_runtime_program",
                side_effect=BuildToolError("Cook failed", exit_code=1,
                    output_excerpt="{\n  partial", log_path=log)):
        assert cook.run(namespace, repository_root=tmp_path,
            repository_context=repository, stdout=output, stderr=io.StringIO(),
            executable_resolver=lambda *_args: tmp_path / "DurinAssetTool") == 1
    assert json.loads(output.getvalue())["target"] == "macos"


def test_cook_rejects_retired_contributor_report_without_compatibility_fallback():
    retired = json.loads(report())
    retired["schemaVersion"] = 1
    for package in retired["packages"]:
        package["contributor"] = package.pop("serializer")
    with pytest.raises(DevToolError):
        cook._read_report(json.dumps(retired))


@pytest.mark.parametrize("configuration", ["Debug", "Release"])
def test_target_game_configuration_is_independent_of_host(configuration):
    _, namespace = CommandRegistry().parse(["cook", "--project", "Sandbox/Sandbox.dproject", "--output-dir", "Build/TestCook", "--configuration", configuration, "--format", "json"])
    runner=mock.Mock(return_value=report())
    output=io.StringIO()
    assert cook.run(namespace, repository_root=REPOSITORY_ROOT, repository_context=REPOSITORY,
        stdout=output, stderr=io.StringIO(), command_runner=runner,
        executable_resolver=lambda *_:REPOSITORY_ROOT/'tool.exe')==0
    arguments=runner.call_args.args[0]
    assert any('TargetReceipts' in arg and '/Sandbox/' in arg.replace('\\','/') and configuration in arg for arg in arguments if arg.startswith('--target-receipt='))
