from __future__ import annotations
from dataclasses import dataclass
from pathlib import Path


@dataclass(frozen=True)
class CrashAnalysis:
    log_path: Path | None
    excerpt: str
    diagnostic: str
    command: tuple[str, ...] = ()
    exit_code: int = 1
    faulting_thread: int | None = None
