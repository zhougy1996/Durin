"""Shared argument and output helpers for DBT commands."""
import argparse
from pathlib import Path
import sys


def required_paths(parser: argparse.ArgumentParser, *names: str) -> None:
    for name in names:
        parser.add_argument(f"--{name}", type=Path, required=True)


def emit_cmake_plan(template: Path, content: str, dependencies: list[str]) -> int:
    from ..file_utils import write_if_changed

    write_if_changed(template, content)
    sys.stdout.buffer.write(";".join(dependencies).encode("utf-8"))
    return 0
