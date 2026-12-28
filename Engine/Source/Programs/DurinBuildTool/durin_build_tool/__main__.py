"""Support module execution and absolute-path invocation from CMake and Ninja."""
from pathlib import Path
import sys

if not __package__:
    sys.path.insert(0, str(Path(__file__).resolve().parent.parent))

from durin_build_tool.cli import main


if __name__ == "__main__":
    raise SystemExit(main())
