from __future__ import annotations

from durin_cli.options import COLOR, DRY_RUN
from .specification import argument


PROFILE = argument("--profile", group="advanced options", help="host build profile")
PRESET = argument("--preset", help="full preset name or number from presets")
CONTEXT_ARGUMENTS = (PROFILE, PRESET)
DISPLAY_ARGUMENTS = (COLOR,)

REPORT_FORMAT = argument(
    "--format", dest="output_format", choices=("terminal", "json"),
    default="terminal", help="result format (default: terminal)",
)
