from __future__ import annotations

import argparse
from pathlib import Path

from .common_specs import CONTEXT_ARGUMENTS, DISPLAY_ARGUMENTS, COLOR, DRY_RUN, PRESET, PROFILE
from .specification import ArgumentSpec, CommandSpec, argument


CMAKE = argument("--cmake", group="advanced options", help="CMake executable override")
ENVIRONMENT_SETUP = argument("--environment-setup", group="advanced options", help="toolchain environment script override")
JOBS = argument("--jobs", type=int, choices=range(1, 257), metavar="1..256", help="build job limit")
LOG_MODE = argument(
    "--log-mode", dest="output_mode", choices=("auto", "compact", "progress", "full"),
    group="advanced options",
    default=None, help="child log presentation (default: auto)",
)
CHILD_OUTPUT_ARGUMENTS = (COLOR, LOG_MODE)
TOOL_ARGUMENTS = (PROFILE, PRESET, CMAKE, ENVIRONMENT_SETUP, JOBS, COLOR, LOG_MODE)
STATUS_ARGUMENTS = (PROFILE, PRESET, CMAKE, ENVIRONMENT_SETUP, JOBS, COLOR)
BUILD_TARGET = argument("target", nargs="?", default="all", metavar="TARGET", help="CMake target (default: all)")
HANDLER = "durin_dev_tool.build.handler:run"


def build_command(
    name: str,
    summary: str,
    arguments: tuple[ArgumentSpec, ...],
    *,
    action: str | None = None,
    epilog: str = "",
    help_group: str = "Build and run",
    usage: str = "",
) -> CommandSpec:
    return CommandSpec(
        name, summary, HANDLER,
        arguments=arguments,
        required_modules=("rich",),
        defaults=(("build_action", action or name),),
        epilog=epilog,
        help_group=help_group,
        usage=usage,
    )


CREATE_MODULE = build_command(
    "module", "create and register a module",
    (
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
    action="create-module",
    usage="%(prog)s NAME --project PROJECT [options]",
    epilog="Examples:\n  DevTool create module Gameplay --project Sandbox/Sandbox.dproject --deps Core Engine\n  DevTool create module Gameplay --project Sandbox/Sandbox.dproject --deps Core Engine --dry-run",
)
CREATE_PROJECT = build_command(
    "project", "create and register a workspace project",
    (
        argument("create_name", metavar="NAME"),
        argument("--path", dest="destination_path", type=Path, required=True),
        DRY_RUN,
        COLOR,
    ),
    action="create-project",
)

COMMAND_SPECS = (
    build_command("stop", "stop the active build operation", (COLOR,)),
    build_command("presets", "list registered presets", CONTEXT_ARGUMENTS + DISPLAY_ARGUMENTS, help_group="Inspect"),
    build_command("preset", "inspect a preset; select it for later shell commands", (argument("selected_preset", nargs="?", default=""), PROFILE, COLOR), help_group="Inspect"),
    build_command("status", "show build context and toolchain state", STATUS_ARGUMENTS, help_group="Inspect"),
    build_command(
        "path", "print a registered repository location",
        CONTEXT_ARGUMENTS + DISPLAY_ARGUMENTS + (argument("location", nargs="?"), argument("--all", dest="all_locations", action="store_true")),
        help_group="Inspect",
    ),
    build_command("open", "open a registered repository location", CONTEXT_ARGUMENTS + DISPLAY_ARGUMENTS + (argument("location"),), help_group="Inspect"),
    build_command(
        "configure", "configure the selected preset",
        TOOL_ARGUMENTS + (
            argument("--fresh", action="store_true"),
            argument(
                "-D", "--define",
                dest="defines",
                action="append",
                default=[],
                metavar="NAME=VALUE",
                help="set a CMake cache value; may be repeated",
            ),
        ),
    ),
    build_command(
        "build", "build a CMake target", TOOL_ARGUMENTS + (BUILD_TARGET,),
        epilog="Examples:\n  DevTool build Core\n  DevTool build LevelEditor --preset Win64-Release-DurinEditor",
    ),
    build_command("clean", "clean the selected preset", TOOL_ARGUMENTS),
    build_command("recover", "resume an interrupted build incrementally", TOOL_ARGUMENTS),
    build_command(
        "purge", "delete generated build artifacts",
        CONTEXT_ARGUMENTS + DISPLAY_ARGUMENTS + (argument("--all-presets", action="store_true"), argument("--yes", action="store_true")),
    ),
    build_command(
        "rebuild", "clean, configure, and build", TOOL_ARGUMENTS + (BUILD_TARGET,),
        epilog="Example:\n  DevTool rebuild Core",
    ),
    build_command(
        "test", "list, explain, build, and run native-test selections",
        (PROFILE, PRESET, CMAKE, ENVIRONMENT_SETUP, COLOR, LOG_MODE) + (
            argument("selection", nargs="?", default="", metavar="SELECTION", help="target, @set selector, affected, fast-all, all, or list"),
            argument("case_filter", nargs="?", default="", metavar="FILTER", help="GoogleTest Suite.Case filter; query text for test list"),
            argument("--isolate", action="store_true", help="run each case in a separate process (named target or @set; routine mode only)"),
            argument("--test-jobs", type=int, choices=range(1, 257), default=None, metavar="N", help="CTest scheduling slots; does not change isolation or build jobs (default: configured concurrency)"),
            argument("--mode", choices=("stress", "characterization", "qualification"), default="routine", help="opt into a special execution scenario"),
            argument("--report", nargs="?", const=True, type=Path, default=None, metavar="PATH", help="save GoogleTest or CTest JUnit XML and per-case timings in PATH.timings.json (default: preset result directory)"),
            argument("--timeout", type=int, choices=range(0, 86401), default=None, metavar="0..86400", help="direct-process limit or CTest default in seconds (default: 300); 0 omits the limit; CTest TIMEOUT properties take precedence"),
            argument("--base", default="", metavar="REF", help="Git base for test affected (default: current staged, unstaged, and untracked changes)"),
            argument("--explain", action="store_true", help="explain any test selection without building or running"),
        ),
        usage="%(prog)s SELECTION [FILTER] [options]",
        epilog=(
            "Common examples:\n"
            "  DevTool test CoreUtilityTests\n"
            "  DevTool test CoreUtilityTests Suite.Case\n"
            "  DevTool test CoreUtilityTests Suite.Case --explain\n"
            "  DevTool test \"@viewport\" --explain\n"
            "  DevTool test MaterialCompilerTests --isolate --test-jobs 4 --report\n"
            "  DevTool test affected --test-jobs 4 --report\n"
            "  DevTool test affected --base HEAD~1 --explain\n"
            "  DevTool test fast-all\n"
            "  DevTool test \"@viewport\"\n"
            "  DevTool test all"
        ),
    ),
    build_command(
        "run", "run the selected preset's existing application",
        CONTEXT_ARGUMENTS + CHILD_OUTPUT_ARGUMENTS + (
            argument("--project", dest="project_path", type=Path, default=None),
            argument("run_arguments", nargs=argparse.REMAINDER, metavar="ARG", help="application arguments after --"),
        ),
        epilog="Examples:\n  DevTool run\n  DevTool run --project Sandbox/Sandbox.dproject -- --exit-after-ticks=3",
    ),
)

SCAFFOLDING_COMMAND_SPEC = CommandSpec(
    "create", "create a module or workspace project",
    subcommands=(CREATE_MODULE, CREATE_PROJECT),
    help_group="Workspace",
)
