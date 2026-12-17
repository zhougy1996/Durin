from pathlib import Path

from .common_specs import COLOR, DRY_RUN
from .specification import CommandSpec, argument


HANDLER = "durin_dev_tool.scaffolding.handler:run"

CREATE_MODULE = CommandSpec(
    "module", "create and register a module", HANDLER,
    arguments=(
        argument("create_name", metavar="NAME"),
        argument("--project", dest="project_path", type=Path, required=True),
        argument("--path", dest="destination_path", type=Path, default=None),
        argument("--kind", dest="module_kind", choices=("runtime", "editor", "developer"), default="runtime"),
        argument("--link", dest="link_type", choices=("shared", "static"), default="shared"),
        argument("--pch", default=""),
        argument("--public-deps", dest="public_dependencies", nargs="+", action="extend", default=None, metavar="MODULE"),
        argument("--deps", dest="private_dependencies", nargs="+", action="extend", default=None, metavar="MODULE", help="private module dependencies"),
        argument("--optional-public-deps", dest="optional_public_dependencies", nargs="+", action="extend", default=None, metavar="MODULE"),
        argument("--optional-deps", dest="optional_private_dependencies", nargs="+", action="extend", default=None, metavar="MODULE", help="optional private module dependencies"),
        argument("--enable", dest="enablements", action="append", default=None),
        DRY_RUN,
        COLOR,
    ),
    required_modules=("rich", "jsonschema"),
    usage="%(prog)s NAME --project PROJECT [options]",
    epilog="Examples:\n  DevTool create module Gameplay --project Sandbox/Sandbox.dproject --deps Core Engine\n  DevTool create module Gameplay --project Sandbox/Sandbox.dproject --deps Core Engine --dry-run",
)
CREATE_PROJECT = CommandSpec(
    "project", "create and register a workspace project", HANDLER,
    arguments=(
        argument("create_name", metavar="NAME"),
        argument("--path", dest="destination_path", type=Path, required=True),
        DRY_RUN,
        COLOR,
    ),
    required_modules=("rich", "jsonschema"),
)

COMMAND_SPEC = CommandSpec(
    "create", "create a module or workspace project",
    subcommands=(CREATE_MODULE, CREATE_PROJECT),
    help_group="Workspace",
)
