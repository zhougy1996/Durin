"""Dispatch offline analysis by captured artifact, independent of the current host."""
from __future__ import annotations

from pathlib import Path
from typing import Mapping

from .artifacts import CrashArtifact, artifact_paths, format_windows_status
from .incident import find_incident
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
        except (ValueError, OSError) as error:
            return CrashAnalysis(None, "", f"Apple incident report unavailable: {error}")
        thread = incident["threads"][incident["faultingThread"]]
        return CrashAnalysis(None, "", f"Matched Apple incident report, thread {thread.get('id')}", exit_code=0)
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
    lines = [
        artifact_paths(artifact),
        f"  Reason: {values.get('ReasonKind', 'Unknown')} {reason}",
        f"  Faulting thread: {values.get('FaultingThreadId', 'Unavailable')}",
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
