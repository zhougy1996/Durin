"""DurinBuildTool build planning and publication tools."""

import sys
from pathlib import Path

_build = str(Path(__file__).resolve().parents[2] / "DurinBuild")
if _build not in sys.path:
    sys.path.insert(0, _build)
