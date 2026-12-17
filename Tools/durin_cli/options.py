from .specification import argument


COLOR = argument(
    "--color",
    group="advanced options",
    choices=("auto", "always", "never"),
    default="auto",
    help="ANSI color policy (default: auto; honors NO_COLOR)",
)

DRY_RUN = argument(
    "--dry-run", action="store_true",
    help="preview the action instead of applying it (default: execute)",
)
