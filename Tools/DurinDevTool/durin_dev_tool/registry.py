from __future__ import annotations

import argparse
import importlib.util
import sys
from pathlib import Path
from typing import Sequence, TextIO

from durin_cli.parser import configure_parser, normalize_subcommands

from .context import CommandIO, RepositoryContext
from .configuration import RepositoryConfigError
from .errors import DevToolError
from .python_environment import (
    launcher_command,
    prepared_environment_is_active,
    prepared_python_path,
)
from .commands.asset_specs import COMMAND_SPEC as ASSET_COMMAND_SPEC
from .commands.bootstrap_specs import DEPENDENCY_COMMAND_SPEC, SETUP_COMMAND_SPEC
from .commands.build_specs import COMMAND_SPECS as BUILD_COMMAND_SPECS
from .commands.scaffolding_specs import COMMAND_SPEC as SCAFFOLDING_COMMAND_SPEC
from .commands.core_specs import COMMAND_SPECS as CORE_COMMAND_SPECS
from .commands.cache_specs import COMMAND_SPEC as CACHE_COMMAND_SPEC
from .commands.cook_specs import COMMAND_SPEC as COOK_COMMAND_SPEC
from .commands.stage_specs import COMMAND_SPEC as STAGE_COMMAND_SPEC
from .commands.export_specs import COMMAND_SPEC as EXPORT_COMMAND_SPEC
from .commands.mcp_specs import COMMAND_SPEC as MCP_COMMAND_SPEC
from .commands.specification import CommandSpec
from .commands.worktree_specs import COMMAND_SPEC as WORKTREE_COMMAND_SPEC


COMMAND_SPECS = (
    *CORE_COMMAND_SPECS,
    SETUP_COMMAND_SPEC,
    *BUILD_COMMAND_SPECS,
    MCP_COMMAND_SPEC,
    COOK_COMMAND_SPEC,
    STAGE_COMMAND_SPEC,
    EXPORT_COMMAND_SPEC,
    CACHE_COMMAND_SPEC,
    ASSET_COMMAND_SPEC,
    SCAFFOLDING_COMMAND_SPEC,
    DEPENDENCY_COMMAND_SPEC,
    WORKTREE_COMMAND_SPEC,
)


class DevToolArgumentParser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs) -> None:
        kwargs["allow_abbrev"] = False
        super().__init__(*args, **kwargs)

    def error(self, message: str) -> None:
        raise DevToolError(f"{message}\nRun 'DevTool help' for command usage.")


class CommandRegistry:
    def __init__(
        self,
        specifications: Sequence[CommandSpec] = COMMAND_SPECS,
    ) -> None:
        self.specifications = tuple(specifications)
        self._by_name = {spec.name: spec for spec in self.specifications}
        self._parser: DevToolArgumentParser | None = None
        self._intermixed_parsers: dict[int, tuple[int, argparse.ArgumentParser]] = {}

    def parser(self) -> DevToolArgumentParser:
        if self._parser is None:
            self._parser = self._create_parser()
        return self._parser

    def _create_parser(self) -> DevToolArgumentParser:
        parser = DevToolArgumentParser(
            prog="DevTool",
            description="Set up, inspect, build, test, and run Durin.",
        )
        parser.set_defaults(command="shell")
        subparsers = parser.add_subparsers(dest="command", metavar="COMMAND")
        for spec in self.specifications:
            command_parser = subparsers.add_parser(
                spec.name,
                help=spec.summary,
                description=spec.summary,
                epilog=spec.epilog or None,
                formatter_class=argparse.RawDescriptionHelpFormatter,
            )
            configure_parser(command_parser, spec, intermixed=self._intermixed_parsers, path=(spec.name,))
        return parser

    def parse(self, arguments: Sequence[str]) -> tuple[CommandSpec, argparse.Namespace]:
        if not arguments:
            normalized = ["shell"]
        elif arguments[0] in {"-h", "--help", "/?"}:
            normalized = ["help"]
        else:
            normalized = list(arguments)
            command = normalized[0].removeprefix("/").lower()
            current = self._by_name.get(command)
            if current is not None:
                normalized[0] = command
                if not normalize_subcommands(current, normalized, start=1):
                    return self.parse(["help", *normalized])
        namespace, unknown = self.parser().parse_known_args(normalized)
        intermixed = self._intermixed_parsers.get(id(namespace._command_spec))
        if intermixed is not None:
            depth, parser = intermixed
            # Parse the leaf without inherited values so repeated options are not
            # appended twice, then retain the parent command-path metadata.
            vars(namespace).update(vars(parser.parse_intermixed_args(normalized[depth:])))
        elif unknown:
            self.parser().error(f"unrecognized arguments: {' '.join(unknown)}")
        return namespace._command_spec, namespace

    def format_help(self) -> str:
        width = max(len(spec.name) for spec in self.specifications)
        lines = ["DurinDevTool commands:"]
        groups: dict[str, list[CommandSpec]] = {}
        for spec in self.specifications:
            groups.setdefault(spec.help_group, []).append(spec)
        for title, commands in groups.items():
            lines.extend(("", f"{title}:"))
            lines.extend(f"  {spec.name:<{width}}  {spec.summary}" for spec in commands)
        lines.extend(
            [
                "",
                "Common examples:",
                "  DevTool build Core",
                "  DevTool test CoreUtilityTests",
                "  DevTool run -- --exit-after-ticks=3",
                "",
                "Run 'DevTool COMMAND --help' for command-specific options.",
                "Run DevTool without arguments to open the interactive shell.",
            ]
        )
        return "\n".join(lines)

    def resolve_command_path(
        self,
        command_path: Sequence[str],
    ) -> tuple[CommandSpec, tuple[str, ...]]:
        if not command_path:
            raise DevToolError("a command path is required")
        first = command_path[0].removeprefix("/").casefold()
        current = self._by_name.get(first)
        if current is None:
            raise DevToolError(f'Unknown command "{command_path[0]}".')
        canonical_path = [current.name]
        for value in command_path[1:]:
            child_name = value.removeprefix("/").casefold()
            child = next(
                (
                    candidate
                    for candidate in current.subcommands
                    if candidate.name == child_name
                ),
                None,
            )
            if child is None:
                joined = " ".join(command_path)
                raise DevToolError(f'Unknown command path "{joined}".')
            current = child
            canonical_path.append(current.name)
        return current, tuple(canonical_path)

    def format_command_help(self, command_path: Sequence[str]) -> str:
        if not command_path:
            return self.format_help()
        spec, canonical_path = self.resolve_command_path(command_path)
        parser = DevToolArgumentParser(
            prog=f'DevTool {" ".join(canonical_path)}',
            description=spec.summary,
            epilog=spec.epilog or None,
            formatter_class=argparse.RawDescriptionHelpFormatter,
        )
        configure_parser(parser, spec)
        return parser.format_help().rstrip()

    def execute(
        self,
        spec: CommandSpec,
        namespace: argparse.Namespace,
        *,
        repository_context: RepositoryContext | None = None,
        command_io: CommandIO | None = None,
        repository_root: Path | None = None,
        stdout: TextIO | None = None,
        stderr: TextIO | None = None,
        session_state: dict[str, object] | None = None,
    ) -> int:
        if repository_context is not None:
            repository = repository_context
        else:
            try:
                repository = RepositoryContext.load(repository_root)
            except RepositoryConfigError:
                if repository_root is None:
                    raise
                repository = RepositoryContext.load().at_root(repository_root)
        io = command_io or CommandIO(
            stdout or sys.stdout, stderr or sys.stderr,
            color=str(getattr(namespace, "color", "auto")),
        )
        if spec.required_modules:
            require_prepared_environment(
                repository,
                required_modules=spec.required_modules,
            )
        handler = spec.load_handler()
        keywords = {
            "registry": self,
            "repository_context": repository,
            "command_io": io,
            "repository_root": repository_root or repository.root,
            "stdout": io.stdout,
            "stderr": io.stderr,
        }
        if session_state is not None:
            keywords["session_state"] = session_state
        return handler(
            namespace,
            **keywords,
        )


def require_prepared_environment(
    repository_context: RepositoryContext | Path,
    *,
    required_modules: Sequence[str] = (),
) -> None:
    if isinstance(repository_context, RepositoryContext):
        root = repository_context.root
        python_environment = repository_context.config.worktrees.python_environment
    else:
        root = repository_context
        try:
            python_environment = RepositoryContext.load(root).config.worktrees.python_environment
        except RepositoryConfigError:
            python_environment = Path(".venv")
    interpreter = prepared_python_path(root, python_environment)
    if not interpreter.is_file():
        raise DevToolError(
            "Durin's prepared Python environment is missing. "
            "Run 'DevTool setup' in the main checkout, or "
            "'DevTool worktree prepare' in a linked worktree."
        )
    active_interpreter = Path(sys.executable)
    if not prepared_environment_is_active(interpreter):
        raise DevToolError(
            "Durin's prepared Python environment exists, but DevTool is "
            f'running with "{active_interpreter}". Restart through '
            f"'{launcher_command()}' so it selects the prepared environment."
        )
    missing_modules = tuple(
        module
        for module in required_modules
        if importlib.util.find_spec(module) is None
    )
    if missing_modules:
        missing = ", ".join(missing_modules)
        raise DevToolError(
            "Durin's prepared Python environment is incomplete "
            f"(missing Python packages: {missing}). Run 'DevTool setup' "
            "from the main checkout to repair it, then restart DevTool."
        )
