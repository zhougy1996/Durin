"""Durin's repository-local developer tool."""

import sys
from pathlib import Path

# Make sibling repository tools available from launchers and package imports.
_tools = str(Path(__file__).resolve().parents[2])
if _tools not in sys.path:
    sys.path.insert(0, _tools)

from .cli import main

__all__ = ["main"]
