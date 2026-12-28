import argparse
from pathlib import Path
import sys


def register(commands) -> None:
    workspace = commands.add_parser("workspace-projects", help="emit ordered project paths as a UTF-8 CMake list")
    workspace.add_argument("--root", type=Path, required=True, help="directory containing Durin.dworkspace")
    workspace.set_defaults(handler=_workspace_projects)


def _workspace_projects(args: argparse.Namespace) -> int:
    from durin_build.workspace import load_workspace_manifest

    projects = load_workspace_manifest(args.root)
    # Workspace validation excludes CMake list separators from project paths.
    paths = ";".join(project.path.as_posix() for project in projects)
    sys.stdout.buffer.write(paths.encode("utf-8"))
    return 0
