import argparse
from pathlib import Path


def register(commands) -> None:
    registry = commands.add_parser("native-test-registry", help="validate native tests and publish the DevTool registry")
    registry.add_argument("--records", type=Path, required=True, help="CMake declaration TSV")
    registry.add_argument("--output", type=Path, required=True, help="registry JSON destination")
    registry.add_argument("--source-dir", required=True)
    registry.add_argument("--binary-dir", required=True)
    registry.add_argument("--preset", default="", help="defaults to the binary directory name")
    registry.set_defaults(handler=_native_test_registry)


def _native_test_registry(args: argparse.Namespace) -> int:
    from ..native_test_registry import publish

    publish(args.records, args.output, args.source_dir, args.binary_dir, args.preset)
    return 0
