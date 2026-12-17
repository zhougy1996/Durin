"""Build argparse trees and resolve default commands consistently across tools."""

from __future__ import annotations

import argparse

from .specification import CommandSpec


def configure_parser(
    parser: argparse.ArgumentParser,
    spec: CommandSpec,
    *,
    intermixed: dict[int, tuple[int, argparse.ArgumentParser]] | None = None,
    path: tuple[str, ...] = (),
) -> None:
    parser.set_defaults(_command_spec=spec, **dict(spec.defaults))
    if spec.usage:
        parser.usage = spec.usage
    groups: dict[str, argparse._ArgumentGroup] = {}
    for argument in spec.arguments:
        target = parser
        if argument.group:
            if argument.group not in groups:
                groups[argument.group] = parser.add_argument_group(argument.group)
            target = groups[argument.group]
        target.add_argument(*argument.flags, **argument.kwargs)
    if intermixed is not None and not spec.subcommands and any(
        argument.kwargs.get("nargs") == "*" for argument in spec.arguments
    ):
        intermixed[id(spec)] = (len(path), parser)
    if spec.subcommands:
        subparsers = parser.add_subparsers(
            dest=f"{spec.name}_command",
            metavar="COMMAND",
            required=True,
        )
        for child in spec.subcommands:
            child_parser = subparsers.add_parser(
                child.name,
                help=child.summary,
                description=child.summary,
                epilog=child.epilog or None,
                formatter_class=argparse.RawDescriptionHelpFormatter,
            )
            configure_parser(child_parser, child, intermixed=intermixed, path=(*path, child.name))


def normalize_subcommands(current: CommandSpec, arguments: list[str], *, start: int = 0) -> bool:
    """Canonicalize the command path in place. False requests group help."""
    index = start
    while current.subcommands:
        if index == len(arguments):
            if not current.default_subcommand:
                return False
            arguments.append(current.default_subcommand)
        value = arguments[index]
        children = {child.name: child for child in current.subcommands}
        name = value.removeprefix("/").lower()
        if (name not in children and current.default_subcommand
                and value.startswith("-") and value not in {"-h", "--help"}):
            name = current.default_subcommand
            arguments.insert(index, name)
        if name not in children:
            break
        arguments[index] = name
        current = children[name]
        index += 1
    return True
