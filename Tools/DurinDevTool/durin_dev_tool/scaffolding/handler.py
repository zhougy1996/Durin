from __future__ import annotations

import argparse
from pathlib import Path

from rich.console import Console
from rich.markup import escape

from ..workspace.descriptors import descriptor_schema_directory
from ..context import CommandIO, RepositoryContext
from ..display import color_enabled
from ..errors import DevToolError
from .models import CreationRequest, LinkType, ModuleCreationRequest, ModuleKind, ProjectCreationRequest
from .planning import plan_module_creation, plan_project_creation
from .templates import TemplateRenderer
from .transaction import execute_plan


def request_from_namespace(namespace: argparse.Namespace) -> CreationRequest:
    if namespace.create_command == "project":
        return ProjectCreationRequest(
            create_name=namespace.create_name,
            destination_path=namespace.destination_path,
            dry_run=namespace.dry_run,
        )
    return ModuleCreationRequest(
        create_name=namespace.create_name,
        project_path=namespace.project_path,
        destination_path=namespace.destination_path,
        module_kind=ModuleKind(namespace.module_kind),
        link_type=LinkType(namespace.link_type),
        pch=namespace.pch,
        public_dependencies=tuple(namespace.public_dependencies or ()),
        private_dependencies=tuple(namespace.private_dependencies or ()),
        optional_public_dependencies=tuple(namespace.optional_public_dependencies or ()),
        optional_private_dependencies=tuple(namespace.optional_private_dependencies or ()),
        enablements=None if namespace.enablements is None else tuple(namespace.enablements),
        dry_run=namespace.dry_run,
    )


def execute_create_request(
    request: CreationRequest,
    command_io: CommandIO,
    *,
    repository: RepositoryContext,
    root: Path,
) -> None:
    renderer = TemplateRenderer(repository.resolve(repository.config.paths.scaffolding_templates))
    schema_directory = descriptor_schema_directory(repository)
    if isinstance(request, ProjectCreationRequest):
        plan = plan_project_creation(request, root, renderer=renderer, schema_directory=schema_directory)
        message = f'Created project "{request.create_name}" at "{request.destination_path}".'
    else:
        plan = plan_module_creation(request, root, renderer=renderer, schema_directory=schema_directory)
        message = f'Created module "{request.create_name}" in "{request.project_path}".'

    color = color_enabled(command_io.color, command_io.stdout)
    console = Console(file=command_io.stdout, force_terminal=color, highlight=False)
    if request.dry_run:
        console.print(plan.format(plain=not color), markup=color, soft_wrap=True)
        return
    execute_plan(plan)
    console.print(f"[green]success[/green]  {escape(message)}", soft_wrap=True)


def run(
    namespace: argparse.Namespace,
    *,
    repository_context: RepositoryContext,
    command_io: CommandIO,
    **_kwargs: object,
) -> int:
    try:
        execute_create_request(
            request_from_namespace(namespace), command_io,
            repository=repository_context, root=repository_context.root,
        )
    except (DevToolError, OSError) as exc:
        command_io.error(f"Error: {exc}")
        return 1
    return 0
