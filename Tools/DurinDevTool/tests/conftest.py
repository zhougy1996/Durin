from __future__ import annotations

import sys
from pathlib import Path


DEV_TOOL_ROOT = Path(__file__).resolve().parents[1]

for root in (DEV_TOOL_ROOT.parent, DEV_TOOL_ROOT):
    if str(root) not in sys.path:
        sys.path.insert(0, str(root))
