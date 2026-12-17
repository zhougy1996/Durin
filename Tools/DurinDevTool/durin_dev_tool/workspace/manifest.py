"""Workspace membership shared by CMake and DevTool."""

from __future__ import annotations

import sys
from pathlib import Path

if __package__ in {None, ""}:
    sys.path.insert(0, str(Path(__file__).resolve().parents[2]))

from durin_dev_tool.workspace.descriptors import ProjectDescriptor, load_project_descriptor
from durin_dev_tool.errors import DevToolError
from durin_dev_tool.json_contract import JsonContractError, load_json_contract


SCHEMAS = Path(__file__).resolve().parents[4] / "Engine/Source/Programs/DurinHeaderTool/schemas"


def load_workspace_manifest(
    root: Path, *, schema_directory: Path = SCHEMAS,
) -> tuple[ProjectDescriptor, ...]:
    root = root.resolve()
    manifest = root / "Durin.dworkspace"
    try:
        data = load_json_contract(manifest, label="Workspace descriptor",
                                  schema_path=schema_directory / "durin-workspace.schema.json")
    except JsonContractError as error:
        raise DevToolError(str(error)) from error
    entries = []
    names: set[str] = set()
    roots: list[Path] = []
    for relative in data["Projects"]:
        path = (root / relative).resolve()
        if Path(relative).is_absolute() or not path.is_relative_to(root):
            raise DevToolError(f'Workspace project must stay inside "{root}": {relative}')
        if any(c in path.as_posix() for c in (';', '\n', '\r', '$', '"', ']')):
            raise DevToolError(f'Unsupported CMake characters in project path: {path}')
        project = load_project_descriptor(path, schema_directory=schema_directory)
        if path.name != f"{project.name}.dproject":
            raise DevToolError(f'Project descriptor must be named {project.name}.dproject: {path}')
        if project.name.casefold() in names or any(
            path.parent.is_relative_to(previous) or previous.is_relative_to(path.parent)
            for previous in roots
        ):
            raise DevToolError(f'Duplicate or overlapping workspace project: {path}')
        if not (path.parent / "CMakeLists.txt").is_file():
            raise DevToolError(f'Project CMakeLists.txt was not found: {path.parent}')
        names.add(project.name.casefold())
        roots.append(path.parent)
        entries.append(project)
    if not entries or entries[0].path != root / "Engine/Engine.dproject":
        raise DevToolError("Workspace Projects must begin with Engine/Engine.dproject.")
    return tuple(entries)


def write_cmake(root: Path, output: Path) -> None:
    projects = load_workspace_manifest(root)
    lines = ["set(DURIN_WORKSPACE_PROJECT_FILES"]
    lines += [f'  "{p.path.as_posix()}"' for p in projects]
    lines += [")", "set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DURIN_WORKSPACE_PROJECT_FILES})"]
    output.write_text("\n".join(lines) + "\n", encoding="utf-8")


if __name__ == "__main__":
    write_cmake(Path(sys.argv[1]).resolve(), Path(sys.argv[2]))
