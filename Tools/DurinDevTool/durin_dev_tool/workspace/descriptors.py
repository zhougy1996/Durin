from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Sequence

from durin_build import project_config
from durin_build.json_contract import SCHEMA_DIR
from durin_build.module_config import MODULE_SCHEMA, ModuleDescriptor
from durin_build.project_config import ProjectDescriptor

from ..json_contract import load_json_contract
from ..errors import DevToolError


@dataclass(frozen=True)
class WorkspaceDescriptors:
    root: Path
    projects: tuple[ProjectDescriptor, ...]
    modules: tuple[ModuleDescriptor, ...]

    @property
    def runtime_variants(self) -> tuple[str, ...]:
        return tuple(
            sorted(
                {
                    runtime_variant
                    for project in self.projects
                    for runtime_variant in project.extra_modules
                },
                key=str.casefold,
            )
        )

    def find_project(self, name: str) -> ProjectDescriptor | None:
        folded = name.casefold()
        return next((project for project in self.projects if project.name.casefold() == folded), None)

    def find_module(self, name: str) -> ModuleDescriptor | None:
        folded = name.casefold()
        return next((module for module in self.modules if module.name.casefold() == folded), None)


def load_project_descriptor(
    path: Path,
    *,
    schema_directory: Path | None = None,
) -> ProjectDescriptor:
    try:
        return project_config.load_project_descriptor(path, schema_directory=schema_directory or SCHEMA_DIR)
    except (OSError, ValueError) as exc:
        raise DevToolError(str(exc)) from exc


def load_module_descriptor(
    path: Path,
    owning_project: str,
    *,
    schema_directory: Path | None = None,
) -> ModuleDescriptor:
    resolved = path.resolve()
    schemas = schema_directory or SCHEMA_DIR
    data = load_json_contract(
        resolved, label="Module descriptor", schema_path=schemas.resolve() / MODULE_SCHEMA,
    )
    try:
        return ModuleDescriptor.from_data(resolved, data, owning_project)
    except ValueError as exc:
        raise DevToolError(str(exc)) from exc


def _reject_duplicate(
    values: Iterable[tuple[str, Path]],
    *,
    label: str,
) -> None:
    known: dict[str, tuple[str, Path]] = {}
    for name, path in values:
        previous = known.get(name.casefold())
        if previous is not None:
            raise DevToolError(
                f'Duplicate {label} name "{name}" in "{previous[1]}" and "{path}".'
            )
        known[name.casefold()] = (name, path)


def load_workspace_descriptors(
    root: Path,
    *,
    project_paths: Sequence[Path] | None = None,
    schema_directory: Path | None = None,
) -> WorkspaceDescriptors:
    schemas = schema_directory or SCHEMA_DIR
    paths = (
        sorted((path.resolve() for path in project_paths), key=lambda path: str(path).casefold())
        if project_paths is not None
        else sorted(root.resolve().glob("*/*.dproject"), key=lambda path: str(path).casefold())
    )
    projects = tuple(
        load_project_descriptor(path, schema_directory=schemas) for path in paths
    )
    return assemble_workspace_descriptors(root, projects, schema_directory=schemas)


def assemble_workspace_descriptors(
    root: Path, projects: tuple[ProjectDescriptor, ...], *, schema_directory: Path,
) -> WorkspaceDescriptors:
    _reject_duplicate(((project.name, project.path) for project in projects), label="project")

    modules: list[ModuleDescriptor] = []
    for project in projects:
        for registered_name in project.module_dirs:
            module_path = project.module_path(registered_name)
            module = load_module_descriptor(
                module_path,
                project.name,
                schema_directory=schema_directory,
            )
            if module.name != registered_name:
                raise DevToolError(
                    f'Module descriptor "{module.path}" declares "{module.name}" but project '
                    f'"{project.name}" registers it as "{registered_name}".'
                )
            modules.append(module)
    _reject_duplicate(((module.name, module.path) for module in modules), label="module")
    workspace = WorkspaceDescriptors(root.resolve(), projects, tuple(modules))
    _validate_workspace_references(workspace)
    return workspace


def _validate_workspace_references(workspace: WorkspaceDescriptors) -> None:
    module_names = {module.name.casefold(): module.name for module in workspace.modules}
    for project in workspace.projects:
        owned = {name.casefold() for name in project.module_dirs}
        for runtime_variant, roots in (
            ("BaseModules", project.base_modules),
            *(
                (name, runtime_variant.modules)
                for name, runtime_variant in project.extra_modules.items()
            ),
        ):
            for module_name in roots:
                if module_name.casefold() not in owned:
                    raise DevToolError(
                        f'Project "{project.name}" enables missing module "{module_name}" '
                        f'in runtime variant "{runtime_variant}".'
                    )
    for module in workspace.modules:
        for dependency in module.dependencies:
            if dependency.casefold() == module.name.casefold():
                raise DevToolError(f'Module "{module.name}" cannot depend on itself.')
            if dependency.casefold() not in module_names:
                raise DevToolError(
                    f'Module "{module.name}" depends on missing module "{dependency}".'
                )
