
from dataclasses import replace
from datetime import datetime, timedelta, timezone
from pathlib import Path
from unittest import mock

import io
import pytest

from . import build_request_fixtures as fixtures
from durin_dev_tool import runtime_program
from durin_dev_tool.build import build_context, models, runtime
from durin_dev_tool.build.errors import BuildToolError
from durin_dev_tool.build.output import BuildOutput
from CrashTool import analysis, artifacts as crash, windows
from CrashTool.__main__ import main


def write_artifact(
    root: Path,
    *,
    timestamp: datetime,
    process_id: int = 42,
    runtime_variant: str = "DurinEditor",
    complete: bool = True,
) -> crash.CrashArtifact:
    stamp = timestamp.strftime(crash.TIMESTAMP_FORMAT)
    crash_id = f"{runtime_variant}-{stamp}-{process_id}"
    directory = root / crash_id
    directory.mkdir(parents=True)
    dump = directory / f"{crash_id}.dmp"
    dump.write_bytes(b"minidump")
    context = directory / f"{crash_id}-CrashContext-v1.txt"
    context.write_text(
        "\n".join(
            (
                "FormatVersion=1",
                "CompletionState=PendingMarker",
                f"CrashId={crash_id}",
                "ReasonCode=0xc0000005",
                "ReasonKind=UnhandledSEH",
                "ExceptionAddress=0x1234",
                f"ProcessId={process_id}",
                "FaultingThreadId=99",
                f"RuntimeVariant={runtime_variant}",
                "BuildConfiguration=Debug",
                "BuildIdentity=0.1.0-dev",
				"ExecutableImagePath=C:/Runtime/DurinEditor.exe",
                f"UtcTimestamp={stamp}",
				"ProcessUptimeMicroseconds=1000",
				"ActiveLogPath=C:/Runtime/Saved/Logs/Durin.log",
				"LastAcceptedLogSequence=7",
				"LastProcessedLogSequence=6",
                f"DumpPath={dump}",
                "DumpResult=Written",
				"DirectoryError=0",
				"ContextError=0",
				"DumpError=0",
				"AccessViolationOperation=Read",
				"AccessViolationAddress=0x1",
                "FutureOptionalKey=preserved-by-forward-parser",
            )
        ),
        encoding="utf-8",
    )
    if complete:
        (directory / "Complete.marker").write_text("CrashContextVersion=1\n", encoding="utf-8")
    values, diagnostic = crash.parse_crash_context(context)
    return crash.CrashArtifact(directory, context, dump, complete, values, diagnostic)


def test_formats_unsigned_native_status_and_known_name() -> None:
    assert crash.format_windows_status(-1073741819) == "0xC0000005 (EXCEPTION_ACCESS_VIOLATION)"
    assert crash.format_windows_status(0xE0000001) == "0xE0000001 (DURIN_STD_TERMINATE)"


def test_parser_accepts_unknown_keys_and_reports_malformed_required_data(tmp_path: Path) -> None:
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    assert artifact.diagnostic == ""
    assert "ProcessPhase" not in artifact.values
    assert artifact.values["FutureOptionalKey"] == "preserved-by-forward-parser"
    assert "BreadcrumbCount" not in artifact.values
    malformed = artifact.context_path.with_name("Malformed-CrashContext-v1.txt")
    malformed.write_text("FormatVersion=1\nnot-a-field\n", encoding="utf-8")
    _, diagnostic = crash.parse_crash_context(malformed)
    assert "missing required keys" in diagnostic
    assert "malformed" in diagnostic


def test_parser_accepts_legacy_lifecycle_fields(tmp_path: Path) -> None:
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    with artifact.context_path.open("a", encoding="utf-8") as context:
        context.write("\nProcessPhase=ObjectCollection\n")
        context.write("BreadcrumbCount=2\nBreadcrumb=1,FirstObjectCollection,99,100,8,0\n")
        context.write("Breadcrumb=2,SecondObjectCollection,99,101,8,0\n")
    values, diagnostic = crash.parse_crash_context(artifact.context_path)
    assert diagnostic == ""
    assert values["ProcessPhase"] == "ObjectCollection"


def test_discovery_matches_current_process_interval_and_rejects_stale_artifacts(tmp_path: Path) -> None:
    executable = tmp_path / "Runtime" / "DurinEditor.exe"
    executable.parent.mkdir(parents=True)
    executable.write_bytes(b"")
    now = datetime.now(timezone.utc)
    write_artifact(executable.parent / "Saved" / "Crashes", timestamp=now - timedelta(hours=1), process_id=42)
    current = write_artifact(executable.parent / "Crashes", timestamp=now, process_id=73, complete=False)

    found = crash.discover_current_crash(
        executable,
        "DurinEditor",
        73,
        now - timedelta(seconds=1),
        now + timedelta(seconds=1),
    )
    assert found is not None
    assert found.directory == current.directory
    assert not found.complete
    assert crash.discover_current_crash(
        executable,
        "DurinEditor",
        42,
        now - timedelta(seconds=1),
        now + timedelta(seconds=1),
    ) is None


def test_discovery_rejects_dump_path_outside_crash_directory(tmp_path: Path) -> None:
    executable = tmp_path / "含 空格" / "DurinEditor.exe"
    executable.parent.mkdir(parents=True)
    executable.write_bytes(b"")
    now = datetime.now(timezone.utc)
    artifact = write_artifact(executable.parent / "Crashes", timestamp=now)
    text = artifact.context_path.read_text(encoding="utf-8")
    artifact.context_path.write_text(text.replace(str(artifact.dump_path), str(tmp_path / "outside.dmp")), encoding="utf-8")
    found = crash.discover_current_crash(executable, "DurinEditor", 42, now, now)
    assert found is not None
    assert found.dump_path is None
    assert "escapes" in found.diagnostic


def test_missing_debugger_is_actionable_and_nonfatal(tmp_path: Path) -> None:
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    result = analysis.analyze_crash(artifact, tmp_path, log_directory=tmp_path / "logs",
                                    environment={"ProgramFiles(x86)": str(tmp_path / "missing")})
    assert result.log_path is None
    assert "Manual command" in result.diagnostic
    assert str(artifact.dump_path) in result.diagnostic


def test_fake_debugger_output_is_logged_bounded_and_mismatch_is_distinguished(tmp_path: Path) -> None:
    artifact = write_artifact(tmp_path / "crashes", timestamp=datetime.now(timezone.utc))
    cdb = tmp_path / "cdb.exe"
    cdb.write_bytes(b"fake")
    output = "EXCEPTION_CODE: c0000005\n" + "DurinEditor!Frame\n" * 100 + "PDB does not match image\n"
    completed = mock.Mock(returncode=0, stdout=output)
    with mock.patch.object(windows.subprocess, "run", return_value=completed) as debugger:
        result = analysis.analyze_crash(artifact, tmp_path, cdb=cdb, log_directory=tmp_path / "logs",
                                        environment={"_NT_SYMBOL_PATH": "external", "_NT_ALT_SYMBOL_PATH": "external"})
    assert debugger.call_args.kwargs["env"] == {}
    assert result.log_path is not None and result.log_path.read_text(encoding="utf-8") == output
    assert "mismatched PDBs" in result.diagnostic
    assert len(result.excerpt.splitlines()) <= 50


def test_summary_reports_thread_and_artifact_paths(tmp_path: Path) -> None:
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    summary = analysis.format_crash_summary(artifact)
    assert "EXCEPTION_ACCESS_VIOLATION" in summary
    assert "Phase:" not in summary
    assert "Faulting thread: 99" in summary
    assert str(artifact.context_path) in summary


def test_context_only_reads_a_copied_directory_without_debugging(tmp_path, capsys):
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    copied = artifact.directory.rename(tmp_path / "copied crash")
    with mock.patch.object(windows.subprocess, "run") as debugger:
        assert main([str(copied), "--context-only"]) == 0
    debugger.assert_not_called()
    report = capsys.readouterr().out
    assert "Faulting thread: 99" in report
    assert str(copied / artifact.dump_path.name) in report


def test_standalone_uses_original_runtime_symbols_for_context_file(tmp_path, capsys):
    artifact = write_artifact(tmp_path / "Saved" / "Crashes", timestamp=datetime.now(timezone.utc))
    with mock.patch("CrashTool.__main__.analyze_crash", return_value=analysis.CrashAnalysis(
        None, "frame", "analysis completed", exit_code=0,
    )) as analyze:
        assert main([str(artifact.context_path)]) == 0
    assert analyze.call_args.args == (artifact, tmp_path)
    assert "frame" in capsys.readouterr().out


@pytest.mark.parametrize("with_artifact", [True, False])
def test_run_only_reports_the_matching_artifacts(tmp_path, with_artifact):
    preset = fixtures.make_preset()
    request = fixtures.command_request(models.Action.RUN, options=fixtures.RunActionOptions())
    context = build_context.BuildContext(request, models.LocalConfig(), fixtures.make_profile(),
                                         {"debug": preset}, preset, "windows")
    output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
    now = datetime.now(timezone.utc)
    executable = tmp_path / "DurinEditor.exe"
    executable.touch()
    artifact = write_artifact(tmp_path / "Saved" / "Crashes", timestamp=now) if with_artifact else None
    failure = BuildToolError("failed", command=[str(executable)], exit_code=-1073741819,
                             process_id=42, started_at_utc=now, ended_at_utc=now,
                             log_path=tmp_path / "child.log", output_excerpt="last runtime line")
    with (mock.patch.object(runtime_program, "runtime_executable_path", return_value=executable),
          mock.patch.object(runtime_program, "run_command", side_effect=failure),
          mock.patch.object(windows, "discover_cdb") as discover,
          mock.patch.object(windows.subprocess, "run") as debugger,
          pytest.raises(BuildToolError, match="EXCEPTION_ACCESS_VIOLATION") as raised):
        runtime.run_application(context, output)
    discover.assert_not_called()
    debugger.assert_not_called()
    result = raised.value
    assert result.exit_code == failure.exit_code and result.log_path == failure.log_path
    assert "last runtime line" in result.output_excerpt
    if artifact is None:
        assert result.output_excerpt == failure.output_excerpt
        assert "CrashTool" not in result.recovery
        return
    assert str(artifact.context_path) in result.output_excerpt
    assert str(artifact.dump_path) in result.output_excerpt
    assert "Faulting thread" not in result.output_excerpt
    assert "Analysis" not in result.output_excerpt
    assert "Tools/CrashTool" in result.recovery


def test_apple_context_never_requires_a_minidump(tmp_path, capsys):
    artifact = write_artifact(tmp_path, timestamp=datetime.now(timezone.utc))
    context = artifact.context_path
    context.write_text(context.read_text().replace("UnhandledSEH", "POSIXSignal")
                       .replace(str(artifact.dump_path), "SystemDiagnosticReports"))
    with mock.patch.object(windows, "discover_cdb", side_effect=AssertionError):
        assert main([str(context), "--context-only"]) == 0
        assert main([str(context)]) == 1
    assert "incident report" in capsys.readouterr().out


def test_run_offers_delayed_apple_analysis_without_invoking_tools(tmp_path):
    preset = fixtures.make_preset()
    request = fixtures.command_request(models.Action.RUN, options=fixtures.RunActionOptions())
    profile = replace(fixtures.make_profile(), host="macos")
    context = build_context.BuildContext(request, models.LocalConfig(), profile, {"debug": preset}, preset, "macos")
    output = BuildOutput(color="never", stdout=io.StringIO(), stderr=io.StringIO())
    now = datetime.now(timezone.utc)
    artifact = write_artifact(tmp_path / "Crashes", timestamp=now)
    path = artifact.context_path
    path.write_text(path.read_text().replace("UnhandledSEH", "POSIXSignal")
                    .replace(str(artifact.dump_path), "SystemDiagnosticReports"))
    (tmp_path / "DurinEditor").touch()
    entry = tmp_path / "Editor.app/Contents/MacOS/DurinEditor"
    failure = BuildToolError("failed", command=[str(entry)], exit_code=-10,
                             process_id=42, started_at_utc=now, ended_at_utc=now)
    with (mock.patch.object(runtime_program, "runtime_executable_path", return_value=tmp_path / "DurinEditor"),
          mock.patch("durin_dev_tool.build.macos_bundle.prepare_editor_bundle", return_value=entry),
          mock.patch.object(runtime_program, "run_command", side_effect=failure),
          pytest.raises(BuildToolError) as raised):
        runtime.run_application(context, output)
    assert f'"{artifact.directory}" --wait 10' in raised.value.recovery
