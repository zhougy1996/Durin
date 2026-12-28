from __future__ import annotations

from dataclasses import dataclass
from pathlib import Path
from typing import Iterable, Sequence

from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR, JsonContractError as BuildJsonContractError
from durin_build.module_config import ModuleDescriptor
from durin_build.plugin_config import declared_plugin_modules
from durin_build.project_config import ProjectDescriptor
from durin_build.workspace import WorkspaceIndex

from ..json_contract import JsonContractError
from ..errors import DevToolError


@dataclass(frozen=True)
class WorkspaceDescriptors:
    root: Path
    index: WorkspaceIndex
    _modules: dict[str, ModuleDescriptor]
    _plugin_modules: dict[str, dict[str, str]]

    @property
    def modules(self) -> tuple[ModuleDescriptor, ...]:
        return tuple(self._modules.values())

    @property
    def projects(self) -> tuple[ProjectDescriptor, ...]:
        return self.index.projects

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
        return self.index.find_project(name)

    def find_module(self, name: str) -> ModuleDescriptor | None:
        return self._modules.get(name.casefold())

    def module_name_taken(self, name: str) -> bool:
        key = name.casefold()
        return key in self._modules or any(key in names for names in self._plugin_modules.values())

    def validate_dependency(self, project: str, module: str, dependency: str) -> None:
        if dependency.casefold() == module.casefold():
            raise DevToolError(f'Module "{module}" cannot depend on itself.')
        if self.index.find_module_owner(dependency, exact=True) is not None:
            return
        registered = self.find_module(dependency)
        spelling = registered.name if registered else self._plugin_modules[project].get(dependency.casefold())
        if spelling == dependency:
            return
        if spelling is not None:
            raise DevToolError(
                f'Module "{module}" references "{dependency}". Use the registered spelling "{spelling}".'
            )
        raise DevToolError(f'Module "{module}" depends on missing module "{dependency}".')


def load_project_descriptor(
    path: Path,
    *,
    schema_directory: Path | None = None,
) -> ProjectDescriptor:
    return read_project_descriptor(DescriptorContext(schema_directory=schema_directory or SCHEMA_DIR), path)


def read_project_descriptor(descriptors: DescriptorContext, path: Path) -> ProjectDescriptor:
    try:
        return descriptors.load_project(path)
    except (OSError, ValueError) as exc:
        raise DevToolError(str(exc)) from exc


def load_module_descriptor(
    path: Path,
    owning_project: str,
    *,
    schema_directory: Path | None = None,
) -> ModuleDescriptor:
    return _load_module(DescriptorContext(schema_directory=schema_directory or SCHEMA_DIR), path, owning_project)


def _load_module(descriptors: DescriptorContext, path: Path, owning_project: str) -> ModuleDescriptor:
    try:
        return descriptors.load_module(path, owning_project)
    except (BuildJsonContractError, FileNotFoundError) as exc:
        raise JsonContractError(str(exc)) from exc
    except ValueError as exc:
        raise DevToolError(str(exc)) from exc


def index_projects(projects: Iterable[ProjectDescriptor]) -> WorkspaceIndex:
    try:
        return WorkspaceIndex(projects)
    except ValueError as exc:
        raise DevToolError(str(exc)) from exc


def load_workspace_descriptors(
    root: Path,
    *,
    project_paths: Sequence[Path] | None = None,
    schema_directory: Path | None = None,
) -> WorkspaceDescriptors:
    descriptors = DescriptorContext(schema_directory=schema_directory or SCHEMA_DIR)
    paths = (
        sorted((path.resolve() for path in project_paths), key=lambda path: str(path).casefold())
        if project_paths is not None
        else sorted(root.resolve().glob("*/*.dproject"), key=lambda path: str(path).casefold())
    )
    index = index_projects(read_project_descriptor(descriptors, path) for path in paths)
    return assemble_workspace_descriptors(root, index, descriptors=descriptors)


def assemble_workspace_descriptors(
    root: Path, index: WorkspaceIndex, *, descriptors: DescriptorContext,
) -> WorkspaceDescriptors:
    modules: dict[str, ModuleDescriptor] = {}
    for project in index.projects:
        for registered_name in project.module_dirs:
            module_path = index.module_path(registered_name)
            module = _load_module(descriptors, module_path, project.name)
            if module.name != registered_name:
                raise DevToolError(
                    f'Module descriptor "{module.path}" declares "{module.name}" but project '
                    f'"{project.name}" registers it as "{registered_name}".'
                )
            modules[registered_name.casefold()] = module
    plugin_modules = {}
    for project in index.projects:
        try:
            names = declared_plugin_modules(root / "Engine", project, descriptor_context=descriptors)
        except (OSError, ValueError) as exc:
            raise DevToolError(str(exc)) from exc
        for name in names:
            if index.find_module_owner(name) is not None:
                raise DevToolError(f'Plugin module "{name}" conflicts with a registered workspace module.')
        plugin_modules[project.name] = {name.casefold(): name for name in names}
    workspace = WorkspaceDescriptors(root.resolve(), index, modules, plugin_modules)
    _validate_workspace_references(workspace)
    return workspace


def _validate_workspace_references(workspace: WorkspaceDescriptors) -> None:
    for project in workspace.projects:
        try:
            project.validate_all_root_modules()
        except ValueError as exc:
            raise DevToolError(str(exc)) from exc
    for module in workspace.modules:
        for dependency in module.dependencies:
            workspace.validate_dependency(module.owning_project, module.name, dependency)
