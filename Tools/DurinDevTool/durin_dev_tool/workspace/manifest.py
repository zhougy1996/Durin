"""Report shared workspace validation errors through DevTool."""
from pathlib import Path

from durin_build import workspace
from durin_build.descriptor_context import DescriptorContext
from durin_build.json_contract import SCHEMA_DIR
from durin_build.project_config import ProjectDescriptor

from ..errors import DevToolError


def load_workspace_manifest(
    root: Path, *, schema_directory: Path = SCHEMA_DIR,
) -> tuple[ProjectDescriptor, ...]:
    return read_workspace_manifest(root, DescriptorContext(schema_directory=schema_directory))


def read_workspace_manifest(root: Path, descriptors: DescriptorContext) -> tuple[ProjectDescriptor, ...]:
    try:
        return workspace.read_workspace_manifest(root, descriptors)
    except (OSError, ValueError) as exc:
        raise DevToolError(str(exc)) from exc
