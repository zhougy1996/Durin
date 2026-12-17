from __future__ import annotations

import argparse
from pathlib import Path

from .common_specs import CONTEXT_ARGUMENTS, DISPLAY_ARGUMENTS, COLOR, PRESET, PROFILE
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
MORE_TARGETS = argument("additional_targets", nargs="*", metavar="TARGET", help="additional CMake targets")
BUILD_TARGET = argument("target", nargs="?", default="all", metavar="TARGET", help="CMake target (default: all)")
HANDLER = "durin_dev_tool.build.handler:run"


def build_command(
    name: str,
    summary: str,
    arguments: tuple[ArgumentSpec, ...],
    *,
    epilog: str = "",
    help_group: str = "Build and run",
    usage: str = "",
) -> CommandSpec:
    return CommandSpec(
        name, summary, HANDLER,
        arguments=arguments,
        required_modules=("rich",),
        defaults=(("build_action", name),),
        epilog=epilog,
        help_group=help_group,
        usage=usage,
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
        "build", "build one or more CMake targets", TOOL_ARGUMENTS + (BUILD_TARGET, MORE_TARGETS),
        epilog="Examples:\n  DevTool build Core RHI\n  DevTool build LevelEditor --preset Win64-Release-DurinEditor",
    ),
    build_command("clean", "clean the selected preset", TOOL_ARGUMENTS),
    build_command("recover", "resume an interrupted build incrementally", TOOL_ARGUMENTS),
    build_command(
        "purge", "delete generated build artifacts",
        CONTEXT_ARGUMENTS + DISPLAY_ARGUMENTS + (argument("--all-presets", action="store_true"), argument("--yes", action="store_true")),
    ),
    build_command(
        "rebuild", "clean, configure, and build", TOOL_ARGUMENTS + (BUILD_TARGET, MORE_TARGETS),
        epilog="Example:\n  DevTool rebuild Core",
    ),
    build_command(
        "test", "list or run native tests",
        (PROFILE, PRESET, CMAKE, ENVIRONMENT_SETUP, COLOR, LOG_MODE) + (
            argument("selection", nargs="?", default="", metavar="SELECTION", help="target, @domain, all, or list"),
            argument("selectors", nargs="*", metavar="TARGET_OR_FILTER", help="additional targets, one GoogleTest Suite.Case filter, or one list query"),
            argument("--isolate", action="store_true", help="run each case in a separate process for one ordinary target"),
            argument("--test-jobs", type=int, choices=range(1, 257), default=None, metavar="N", help="CTest scheduling slots; does not change isolation or build jobs (default: configured concurrency)"),
            argument("--report", nargs="?", const=True, type=Path, default=None, metavar="PATH", help="save GoogleTest or CTest JUnit XML (default: preset result directory)"),
            argument("--timeout", type=int, choices=range(0, 86401), default=None, metavar="0..86400", help="direct-process limit or CTest default in seconds (default: 300); 0 omits the limit; CTest TIMEOUT properties take precedence"),
        ),
        usage="%(prog)s SELECTION [TARGET ... | FILTER] [options]",
        epilog=(
            "Common examples:\n"
            "  DevTool test list viewport\n"
            "  DevTool test CoreUtilityTests CoreFileSystemTests\n"
            "  DevTool test CoreUtilityTests Suite.Case\n"
            "  DevTool test MaterialCompilerTests --isolate --test-jobs 4 --report\n"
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
