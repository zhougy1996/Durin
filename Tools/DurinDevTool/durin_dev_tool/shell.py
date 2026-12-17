from __future__ import annotations

import argparse
import os
import shlex
import sys
from pathlib import Path
from typing import Callable, Iterable, TextIO

from .context import RepositoryContext
from .errors import DevToolError
from .registry import CommandRegistry


def split_windows_command_line(line: str) -> list[str]:
    arguments: list[str] = []
    current: list[str] = []
    in_quotes = False
    token_started = False
    index = 0
    while index < len(line):
        character = line[index]
        if character in " \t" and not in_quotes:
            if token_started:
                arguments.append("".join(current))
                current.clear()
                token_started = False
            index += 1
            continue
        if character == "\\":
            slash_start = index
            while index < len(line) and line[index] == "\\":
                index += 1
            slash_count = index - slash_start
            if index < len(line) and line[index] == '"':
                current.extend("\\" * (slash_count // 2))
                token_started = True
                if slash_count % 2:
                    current.append('"')
                else:
                    in_quotes = not in_quotes
                index += 1
            else:
                current.extend("\\" * slash_count)
                token_started = True
            continue
        if character == '"':
            token_started = True
            in_quotes = not in_quotes
            index += 1
            continue
        current.append(character)
        token_started = True
        index += 1
    if in_quotes:
        raise ValueError("unmatched double quote")
    if token_started:
        arguments.append("".join(current))
    return arguments


def split_shell_command(line: str) -> list[str]:
    return (
        split_windows_command_line(line)
        if os.name == "nt"
        else shlex.split(line, posix=True)
    )


def _prefix(text: str) -> str:
    return "" if not text or text[-1].isspace() else text.rsplit(maxsplit=1)[-1]


def shell_completion_candidates(
    registry: CommandRegistry, line: str, cursor_position: int | None = None,
) -> tuple[str, ...]:
    """Complete registered paths, flags and fixed choices without reading the workspace."""
    text = line[:cursor_position]
    prefix = _prefix(text)
    try:
        tokens = split_shell_command(text[:len(text) - len(prefix)])
    except ValueError:
        return ()
    if "--" in tokens:
        return ()

    def matches(names: Iterable[str]) -> tuple[str, ...]:
        folded = prefix.casefold()
        return tuple(name for name in names if name.casefold().startswith(folded))

    help_path = bool(tokens and tokens[0].removeprefix("/").casefold() == "help")
    if help_path:
        tokens.pop(0)
    if not tokens:
        names = [spec.name for spec in registry.specifications]
        if not help_path:
            names.extend(("exit", "quit"))
        return matches(names)

    try:
        if help_path:
            group, _ = registry.resolve_command_path(tokens)
            return matches(child.name for child in group.subcommands)

        spec, _ = registry.resolve_command_path(tokens[:1])
        index = 1
        while spec.subcommands:
            if index == len(tokens) and not prefix.startswith("-"):
                return matches(child.name for child in spec.subcommands)
            if index == len(tokens) or tokens[index].startswith("-"):
                if not spec.default_subcommand:
                    return matches(("-h", "--help"))
                spec = next(child for child in spec.subcommands if child.name == spec.default_subcommand)
            else:
                index += 1
                spec, _ = registry.resolve_command_path(tokens[:index])
    except DevToolError:
        return ()

    options = {
        flag: argument.kwargs
        for argument in spec.arguments if argument.kwargs.get("help") != argparse.SUPPRESS
        for flag in argument.flags if flag.startswith("-")
    }
    option, separator, _ = prefix.partition("=")
    if not separator and prefix.startswith("-"):
        return matches((*options, "-h", "--help"))
    key = option if separator else tokens[-1]
    choices = options.get(key, {}).get("choices") or ()
    if isinstance(choices, range) or len(choices) > 100:
        return ()
    return matches(f"{key}={value}" if separator else str(value) for value in choices if value != "")


def _configure_readline_completion(registry: CommandRegistry) -> None:
    try:
        import readline
    except ImportError:
        return

    matches: tuple[str, ...] = ()

    def complete(_text: str, state: int) -> str | None:
        nonlocal matches
        if state == 0:
            matches = shell_completion_candidates(
                registry,
                readline.get_line_buffer(),
                readline.get_endidx(),
            )
        return matches[state] if state < len(matches) else None

    readline.set_completer(complete)
    readline.set_completer_delims(" \t\n")
    if "libedit" in (readline.__doc__ or ""):
        readline.parse_and_bind("bind ^I rl_complete")
    else:
        readline.parse_and_bind("tab: complete")


def _interactive_input(registry: CommandRegistry, stdout: TextIO) -> Callable[[str], str]:
    if not sys.stdin.isatty() or not stdout.isatty():
        return input
    try:
        from prompt_toolkit import PromptSession
        from prompt_toolkit.completion import Completer, Completion
    except ImportError:
        _configure_readline_completion(registry)
        return input

    class RegistryCompleter(Completer):
        def get_completions(self, document, _complete_event):
            text = document.text_before_cursor
            start = -len(_prefix(text))
            for candidate in shell_completion_candidates(registry, text):
                yield Completion(candidate, start_position=start)

    session: PromptSession[str] = PromptSession(
        completer=RegistryCompleter(),
        complete_while_typing=False,
    )
    return session.prompt


def run_shell(
    *,
    registry: CommandRegistry,
    repository_root: Path,
    stdout: TextIO,
    stderr: TextIO,
    repository_context: RepositoryContext | None = None,
    input_func: Callable[[str], str] = input,
) -> int:
    print("Durin Developer Tool shell", file=stdout)
    print("Type help for available commands. Press Tab to complete commands and options.", file=stdout)
    session_state: dict[str, object] = {}
    repository = repository_context or RepositoryContext.load(repository_root)
    read_input = _interactive_input(registry, stdout) if input_func is input else input_func
    while True:
        try:
            line = read_input("DurinDevTool> ").strip()
        except EOFError:
            print("", file=stdout)
            return 0
        except KeyboardInterrupt:
            print("\nUse exit to leave the shell.", file=stderr)
            continue
        if not line:
            continue
        try:
            parts = split_shell_command(line)
        except ValueError as exc:
            print(f"Error: invalid command: {exc}", file=stderr)
            continue
        command = parts[0].lower()
        if command in {"exit", "quit"}:
            return 0
        if command in {"?", "/?", "/help"}:
            parts[0] = "help"
        try:
            spec, namespace = registry.parse(parts)
            registry.execute(
                spec, namespace, repository_context=repository,
                stdout=stdout, stderr=stderr, session_state=session_state,
            )
            if session_state.get("exit_requested"):
                return 0
        except DevToolError as exc:
            print(f"Error: {exc}", file=stderr)
        except SystemExit:
            continue
