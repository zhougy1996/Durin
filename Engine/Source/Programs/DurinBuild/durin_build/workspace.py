"""Ordered build membership declared by Durin.dworkspace."""
from pathlib import Path

from .descriptor_context import DescriptorContext
from .json_contract import SCHEMA_DIR, load_json_contract
from .project_config import ProjectDescriptor


def load_workspace_manifest(
    root: Path, *, schema_directory: Path = SCHEMA_DIR,
) -> tuple[ProjectDescriptor, ...]:
    return read_workspace_manifest(root, DescriptorContext(schema_directory=schema_directory))


def read_workspace_manifest(root: Path, descriptors: DescriptorContext) -> tuple[ProjectDescriptor, ...]:
    root = root.resolve()
    manifest = root / "Durin.dworkspace"
    data = load_json_contract(
        manifest, label="Workspace descriptor", schema_path=descriptors.schema_directory / "durin-workspace.schema.json",
    )
    entries = []
    names: set[str] = set()
    roots: list[Path] = []
    for relative in data["Projects"]:
        path = (root / relative).resolve()
        if Path(relative).is_absolute() or not path.is_relative_to(root):
            raise ValueError(f'Workspace project must stay inside "{root}": {relative}')
        if any(c in path.as_posix() for c in (';', '\n', '\r', '$', '"', '[', ']')):
            raise ValueError(f'Unsupported CMake characters in project path: {path}')
        project = descriptors.load_project(path)
        if path.name != f"{project.name}.dproject":
            raise ValueError(f'Project descriptor must be named {project.name}.dproject: {path}')
        if project.name.casefold() in names or any(
            path.parent.is_relative_to(previous) or previous.is_relative_to(path.parent)
            for previous in roots
        ):
            raise ValueError(f'Duplicate or overlapping workspace project: {path}')
        if not (path.parent / "CMakeLists.txt").is_file():
            raise ValueError(f'Project CMakeLists.txt was not found: {path.parent}')
        names.add(project.name.casefold())
        roots.append(path.parent)
        entries.append(project)
    if not entries or entries[0].path != root / "Engine/Engine.dproject":
        raise ValueError("Workspace Projects must begin with Engine/Engine.dproject.")
    return tuple(entries)
