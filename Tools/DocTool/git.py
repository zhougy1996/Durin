"""Read NUL-delimited Git records for document discovery."""

import os
import subprocess
from collections.abc import Iterator
from pathlib import Path

from . import DocToolError


def git_records(repository: Path, command: str, *args: str, purpose: str) -> Iterator[str]:
    root = repository.resolve()
    try:
        result = subprocess.run(
            ["git", "-c", f"safe.directory={root.as_posix()}", "-C", str(root), command, "-z", *args],
            capture_output=True,
        )
    except OSError as error:
        raise DocToolError(f"could not discover {purpose}: {error}") from error
    if result.returncode:
        detail = result.stderr.decode(errors="replace").strip() or f"git {command} failed"
        raise DocToolError(f"could not discover {purpose}: {detail}")
    return (os.fsdecode(record) for record in result.stdout.split(b"\0") if record)
