from __future__ import annotations

import os
import re
import sys
import threading
from contextlib import contextmanager
from time import perf_counter
from typing import Iterator, Mapping, Sequence, TextIO

from rich.cells import cell_len, set_cell_size
from rich.console import Console
from rich.control import Control
from rich.rule import Rule
from rich.segment import ControlType
from rich.text import Text
from ..display import color_enabled

from .build_context import BuildContext
from .errors import BuildToolError
from .models import Action, OutputMode
from .selection import preset_build_directory
from .requests import request_target
from .requests import ConcreteRequest
from .settings import BuildPaths, default_build_paths

ANSI_ESCAPE_PATTERN = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]")
NINJA_PROGRESS_PATTERN = re.compile(r"^\[\d+/\d+(?:\s+[^\]]+)?\](?:\s|$)")
DHT_ROUTINE_LOG_PATTERN = re.compile(r"^\[(?:DEBUG|INFO)\]\s+\[DHT\](?:\s|$)")
RUNTIME_LOG_LEVEL_PATTERN = re.compile(
    r"^\[\d{2}:\d{2}:\d{2}\]\[(trace|debug|info|warning|error|critical)\]",
    re.IGNORECASE,
)
RUNTIME_LOG_LEVEL_STYLES = {
    "trace": "white",
    "debug": "cyan",
    "info": "green",
    "warning": "bold yellow",
    "error": "bold red",
    "critical": "bold white on red",
}
TEST_STATUS_PATTERNS = (
    (re.compile(r"^\[\s*(?:PASSED|OK)\s*\]", re.IGNORECASE), "bold green"),
    (re.compile(r"^\[\s*(?:FAILED|ERROR)\s*\]", re.IGNORECASE), "bold red"),
    (re.compile(r"^\[\s*SKIPPED\s*\]", re.IGNORECASE), "bold yellow"),
    (re.compile(r"^\[\s*RUN\s*\]", re.IGNORECASE), "bold cyan"),
    (re.compile(r"^\s*Start\s+\d+:\s+", re.IGNORECASE), "bold cyan"),
    (
        re.compile(r"^\s*\d+/\d+\s+Test\s+#\d+:.*?\bPassed\b", re.IGNORECASE),
        "bold green",
    ),
    (
        re.compile(
            r"^\s*\d+/\d+\s+Test\s+#\d+:.*?(?:\bFailed\b|\bTimeout\b|\bNot Run\b)",
            re.IGNORECASE,
        ),
        "bold red",
    ),
    (
        re.compile(r"^\s*\d+/\d+\s+Test\s+#\d+:.*?\bSkipped\b", re.IGNORECASE),
        "bold yellow",
    ),
    (re.compile(r"^\s*\d+%\s+tests passed", re.IGNORECASE), None),
)


class BuildOutput:
    def __init__(
        self,
        *,
        color: str = "auto",
        output_mode: OutputMode = OutputMode.AUTO,
        stdout: TextIO | None = None,
        stderr: TextIO | None = None,
        force_terminal: bool | None = None,
    ):
        stdout = stdout or sys.stdout
        stderr = stderr or sys.stderr
        stdout_is_terminal = bool(getattr(stdout, "isatty", lambda: False)())
        output_is_terminal = stdout_is_terminal if force_terminal is None else force_terminal
        use_color = color_enabled(color, stdout)
        if color == "auto" and force_terminal is not None:
            use_color = force_terminal and "NO_COLOR" not in os.environ and os.environ.get("TERM") != "dumb"
        self.plain = not use_color
        self.output_mode = output_mode
        if output_mode is OutputMode.AUTO:
            self.resolved_output_mode = (
                OutputMode.PROGRESS if output_is_terminal else OutputMode.COMPACT
            )
        elif output_mode is OutputMode.PROGRESS and not output_is_terminal:
            self.resolved_output_mode = OutputMode.COMPACT
        else:
            self.resolved_output_mode = output_mode
        self.compact = self.resolved_output_mode is OutputMode.COMPACT
        self.progress = self.resolved_output_mode is OutputMode.PROGRESS
        self.console = Console(
            file=stdout,
            force_terminal=use_color,
            color_system="standard" if color == "always" else "auto",
            no_color=self.plain,
            highlight=False,
            soft_wrap=True,
        )
        self.error_console = Console(
            file=stderr,
            force_terminal=use_color,
            color_system="standard" if color == "always" else "auto",
            no_color=self.plain,
            highlight=False,
            soft_wrap=True,
        )
        self._output_lock = threading.RLock()
        self._progress_width = 0

    def flush(self) -> None:
        with self._output_lock:
            self.console.file.flush()
            self.error_console.file.flush()

    def _finish_progress(self) -> None:
        if not self._progress_width:
            return
        self.console.file.write("\n")
        self.console.file.flush()
        self._progress_width = 0

    def finish_child_output(self) -> None:
        with self._output_lock:
            self._finish_progress()

    @staticmethod
    def _terminal_columns(console: Console) -> int:
        # Rich honors COLUMNS, which may have been inherited from another window.
        # Query this stream on every update so resizing cannot leave a stale width.
        try:
            columns = os.get_terminal_size(console.file.fileno()).columns
        except (AttributeError, OSError, ValueError):
            columns = 0
        return max(1, columns or console.width)

    def _write_progress(self, text: str) -> None:
        columns = self._terminal_columns(self.console)
        # Keep the cursor off the final column, including for wide Unicode text.
        maximum_width = columns - 1
        visible = text.expandtabs(4)
        if cell_len(visible) > maximum_width:
            visible = (
                set_cell_size(visible, maximum_width - 1) + "…"
                if maximum_width else ""
            )
        if self.plain or self.console.is_dumb_terminal:
            # Old padding must also fit after the terminal has been narrowed.
            erase_width = min(self._progress_width, maximum_width)
            self.console.file.write("\r" + (" " * erase_width) + "\r" + visible)
        else:
            # Windows Terminal reflows the previous status when the window shrinks.
            # Clear those rows too; Rich handles both ANSI and legacy Win32 consoles.
            wrapped_rows = max(0, self._progress_width - 1) // columns
            controls = [
                (ControlType.CURSOR_MOVE_TO_COLUMN, 0),
                (ControlType.ERASE_IN_LINE, 2),
            ]
            for _ in range(wrapped_rows):
                controls.extend([
                    (ControlType.CURSOR_UP, 1),
                    (ControlType.ERASE_IN_LINE, 2),
                ])
            # Buffer clearing and replacement together to avoid a blank frame.
            with self.console:
                self.console.control(Control(*controls))
                self.console.print(Text(visible), end="", soft_wrap=True)
        self.console.file.flush()
        self._progress_width = cell_len(visible)

    def info(self, message: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.print(message)
            self.flush()

    def raw_line(self, message: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.file.write(f"{message}\n")
            self.flush()

    def warning(self, message: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.print(f"[yellow]warning[/yellow]  {message}")
            self.flush()

    def success(self, message: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.print(f"[green]success[/green]  {message}")
            self.flush()

    def cancelled(self, message: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.print(f"[yellow]cancelled[/yellow]  {message}")
            self.flush()

    def command(self, command: str) -> None:
        with self._output_lock:
            self._finish_progress()
            self.console.print(f"[dim]$ {command}[/dim]")
            self.flush()

    @classmethod
    def _print_rule(
        cls, console: Console, title: str, color: str, *, rule_style: str | None = None,
    ) -> None:
        # Leave the final column unused to avoid terminal auto-wrap.
        width = max(1, cls._terminal_columns(console) - 1)
        console.print(
            Rule(Text(title, style=f"bold {color}"), style=rule_style or color),
            width=width,
        )

    @staticmethod
    def _print_key_value_lines(
        console: Console,
        rows: Sequence[tuple[str, object]],
        *,
        label_style: str,
    ) -> None:
        if not rows:
            return
        label_width = max(len(label) for label, _value in rows)
        for label, value in rows:
            line = Text()
            line.append(f"{label:<{label_width}}", style=label_style)
            line.append("  ")
            if isinstance(value, Text):
                line.append_text(value)
            else:
                line.append(str(value))
            console.print(line, soft_wrap=True)

    def key_values(
        self,
        title: str,
        rows: Mapping[str, object] | Sequence[tuple[str, object]],
        *,
        error: bool = False,
        color: str = "cyan",
    ) -> None:
        items = list(rows.items()) if isinstance(rows, Mapping) else list(rows)
        console = self.error_console if error else self.console
        if self.plain:
            console.print(Text(title))
            for label, value in items:
                console.print(Text(f"  {label}: {value}"), soft_wrap=True)
        else:
            self._print_rule(console, title, color)
            self._print_key_value_lines(
                console,
                items,
                label_style=f"bold {color}",
            )
        self.flush()

    def child_output(
        self,
        text: str,
        *,
        colorize_log_levels: bool = False,
        colorize_test_output: bool = False,
    ) -> None:
        with self._output_lock:
            clean = ANSI_ESCAPE_PATTERN.sub("", text.rstrip("\r\n"))
            if self.progress and DHT_ROUTINE_LOG_PATTERN.match(clean):
                return
            if self.progress and self._progress_width and not clean:
                return
            if self.progress and NINJA_PROGRESS_PATTERN.match(clean):
                self._write_progress(clean)
                return
            self._finish_progress()
            if colorize_log_levels and not self.plain and "\x1b[" not in text:
                match = RUNTIME_LOG_LEVEL_PATTERN.match(text)
                if match is not None:
                    rendered = Text(text)
                    rendered.stylize(
                        RUNTIME_LOG_LEVEL_STYLES[match.group(1).lower()],
                        match.start(1),
                        match.end(1),
                    )
                    self.console.print(rendered, end="")
                    self.console.file.flush()
                    return
            if colorize_test_output and not self.plain and "\x1b[" not in text:
                for pattern, fixed_style in TEST_STATUS_PATTERNS:
                    match = pattern.match(text)
                    if match is None:
                        continue
                    lowered = match.group(0).lower()
                    style = fixed_style
                    if style is None:
                        if re.match(r"^\s*\d+%\s+tests passed", lowered):
                            style = "bold green" if lowered.lstrip().startswith("100%") else "bold red"
                        else:
                            style = "bold red" if "failed" in lowered else "bold green"
                    rendered = Text(text)
                    rendered.stylize(style, match.start(), match.end())
                    self.console.print(rendered, end="")
                    self.console.file.flush()
                    return
            self.console.file.write(text)
            self.console.file.flush()

    def context(self, context: BuildContext) -> None:
        paths = (
            BuildPaths.from_repository(context.repository)
            if context.repository
            else default_build_paths()
        )
        rows: dict[str, object] = {
            "Action": context.request.action.value,
            "Profile": context.profile.name,
            "Preset": context.preset.name,
            "Target": context.target or "-",
            "Build directory": preset_build_directory(context.preset, root=paths.root),
            "CMake": context.cmake or "not required",
            "Build jobs": context.job_description or "not required",
            "Log mode": (
                f"auto ({self.resolved_output_mode.value})"
                if self.output_mode is OutputMode.AUTO
                else (
                    "progress (compact fallback)"
                    if self.output_mode is OutputMode.PROGRESS and self.compact
                    else self.output_mode.value
                )
            ),
        }
        if context.request.action is Action.TEST and context.request.requires_toolchain:
            rows["Test scheduling slots"] = context.request.test_parallel_jobs or context.jobs
        if self.plain:
            self.console.print("DurinDevTool")
            for label, value in rows.items():
                self.console.print(f"  {label}: {value}")
            self.flush()
            return
        self.key_values("DurinDevTool", rows)
    @contextmanager
    def stage(self, title: str) -> Iterator[None]:
        started = perf_counter()
        if self.plain:
            self.console.print(f"== {title} ==")
        else:
            self._print_rule(self.console, title, "cyan", rule_style="rule.line")
        self.flush()
        try:
            yield
        except BaseException:
            self.console.print(f"[red]{title} failed after {perf_counter() - started:.2f}s[/red]")
            self.flush()
            raise
        else:
            self.console.print(f"[dim]{title} completed in {perf_counter() - started:.2f}s[/dim]")
            self.flush()

    def failure(
        self,
        error: BuildToolError,
        context: BuildContext | None,
        elapsed: float,
        *,
        request: ConcreteRequest | None = None,
        preset: str = "",
    ) -> None:
        details = []
        active_request = context.request if context is not None else request
        if context is not None:
            details.extend(
                [
                    ("Action", context.request.action.value),
                    ("Preset", context.preset.name),
                    ("Target", context.target or "-"),
                ]
            )
        elif active_request is not None and active_request.action is not Action.SHELL:
            details.extend(
                [
                    ("Action", active_request.action.value),
                    ("Preset", preset or active_request.preset or "-"),
                    ("Target", request_target(active_request) or "-"),
                ]
            )
        if error.command:
            details.append(("Command", " ".join(error.command)))
        if error.exit_code is not None:
            details.append(("Exit code", str(error.exit_code)))
        if error.log_path is not None:
            details.append(("Full output", str(error.log_path)))
        details.append(("Elapsed", f"{elapsed:.2f}s"))
        title = (
            f"{active_request.action.value.capitalize()} failed"
            if active_request is not None and active_request.action is not Action.SHELL
            else "Command failed"
        )

        if self.plain:
            if error.output_excerpt:
                self.error_console.print("---- Child output excerpt ----")
                self.error_console.print(error.output_excerpt, markup=False)
            self.error_console.print(f"ERROR: {title}: {error}")
            for label, value in details:
                self.error_console.print(f"  {label}: {value}")
            if error.recovery:
                self.error_console.print(f"  Recovery: {error.recovery}")
            self.flush()
            return

        if error.output_excerpt:
            self._print_rule(self.error_console, "Child output excerpt", "red")
            self.error_console.print(
                Text(error.output_excerpt),
                soft_wrap=True,
            )
        self._print_rule(self.error_console, title, "red")
        self.error_console.print(Text(str(error), style="bold red"), soft_wrap=True)
        self._print_key_value_lines(
            self.error_console,
            details,
            label_style="bold",
        )
        if error.recovery:
            recovery = Text("Recovery", style="bold yellow")
            recovery.append("  ")
            recovery.append(error.recovery)
            self.error_console.print(recovery, soft_wrap=True)
        self.flush()
