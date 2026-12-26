"""Read crash metadata without loading any debugger or build tooling."""

from __future__ import annotations

import re
from dataclasses import dataclass
from datetime import datetime, timedelta, timezone
from pathlib import Path
from typing import Mapping


KNOWN_WINDOWS_EXCEPTIONS = {
    0xC0000005: "EXCEPTION_ACCESS_VIOLATION",
    0xC000001D: "EXCEPTION_ILLEGAL_INSTRUCTION",
    0xC000008C: "EXCEPTION_ARRAY_BOUNDS_EXCEEDED",
    0xC000008D: "EXCEPTION_FLT_DENORMAL_OPERAND",
    0xC000008E: "EXCEPTION_FLT_DIVIDE_BY_ZERO",
    0xC0000094: "EXCEPTION_INT_DIVIDE_BY_ZERO",
    0xC0000096: "EXCEPTION_PRIV_INSTRUCTION",
    0xC00000FD: "EXCEPTION_STACK_OVERFLOW",
    0xE0000001: "DURIN_STD_TERMINATE",
}
CONTEXT_NAME_PATTERN = re.compile(r"-CrashContext-v(?P<version>\d+)\.txt$")
TIMESTAMP_FORMAT = "%Y%m%dT%H%M%S.%fZ"
REQUIRED_CONTEXT_KEYS = {
    "FormatVersion",
    "CompletionState",
    "CrashId",
    "ReasonCode",
    "ReasonKind",
    "ExceptionAddress",
    "ProcessId",
    "FaultingThreadId",
    "RuntimeVariant",
    "BuildConfiguration",
    "BuildIdentity",
    "ExecutableImagePath",
    "UtcTimestamp",
    "ProcessUptimeMicroseconds",
    "ActiveLogPath",
    "LastAcceptedLogSequence",
    "LastProcessedLogSequence",
    "LastDurableLogSequence",
    "DumpPath",
    "DumpResult",
    "DirectoryError",
    "ContextError",
    "DumpError",
}


def unsigned_windows_status(status: int) -> int:
    return status & 0xFFFFFFFF


def format_windows_status(status: int) -> str:
    unsigned = unsigned_windows_status(status)
    name = KNOWN_WINDOWS_EXCEPTIONS.get(unsigned, "UNKNOWN_NATIVE_STATUS")
    return f"0x{unsigned:08X} ({name})"


def is_windows_exception(status: int) -> bool:
    return unsigned_windows_status(status) in KNOWN_WINDOWS_EXCEPTIONS


@dataclass(frozen=True)
class CrashArtifact:
    directory: Path
    context_path: Path
    dump_path: Path | None
    complete: bool
    values: Mapping[str, str]
    diagnostic: str = ""


def parse_crash_context(path: Path) -> tuple[dict[str, str], str]:
    match = CONTEXT_NAME_PATTERN.search(path.name)
    if match is None:
        return {}, "Crash context filename has no recognized version."
    if match.group("version") != "1":
        return {}, f"Crash context version {match.group('version')} is not supported."
    try:
        text = path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as error:
        return {}, f"Crash context could not be read: {error}"
    values: dict[str, str] = {}
    malformed = 0
    for line in text.splitlines():
        if not line:
            continue
        if "=" not in line:
            malformed += 1
            continue
        key, value = line.split("=", 1)
        if key and key not in values:
            values[key] = value
    required = REQUIRED_CONTEXT_KEYS
    if values.get("ReasonKind") != "POSIXSignal":
        required = required | {"AccessViolationOperation", "AccessViolationAddress"}
    missing = sorted(required - values.keys())
    diagnostics: list[str] = []
    if missing:
        diagnostics.append("missing required keys: " + ", ".join(missing))
    if malformed:
        diagnostics.append(f"ignored {malformed} malformed line(s)")
    return values, "; ".join(diagnostics)


def read_artifact(context: Path) -> CrashArtifact:
    directory = context.parent
    values, diagnostic = parse_crash_context(context)
    dump_text = values.get("DumpPath", "")
    dump = None
    if dump_text not in ("", "Unavailable", "SystemDiagnosticReports"):
        candidate = Path(dump_text)
        # A copied crash retains the original absolute path. Only use its
        # adjacent dump when the filename agrees with the context identity.
        crash_id = context.name.removesuffix("-CrashContext-v1.txt")
        if values.get("CrashId") == crash_id and candidate.name == f"{crash_id}.dmp":
            candidate = directory / candidate.name
        try:
            if candidate.parent != directory or candidate.resolve().parent != directory.resolve():
                diagnostic = "; ".join(filter(None, (diagnostic, "dump path escapes the crash directory")))
            elif candidate.is_file():
                dump = candidate
        except (OSError, RuntimeError, ValueError):
            diagnostic = "; ".join(filter(None, (diagnostic, "dump path could not be resolved")))
    return CrashArtifact(directory, context, dump, (directory / "Complete.marker").is_file(), values, diagnostic)


def artifact_paths(artifact: CrashArtifact) -> str:
    state = "complete" if artifact.complete else "incomplete"
    fallback = "SystemDiagnosticReports" if artifact.values.get("DumpPath") == "SystemDiagnosticReports" else "Unavailable"
    dump = artifact.dump_path or fallback
    return f"Native crash artifacts ({state}): {artifact.directory}\n  Context: {artifact.context_path}\n  Dump: {dump}"


def _context_timestamp(values: Mapping[str, str]) -> datetime | None:
    try:
        return datetime.strptime(values["UtcTimestamp"], TIMESTAMP_FORMAT).replace(tzinfo=timezone.utc)
    except (KeyError, ValueError):
        return None


def discover_current_crash(
    executable: Path,
    runtime_variant: str,
    process_id: int | None,
    started_at_utc: datetime | None,
    ended_at_utc: datetime | None,
) -> CrashArtifact | None:
    if process_id is None or started_at_utc is None or ended_at_utc is None:
        return None
    roots = (executable.parent / "Saved" / "Crashes", executable.parent / "Crashes")
    candidates: list[tuple[datetime, CrashArtifact]] = []
    lower = started_at_utc - timedelta(seconds=2)
    upper = ended_at_utc + timedelta(seconds=2)
    for root in roots:
        try:
            directories = tuple(root.iterdir())
        except OSError:
            continue
        for directory in directories:
            if not directory.is_dir() or directory.is_symlink() or not directory.name.startswith(runtime_variant + "-"):
                continue
            contexts = tuple(directory.glob("*-CrashContext-v*.txt"))
            if len(contexts) != 1:
                continue
            artifact = read_artifact(contexts[0])
            values = artifact.values
            timestamp = _context_timestamp(values)
            if timestamp is None or not (lower <= timestamp <= upper):
                continue
            try:
                artifact_pid = int(values.get("ProcessId", "-1"))
            except ValueError:
                continue
            if artifact_pid != process_id:
                continue
            if values.get("RuntimeVariant") != runtime_variant:
                continue
            candidates.append((timestamp, artifact))
    return max(candidates, key=lambda item: item[0])[1] if candidates else None
