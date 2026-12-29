import argparse
from pathlib import Path
import sys

from . import required_paths


def register(commands) -> None:
    plan = commands.add_parser("game-receipt-inputs", help="emit the Game receipt specification for CMake")
    plan.add_argument("--graph", type=Path, required=True, help="configured target facts in TSV format")
    plan.set_defaults(handler=_game_receipt_inputs)

    receipt = commands.add_parser("target-receipt", help="publish a completed Game target receipt")
    required_paths(receipt, "inputs", "workspace", "artifacts", "project", "catalog", "output")
    receipt.add_argument("--engine-receipt", type=Path, help="completed Engine prerequisite from this build graph")
    receipt.set_defaults(handler=_target_receipt)


def _game_receipt_inputs(args: argparse.Namespace) -> int:
    from ..game_receipt_inputs import assemble

    sys.stdout.buffer.write(assemble(args.graph).encode("utf-8"))
    return 0


def _target_receipt(args: argparse.Namespace) -> int:
    from ..target_receipt import publish

    publish(args.inputs, args.workspace, args.artifacts, args.project, args.catalog, args.output, args.engine_receipt)
    return 0
