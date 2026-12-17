"""Explicit offline minidump analysis with local Windows SDK symbols."""

from __future__ import annotations

import os
import re
import subprocess
from dataclasses import dataclass
from datetime import datetime
from pathlib import Path
from typing import Mapping

from .artifacts import CrashArtifact, artifact_paths, format_windows_status


@dataclass(frozen=True)
class CrashAnalysis:
    log_path: Path | None
    excerpt: str
    diagnostic: str
    command: tuple[str, ...] = ()
    exit_code: int = 1


def discover_cdb(environment: Mapping[str, str] | None = None) -> Path | None:
    environment = os.environ if environment is None else environment
    explicit = environment.get("DURIN_CDB_PATH", "")
    if explicit:
        candidate = Path(explicit)
        return candidate if candidate.is_file() else None
    program_files_x86 = environment.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    debugger_root = Path(program_files_x86) / "Windows Kits" / "10" / "Debuggers" / "x64"
    candidate = debugger_root / "cdb.exe"
    return candidate if candidate.is_file() else None


def manual_cdb_command(cdb: Path | str, artifact: CrashArtifact, binary_directory: Path) -> tuple[str, ...]:
    return (
        str(cdb),
        "-z",
        str(artifact.dump_path),
        "-y",
        str(binary_directory),
        "-c",
        ".lines -e; .ecxr; .exr -1; ln @rip; kpn 40; !analyze -v; q",
    )


def _bounded_debugger_excerpt(text: str, maximum_lines: int = 50, maximum_characters: int = 12000) -> str:
    lines = [line.rstrip() for line in text.splitlines() if line.strip()]
    interesting = [line for line in lines if any(token in line.lower() for token in (
        "exception_code", "exceptionaddress", "durin", "!analyze", "stack_text", "warning", "error"))]
    selected = interesting[:maximum_lines] if interesting else lines[-maximum_lines:]
    excerpt = "\n".join(selected)
    return excerpt[:maximum_characters]


def analyze_crash(
    artifact: CrashArtifact,
    binary_directory: Path,
    *,
    cdb: Path | None = None,
    environment: Mapping[str, str] | None = None,
    timeout_seconds: int = 120,
    log_directory: Path,
) -> CrashAnalysis:
    if artifact.dump_path is None or not artifact.dump_path.is_file():
        return CrashAnalysis(None, "", "Minidump is missing; context remains available.")
    environment = dict(os.environ if environment is None else environment)
    cdb = cdb or discover_cdb(environment)
    command = manual_cdb_command(cdb or "cdb.exe", artifact, binary_directory)
    if cdb is None:
        return CrashAnalysis(None, "", "CDB was not found. Manual command: " + subprocess.list2cmdline(command), command)
    # Ignore ambient symbol server settings for offline analysis.
    for key in ("_NT_SYMBOL_PATH", "_NT_ALT_SYMBOL_PATH"):
        environment.pop(key, None)
    stamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    log_path = log_directory / f"cdb-{stamp}-{os.getpid()}.log"
    try:
        completed = subprocess.run(
            command,
            cwd=binary_directory,
            env=environment,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            text=True,
            encoding="utf-8",
            errors="replace",
            timeout=timeout_seconds,
            check=False,
        )
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log_path.write_text(completed.stdout, encoding="utf-8")
    except subprocess.TimeoutExpired:
        return CrashAnalysis(None, "", f"CDB analysis timed out after {timeout_seconds}s.", command)
    except OSError as error:
        return CrashAnalysis(None, "", f"CDB analysis or log capture failed: {error}", command)
    try:
        for old in sorted(log_directory.glob("cdb-*.log"), reverse=True)[40:]:
            old.unlink(missing_ok=True)
    except OSError:
        pass  # Retention is best effort.
    lowered = completed.stdout.lower()
    if "mismatched pdb" in lowered or "pdb does not match" in lowered:
        diagnostic = "CDB reported missing or mismatched PDBs; module offsets are not a source-symbolized stack."
    elif completed.returncode != 0:
        diagnostic = f"CDB analysis failed with exit code {completed.returncode}."
    elif not re.search(r"engine[\\/]+source[\\/]", completed.stdout, re.IGNORECASE):
        diagnostic = "CDB completed, but Durin source lines were unavailable; adjacent PDBs may be missing or mismatched."
    else:
        diagnostic = "CDB analysis completed with local runtime symbols only."
    return CrashAnalysis(log_path, _bounded_debugger_excerpt(completed.stdout), diagnostic, command, completed.returncode)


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
            lines.extend(("  CDB excerpt:", analysis.excerpt))
    return "\n".join(lines)
