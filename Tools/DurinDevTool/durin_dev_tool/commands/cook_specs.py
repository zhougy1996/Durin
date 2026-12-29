from __future__ import annotations

from pathlib import Path

from .common_specs import CONTEXT_ARGUMENTS, DRY_RUN, REPORT_FORMAT
from .specification import CommandSpec, argument


COMMAND_SPEC = CommandSpec(
    "cook",
    "publish a deterministic project Cook generation",
    "durin_dev_tool.cook:run",
    required_modules=("rich", "jsonschema"),
    help_group="Assets",
    usage="%(prog)s --output-dir PATH [options]",
    epilog="Examples:\n  DevTool cook --output-dir Saved/Cooked\n  DevTool cook --output-dir Saved/MacCook --target macos --dry-run",
    arguments=CONTEXT_ARGUMENTS
    + (
        argument(
            "--project",
            dest="project_path",
            type=Path,
            default=None,
            help="project descriptor (defaults to the configured game project)",
        ),
        argument(
            "--output-dir",
            dest="output_path",
            type=Path,
            required=True,
            help="absolute or repository-relative Cook output root",
        ),
        argument("--configuration", choices=("Debug", "Release"), default=None, help="target Game configuration, independent of Cook host"),
        argument("--content-only", action="store_true", help="Cook reusable content without a Game receipt (requires --configuration)"),
        argument("--target-receipt", type=Path, default=None, help="explicit completed Game receipt"),
        argument("--explain-package", metavar="PACKAGE", help="report this package's selection chain and incremental inputs"),
        argument("--target", choices=("win64", "macos"), default=None, help="Cook platform (default: selected build profile's platform)"),
        argument(
            "--root",
            dest="roots",
            action="append",
            default=[],
            metavar="PACKAGE",
            help="explicit root package; repeat to add roots",
        ),
        argument(
            "--no-incremental",
            action="store_true",
            help="capture every selected package instead of accepting Cook hits",
        ),
        DRY_RUN,
        REPORT_FORMAT,
    ),
)
