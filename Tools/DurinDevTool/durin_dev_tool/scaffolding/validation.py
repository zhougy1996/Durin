from __future__ import annotations

import re

from ..workspace.descriptors import WorkspaceDescriptors
from ..errors import DevToolError
from .models import CreationRequest, ProjectCreationRequest


CPP_IDENTIFIER_PATTERN = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def validate_create_request(request: CreationRequest, workspace: WorkspaceDescriptors) -> None:
    kind = "project" if isinstance(request, ProjectCreationRequest) else "module"
    if not CPP_IDENTIFIER_PATTERN.fullmatch(request.create_name):
        raise DevToolError(
            f'Create {kind} name "{request.create_name}" must be a valid C++ identifier.'
        )
    if isinstance(request, ProjectCreationRequest):
        if workspace.find_project(request.create_name) is not None:
            raise DevToolError(f'Project name "{request.create_name}" already exists.')
        if workspace.find_module(request.create_name) is not None:
            raise DevToolError(
                f'Initial module name "{request.create_name}" already exists in the workspace.'
            )
        return
    if request.project_path is None:
        raise DevToolError("create module requires --project <descriptor>.")
    if workspace.find_module(request.create_name) is not None:
        raise DevToolError(f'Module name "{request.create_name}" already exists.')
    project_path = request.project_path
    if not project_path.is_absolute():
        project_path = workspace.root / project_path
    project_path = project_path.resolve()
    if project_path.suffix.casefold() != ".dproject":
        raise DevToolError(f'Project descriptor must use the .dproject extension: "{project_path}".')
    if all(project.path != project_path for project in workspace.projects):
        raise DevToolError(f'Project descriptor is not registered in the workspace: "{project_path}".')

    dependencies = (
        request.private_dependencies
        + request.public_dependencies
        + request.optional_private_dependencies
        + request.optional_public_dependencies
    )
    seen_dependencies: set[str] = set()
    for dependency in dependencies:
        if dependency.casefold() in seen_dependencies:
            raise DevToolError(
                f'Module "{request.create_name}" specifies dependency "{dependency}" more than once.'
            )
        seen_dependencies.add(dependency.casefold())
        if dependency.casefold() == request.create_name.casefold():
            raise DevToolError(f'Module "{request.create_name}" cannot depend on itself.')
        if workspace.find_module(dependency) is None:
            raise DevToolError(
                f'Module "{request.create_name}" depends on missing module "{dependency}".'
            )
    enablements = request.effective_enablements
    folded_enablements = [enablement.casefold() for enablement in enablements]
    if len(set(folded_enablements)) != len(folded_enablements):
        raise DevToolError("Module enablement targets must not be repeated.")
    if "none" in folded_enablements and len(enablements) != 1:
        raise DevToolError('Module enablement "none" cannot be combined with other targets.')
    runtime_variants = {name.casefold() for name in workspace.runtime_variants}
    for enablement in enablements:
        if enablement.casefold() in {"none", "base"}:
            continue
        if enablement.casefold() not in runtime_variants:
            raise DevToolError(
                f'Enablement runtime variant "{enablement}" does not exist in the workspace.'
            )
