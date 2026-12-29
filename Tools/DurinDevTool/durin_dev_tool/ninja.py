"""System Ninja discovery and pinned Windows installation."""

from __future__ import annotations

import hashlib
import io
import re
import subprocess
import tempfile
import time
import urllib.request
import zipfile
from contextlib import contextmanager
from pathlib import Path
from typing import Iterator, Mapping

from .errors import DevToolError

VERSION = "1.13.2"
URL = f"https://github.com/ninja-build/ninja/releases/download/v{VERSION}/ninja-win.zip"
ARCHIVE_SHA256 = "07fc8261b42b20e71d1720b39068c2e14ffcee6396b76fb7a795fb460b78dc65"
EXE_SHA256 = "e52a7ad9538d9618c67a0bd777964e2eec8a30f68b810a2f6adce1f2daf847b8"


def windows_path() -> Path:
    # Sandboxed and desktop invocations can have different LOCALAPPDATA values.
    root = Path.home() / "AppData" / "Local"
    return root / "Durin" / "Tools" / "Ninja" / VERSION / "ninja.exe"


@contextmanager
def _install_lock(directory: Path) -> Iterator[None]:
    import msvcrt

    with (directory / "install.lock").open("a+b") as lock:
        deadline = time.monotonic() + 120
        while True:
            try:
                msvcrt.locking(lock.fileno(), msvcrt.LK_NBLCK, 1)
                break
            except PermissionError:
                if time.monotonic() >= deadline:
                    raise DevToolError(f"Timed out waiting for Ninja installation in {directory}.")
                time.sleep(0.2)
        yield  # Closing the handle releases the byte-range lock, including on failure.


def _valid(path: Path) -> bool:
    return path.is_file() and hashlib.sha256(path.read_bytes()).hexdigest() == EXE_SHA256


def cached_program(cache_file: Path) -> str:
    try:
        with cache_file.open(encoding="utf-8", errors="replace") as cache:
            for line in cache:
                if line.startswith("CMAKE_MAKE_PROGRAM:"):
                    value = line.partition("=")[2].strip()
                    return "" if value.endswith("-NOTFOUND") else value
    except FileNotFoundError:
        pass
    return ""


def supports_fifo(version: str) -> bool:
    match = re.match(r"(\d+)\.(\d+)\b", version)
    return bool(match and tuple(map(int, match.groups())) >= (1, 13))


def describe(managed_path: Path | None, cache_file: Path, environment: Mapping[str, str] | None) -> str:
    if managed_path is not None:
        try:
            state = "verified" if _valid(managed_path) else "missing or invalid"
        except OSError:
            state = "unreadable"
        return f"{VERSION} (managed, {state})"
    try:
        return subprocess.check_output(
            [cached_program(cache_file) or "ninja", "--version"],
            env=environment, text=True, stderr=subprocess.DEVNULL, timeout=3,
        ).strip()
    except (OSError, subprocess.SubprocessError):
        return "unavailable"


def ensure_installed(path: Path) -> None:
    try:
        if _valid(path):
            return
        path.parent.mkdir(parents=True, exist_ok=True)
        with _install_lock(path.parent):
            if _valid(path):
                return
            with urllib.request.urlopen(URL, timeout=60) as response:
                archive = response.read()
            if hashlib.sha256(archive).hexdigest() != ARCHIVE_SHA256:
                raise DevToolError(f"Ninja {VERSION} archive checksum mismatch: {URL}")
            with zipfile.ZipFile(io.BytesIO(archive)) as package:
                binary = package.read("ninja.exe")
            if hashlib.sha256(binary).hexdigest() != EXE_SHA256:
                raise DevToolError(f"Ninja {VERSION} executable checksum mismatch: {URL}")
            with tempfile.TemporaryDirectory(dir=path.parent) as temp:
                staged = Path(temp) / path.name
                staged.write_bytes(binary)
                staged.replace(path)
    except (OSError, zipfile.BadZipFile, KeyError) as exc:
        raise DevToolError(f"Could not install Ninja {VERSION} from {URL} at {path}: {exc}") from exc
