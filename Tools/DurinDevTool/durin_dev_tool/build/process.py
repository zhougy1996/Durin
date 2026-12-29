"""Child-process lifetime, output capture, and command logging."""

from __future__ import annotations

import io
import locale
import os
import re
import signal
import subprocess
import threading
from collections import deque
from contextlib import ExitStack
from datetime import datetime, timezone
from pathlib import Path
from time import perf_counter
from typing import Any, Mapping, Sequence

from ..toolchain import BUILD_PRIORITY
from .errors import BuildToolError, BuildToolInterruptedError
from .settings import default_build_paths
from .locking import state_file_component
from .output import BuildOutput, NINJA_PROGRESS_PATTERN


COMMAND_LOG_LIMIT = 40
COMMAND_EXCERPT_LINE_LIMIT = 60
COMMAND_EXCERPT_CHARACTER_LIMIT = 24_000
DIAGNOSTIC_PATTERN = re.compile(
    r"(^FAILED:|fatal error|(?:^|[^a-z])error(?:[^a-z]|$)|"
    r"\bLNK\d{4}\b|\bninja: build stopped\b|\bCMake Error\b|"
    r"\[\s*FAILED\s*\]|assertion failed)",
    re.IGNORECASE,
)
ANSI_ESCAPE_PATTERN = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
TEST_SUMMARY_PATTERN = re.compile(r"^\[(?:=+|\s*PASSED\s*)\].*\btests?\b", re.IGNORECASE)


class CommandTranscript:
    def __init__(self) -> None:
        self.tail: deque[str] = deque(maxlen=COMMAND_EXCERPT_LINE_LIMIT)
        self.diagnostics: deque[str] = deque(maxlen=COMMAND_EXCERPT_LINE_LIMIT)
        self.latest_progress = ""

    def add(self, text: str) -> None:
        clean = ANSI_ESCAPE_PATTERN.sub("", text.rstrip("\r\n"))
        if not clean:
            return
        self.tail.append(clean)
        if NINJA_PROGRESS_PATTERN.match(clean) or clean.startswith(("-- ", "ninja:")):
            # Publish one immutable snapshot for the waiting thread. Routine
            # diagnostics must not displace the latest build status.
            self.latest_progress = clean[:240]
        if DIAGNOSTIC_PATTERN.search(clean):
            self.diagnostics.append(clean)

    def excerpt(self) -> str:
        lines: list[str] = []
        seen: set[str] = set()
        for line in (*self.diagnostics, *self.tail):
            if line in seen:
                continue
            seen.add(line)
            lines.append(line)
        text = "\n".join(lines)
        if len(text) <= COMMAND_EXCERPT_CHARACTER_LIMIT:
            return text
        return "... excerpt truncated ...\n" + text[-COMMAND_EXCERPT_CHARACTER_LIMIT:]

    def success_summary(self) -> str:
        return "\n".join(line for line in self.tail if TEST_SUMMARY_PATTERN.search(line))


def command_log_path(command: Sequence[str], root: Path | None = None) -> Path:
    root = root or default_build_paths().state_directory
    log_directory = root / "logs"
    executable = state_file_component(Path(command[0]).stem or "command")
    timestamp = datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    return log_directory / f"{timestamp}-{os.getpid()}-{executable}.log"


def prune_command_logs(log_directory: Path, keep: int = COMMAND_LOG_LIMIT) -> None:
    try:
        logs = sorted(log_directory.glob("*.log"), key=lambda path: path.stat().st_mtime, reverse=True)
        for path in logs[keep:]:
            path.unlink(missing_ok=True)
    except OSError:
        # Log retention is best-effort and must not turn a successful build into a failure.
        return


def terminate_process_tree(
    process: subprocess.Popen[Any],
    *,
    cwd: Path | None = None,
) -> None:
    if process.poll() is not None:
        return
    if os.name == "nt":
        subprocess.run(
            ["taskkill", "/PID", str(process.pid), "/T", "/F"],
            cwd=cwd or default_build_paths().root,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            check=False,
        )
    else:
        try:
            os.killpg(process.pid, signal.SIGTERM)
        except ProcessLookupError:
            return
    try:
        process.wait(timeout=10)
        return
    except subprocess.TimeoutExpired:
        pass
    if os.name == "nt":
        process.kill()
    else:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            return
    process.wait()


class _RuntimeOutputPipe(io.RawIOBase):
    """Read through runtime exit even if another process retains a pipe writer."""

    def __init__(self, descriptor: int, finished: threading.Event) -> None:
        self.descriptor = descriptor
        self.finished = finished
        self.remaining: int | None = None

    def readable(self) -> bool:
        return True

    def _available(self) -> int:
        if os.name == "nt":
            import _winapi
            import msvcrt

            try:
                available, _ = _winapi.PeekNamedPipe(msvcrt.get_osfhandle(self.descriptor), 0)
            except BrokenPipeError:
                return 0
            return available

        import array
        import fcntl
        import termios

        available = array.array("i", [0])
        fcntl.ioctl(self.descriptor, termios.FIONREAD, available, True)
        return available[0]

    def readinto(self, buffer: bytearray) -> int:
        while self.remaining is None:
            finished = self.finished.is_set()
            available = self._available()
            if finished:
                # Drain the final snapshot, even if another writer keeps logging.
                self.remaining = available
            if available or finished:
                break
            self.finished.wait(0.05)
        count = self.remaining if self.remaining is not None else available
        if not count:
            return 0
        data = os.read(self.descriptor, min(count, len(buffer)))
        buffer[:len(data)] = data
        if self.remaining is not None:
            self.remaining -= len(data)
        return len(data)


def run_command(
    command: Sequence[str],
    *,
    environment: Mapping[str, str],
    output: BuildOutput,
    colorize_log_levels: bool = False,
    compiling: bool = False,
    colorize_test_output: bool = False,
    recovery_required_on_interrupt: bool = True,
    interruption_message: str | None = None,
    timeout_seconds: int | None = None,
    finish_output_on_exit: bool = False,
    show_heartbeat: bool = False,
    cwd: Path | None = None,
    state_directory: Path | None = None,
    capture_output: bool = False,
) -> str:
    started_at_utc = datetime.now(timezone.utc)
    command_list = list(command)
    output.command(subprocess.list2cmdline(command_list))
    paths = default_build_paths() if cwd is None or state_directory is None else None
    cwd = cwd or paths.root
    state_directory = state_directory or paths.state_directory
    log_path = command_log_path(command_list, root=state_directory)
    transcript = CommandTranscript()
    reader_error: list[OSError] = []
    popen_options: dict[str, Any] = {}
    if os.name == "nt":
        popen_options["creationflags"] = subprocess.CREATE_NEW_PROCESS_GROUP | (BUILD_PRIORITY if compiling else 0)
    else:
        popen_options["start_new_session"] = True
    try:
        log_path.parent.mkdir(parents=True, exist_ok=True)
        log = log_path.open("w", encoding="utf-8", newline="", buffering=1)
    except OSError as exc:
        raise BuildToolError(
            f'Could not capture command output in "{log_path}": {exc}',
            command=command_list,
            log_path=log_path,
        ) from exc
    encoding = "mbcs" if os.name == "nt" else locale.getpreferredencoding(False)
    try:
        if output.compact:
            output.raw_line(f'Full output: "{log_path}"')
        process = subprocess.Popen(
            command_list,
            cwd=cwd,
            env=dict(environment),
            # Keep the native report intact for both success and nonzero exit.
            stdout=log if capture_output else subprocess.PIPE,
            stderr=subprocess.PIPE if capture_output else subprocess.STDOUT,
            text=True,
            encoding="utf-8" if capture_output else encoding,
            errors="replace",
            bufsize=1,
            close_fds=True,
            **popen_options,
        )
    except OSError as exc:
        try:
            log.close()
        except OSError:
            pass
        raise BuildToolError(f'Could not start command "{command_list[0]}": {exc}', command=command_list) from exc

    runtime_finished = threading.Event()

    def drain_output() -> None:
        try:
            source = process.stderr if capture_output else process.stdout
            if source is None:
                return
            with ExitStack() as streams:
                stream = streams.enter_context(source)
                if finish_output_on_exit:
                    pipe = _RuntimeOutputPipe(stream.fileno(), runtime_finished)
                    stream = streams.enter_context(io.TextIOWrapper(
                        io.BufferedReader(pipe), encoding=stream.encoding, errors="replace",
                    ))
                for line in stream:
                    if capture_output:
                        output.error_console.file.write(line)
                        output.error_console.file.flush()
                        continue
                    if not reader_error:
                        try:
                            log.write(line)
                        except OSError as exc:
                            reader_error.append(exc)
                    transcript.add(line)
                    if not output.compact:
                        output.child_output(
                            line,
                            colorize_log_levels=colorize_log_levels,
                            colorize_test_output=colorize_test_output,
                        )
        except OSError as exc:
            reader_error.append(exc)
        finally:
            try:
                log.close()
            except OSError as exc:
                if not reader_error:
                    reader_error.append(exc)

    reader = threading.Thread(target=drain_output, name="DurinDevToolOutputReader", daemon=True)
    reader.start()
    try:
        started_at = perf_counter()
        deadline = perf_counter() + timeout_seconds if timeout_seconds else None
        while True:
            wait_seconds = 30.0
            if deadline is not None:
                remaining = deadline - perf_counter()
                if remaining <= 0:
                    terminate_process_tree(process, cwd=cwd)
                    raise BuildToolError(
                        f'Command timed out after {timeout_seconds}s: "{command_list[0]}"',
                        command=command_list,
                        recovery="Inspect the output excerpt or full log, then rerun the same command.",
                    )
                wait_seconds = min(wait_seconds, remaining)
            try:
                return_code = process.wait(timeout=wait_seconds)
                break
            except subprocess.TimeoutExpired:
                if output.compact or show_heartbeat:
                    progress = transcript.latest_progress
                    detail = f" Latest progress: {progress}" if progress else ""
                    output.raw_line(
                        f"Command is still running ({perf_counter() - started_at:.0f}s elapsed).{detail}"
                    )
    except BuildToolError as exc:
        runtime_finished.set()
        reader.join()
        if output.compact:
            exc.output_excerpt = transcript.excerpt()
        exc.log_path = log_path
        raise
    except KeyboardInterrupt as exc:
        terminate_process_tree(process, cwd=cwd)
        runtime_finished.set()
        reader.join()
        excerpt = transcript.excerpt() if output.compact else ""
        if not recovery_required_on_interrupt:
            raise BuildToolError(
                interruption_message or "Application run was interrupted.",
                command=command_list,
                output_excerpt=excerpt,
                log_path=log_path,
            ) from exc
        raise BuildToolInterruptedError(
            interruption_message or "DurinDevTool was interrupted.",
            command=command_list,
            recovery=(
                "Confirm that the old build process tree has exited, then run DevTool status "
                "and use the recovery command it reports."
            ),
            output_excerpt=excerpt,
            log_path=log_path,
        ) from exc
    finally:
        runtime_finished.set()
        reader.join()
        output.finish_child_output()
        prune_command_logs(log_path.parent)
    if reader_error:
        raise BuildToolError(
            f'Could not capture command output in "{log_path}": {reader_error[0]}',
            command=command_list,
            log_path=log_path,
        )
    if return_code != 0:
        raise BuildToolError(
            f'Command failed: "{command_list[0]}"',
            command=command_list,
            exit_code=return_code,
            recovery="Inspect the output excerpt or full log, fix the reported error, and rerun the same command.",
            output_excerpt=transcript.excerpt() if output.compact else "",
            log_path=log_path,
            process_id=process.pid,
            started_at_utc=started_at_utc,
            ended_at_utc=datetime.now(timezone.utc),
        )
    if output.compact:
        if summary := transcript.success_summary():
            output.child_output(summary + "\n", colorize_test_output=colorize_test_output)
    return log_path.read_text(encoding="utf-8") if capture_output else ""
