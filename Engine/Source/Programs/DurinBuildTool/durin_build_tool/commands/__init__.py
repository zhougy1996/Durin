"""Shared argument and output helpers for DBT commands."""
import argparse
from pathlib import Path
import sys


def required_paths(parser: argparse.ArgumentParser, *names: str) -> None:
    for name in names:
        parser.add_argument(f"--{name}", type=Path, required=True)


def emit_cmake_plan(template: Path, content: str, dependencies: list[str]) -> int:
    if not template.exists() or template.read_text(encoding="utf-8") != content:
        template.write_text(content, encoding="utf-8", newline="\n")
    sys.stdout.buffer.write(";".join(dependencies).encode("utf-8"))
    return 0
