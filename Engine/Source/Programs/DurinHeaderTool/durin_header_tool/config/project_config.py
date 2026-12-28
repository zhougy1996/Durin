"""DHT project loading and per-invocation module ownership."""
from pathlib import Path

from durin_build.descriptor_context import DescriptorContext
from durin_build.project_config import ProjectDescriptor
from durin_build.workspace import WorkspaceIndex


def read_project_descriptor(path: Path, *, descriptors: DescriptorContext | None = None) -> ProjectDescriptor:
    if descriptors is None:
        descriptors = DescriptorContext()
    return descriptors.load_project(path)


WORKSPACE = WorkspaceIndex(())


def get_project_config(project_name: str) -> ProjectDescriptor:
    project = WORKSPACE.find_project(project_name)
    if project is None or project.name != project_name:
        raise ValueError(f"Project '{project_name}' was not supplied to DHT.")
    return project


def find_module_owner(module_name: str) -> ProjectDescriptor | None:
    return WORKSPACE.find_module_owner(module_name, exact=True)


def find_module(module_name: str) -> str:
    owner = find_module_owner(module_name)
    if owner is None:
        raise ValueError(f"Module '{module_name}' not found in any project.")
    return owner.name
