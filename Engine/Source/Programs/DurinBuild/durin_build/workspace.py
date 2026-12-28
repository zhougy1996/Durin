"""Ordered build membership declared by Durin.dworkspace."""
from collections.abc import Iterable
from pathlib import Path

from .descriptor_context import DescriptorContext
from .json_contract import SCHEMA_DIR, load_json_contract
from .project_config import ProjectDescriptor


class WorkspaceIndex:
    """Ordered projects and ordinary module registrations. No module files are opened."""

    def __init__(self, projects: Iterable[ProjectDescriptor]) -> None:
        self.projects = tuple(projects)
        self._projects: dict[str, ProjectDescriptor] = {}
        self._modules: dict[str, tuple[ProjectDescriptor, str]] = {}
        for project in self.projects:
            key = project.name.casefold()
            previous = self._projects.get(key)
            if previous is not None:
                raise ValueError(
                    f'Duplicate project name "{project.name}" in "{previous.path}" and "{project.path}".'
                )
            self._projects[key] = project
            for name in project.module_dirs:
                key = name.casefold()
                if key in self._modules:
                    owner, registered = self._modules[key]
                    raise ValueError(
                        f'Duplicate module name "{name}" in "{owner.module_path(registered)}" '
                        f'and "{project.module_path(name)}".'
                    )
                self._modules[key] = project, name

    def find_project(self, name: str) -> ProjectDescriptor | None:
        return self._projects.get(name.casefold())

    def find_module_owner(self, name: str, *, exact: bool = False) -> ProjectDescriptor | None:
        """Build references require exact spelling. Name conflicts ignore case."""
        entry = self._modules.get(name.casefold())
        if entry is None or (exact and entry[1] != name):
            return None
        return entry[0]

    def module_path(self, name: str) -> Path:
        entry = self._modules.get(name.casefold())
        if entry is None:
            raise ValueError(f"Module '{name}' not found in any project.")
        project, registered = entry
        return project.module_path(registered)


def load_workspace_manifest(
    root: Path, *, schema_directory: Path = SCHEMA_DIR,
) -> tuple[ProjectDescriptor, ...]:
    return read_workspace_index(root, DescriptorContext(schema_directory=schema_directory)).projects


def read_workspace_index(root: Path, descriptors: DescriptorContext) -> WorkspaceIndex:
    root = root.resolve()
    manifest = root / "Durin.dworkspace"
    data = load_json_contract(
        manifest, label="Workspace descriptor", schema_path=descriptors.schema_directory / "durin-workspace.schema.json",
    )
    entries = []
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
        if any(
            path.parent.is_relative_to(previous) or previous.is_relative_to(path.parent)
            for previous in roots
        ):
            raise ValueError(f'Duplicate or overlapping workspace project: {path}')
        roots.append(path.parent)
        entries.append(project)
    if not entries or entries[0].path != root / "Engine/Engine.dproject":
        raise ValueError("Workspace Projects must begin with Engine/Engine.dproject.")
    index = WorkspaceIndex(entries)
    for project in index.projects:
        if not (project.project_dir / "CMakeLists.txt").is_file():
            raise ValueError(f'Project CMakeLists.txt was not found: {project.project_dir}')
    return index
