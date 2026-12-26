"""Dispatch offline analysis by captured artifact, independent of the current host."""
from __future__ import annotations

from pathlib import Path
from typing import Mapping

from .artifacts import CrashArtifact, artifact_paths, format_windows_status
from .incident import find_incident
from .macos import analyze_incident
from .report import CrashAnalysis
from .windows import analyze_minidump


def analyze_crash(
    artifact: CrashArtifact,
    binary_directory: Path,
    *,
    report: Path | None = None,
    wait: float = 0,
    cdb: Path | None = None,
    environment: Mapping[str, str] | None = None,
    timeout_seconds: int = 120,
    log_directory: Path,
) -> CrashAnalysis:
    if artifact.values.get("ReasonKind") == "POSIXSignal":
        try:
            incident = find_incident(artifact, report, wait)
            return analyze_incident(artifact, incident, binary_directory, log_directory, timeout_seconds)
        except (ValueError, OSError) as error:
            return CrashAnalysis(None, "", f"Apple incident report analysis failed: {error}")
    return analyze_minidump(artifact, binary_directory, cdb=cdb, environment=environment,
                            timeout_seconds=timeout_seconds, log_directory=log_directory)


def format_crash_summary(artifact: CrashArtifact, analysis: CrashAnalysis | None = None) -> str:
    values = artifact.values
    reason = values.get("ReasonCode", "Unavailable")
    if values.get("ReasonKind") != "POSIXSignal":
        try:
            reason = format_windows_status(int(reason, 0))
        except ValueError:
            pass
    thread = analysis.faulting_thread if analysis else None
    lines = [
        artifact_paths(artifact),
        f"  Reason: {values.get('ReasonKind', 'Unknown')} {reason}",
        f"  Faulting thread: {thread if thread is not None else values.get('FaultingThreadId', 'Unavailable')}",
    ]
    if artifact.diagnostic:
        lines.append(f"  Context diagnostic: {artifact.diagnostic}")
    if analysis is not None:
        lines.append(f"  Analysis: {analysis.diagnostic}")
        if analysis.log_path is not None:
            lines.append(f"  Analysis log: {analysis.log_path}")
        if analysis.excerpt:
            lines.extend(("  Analysis excerpt:", analysis.excerpt))
    return "\n".join(lines)
