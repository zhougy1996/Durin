"""Durin's repository-local developer tool."""

import sys
from pathlib import Path

# Make sibling repository tools available from launchers and package imports.
_tools = Path(__file__).resolve().parents[2]
for _root in (_tools, _tools.parent / "Engine/Source/Programs/DurinBuild"):
    if str(_root) not in sys.path:
        sys.path.insert(0, str(_root))

from .cli import main

__all__ = ["main"]
