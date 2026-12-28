"""Internal build tool command line. Reserve stdout for command results."""
import argparse
import json
from pathlib import Path
import sys

from .commands import cook, export_component, game_receipt, native_tests, plugin_inventory, workspace


def _info(args: argparse.Namespace) -> int:
    print(json.dumps({
        "tool": "DurinBuildTool",
        "packageDir": str(Path(__file__).resolve().parent),
        "python": sys.executable,
        "pythonVersion": sys.version.split()[0],
    }))
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(prog="DurinBuildTool", description="Durin engine build tools")
    commands = parser.add_subparsers(dest="command", required=True)
    info = commands.add_parser("info", help="report the active package and Python interpreter as JSON")
    info.set_defaults(handler=_info)
    workspace.register(commands)
    native_tests.register(commands)
    game_receipt.register(commands)
    cook.register(commands)
    export_component.register(commands)
    plugin_inventory.register(commands)

    args = parser.parse_args(argv)
    try:
        return args.handler(args)
    except (OSError, ValueError) as exc:
        print(f"DurinBuildTool: {exc}", file=sys.stderr)
        return 1
