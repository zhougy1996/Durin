import argparse

from . import required_paths


def register(commands) -> None:
    cook = commands.add_parser("cook-compatibility", help="generate the shared Editor and Game Cook digest and header")
    required_paths(cook, "workspace", "inputs", "output", "header", "depfile")
    cook.set_defaults(handler=_cook_compatibility)


def _cook_compatibility(args: argparse.Namespace) -> int:
    from ..cook_compatibility import generate

    generate(args.workspace, args.inputs, args.output, args.header, args.depfile)
    return 0
