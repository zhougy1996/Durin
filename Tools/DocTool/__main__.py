"""Run repository documentation commands without loading DevTool."""

import argparse
from pathlib import Path
import sys
from typing import TextIO

TOOLS = Path(__file__).resolve().parent.parent
if not __package__:
    sys.path.insert(0, str(TOOLS))

from DocTool import DocToolError
from durin_cli.parser import configure_parser, normalize_subcommands
from DocTool.commands import command_spec


class DocToolParser(argparse.ArgumentParser):
    def __init__(self, *args, **kwargs):
        super().__init__(*args, allow_abbrev=False, **kwargs)

    def error(self, message: str) -> None:
        raise DocToolError(f"{message}\nRun 'DocTool --help' for command usage.")


def parse(arguments: list[str]) -> argparse.Namespace:
    spec = command_spec()
    parser = DocToolParser(prog="DocTool", description=spec.summary)
    configure_parser(parser, spec)
    args = list(arguments)
    normalize_subcommands(spec, args)
    return parser.parse_args(args)


def run(arguments: list[str], *, repository_root: Path, stdout: TextIO, stderr: TextIO) -> int:
    namespace = parse(arguments)
    from DocTool.handler import CommandContext

    try:
        context = CommandContext(repository_root.resolve(), stdout, stderr)
        return namespace._command_spec.load_handler()(namespace, context)
    except (OSError, ValueError) as exc:
        raise DocToolError(str(exc)) from exc


def main(arguments: list[str]) -> int:
    try:
        return run(arguments, repository_root=TOOLS.parent, stdout=sys.stdout, stderr=sys.stderr)
    except (DocToolError, OSError) as exc:
        print(f"Error: {exc}", file=sys.stderr)
        return 1
    except KeyboardInterrupt:
        print("Cancelled.", file=sys.stderr)
        return 130


if __name__ == "__main__":
    for stream in (sys.stdin, sys.stdout, sys.stderr):
        if hasattr(stream, "reconfigure"):
            stream.reconfigure(encoding="utf-8")
    raise SystemExit(main(sys.argv[1:]))
