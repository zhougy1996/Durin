from __future__ import annotations

import argparse
from pathlib import Path
from typing import TextIO

from ..context import CommandIO, RepositoryContext

from .errors import BuildToolError
from .models import Action, OutputMode
from .operations import execute_request
from .requests import (
    BaseRequest,
    BuildRequest,
    ConfigureRequest,
    LocationRequest,
    NativeTestRequest,
    OutputOptions,
    PurgeRequest,
    RebuildRequest,
    RequestContext,
    RunRequest,
    SimpleRequest,
)


def namespace_value(
    namespace: argparse.Namespace,
    name: str,
    default: object,
) -> object:
    value = getattr(namespace, name, default)
    return default if value is None else value


def request_from_namespace(namespace: argparse.Namespace) -> BaseRequest:
    action = Action(namespace.build_action)
    selected_preset = str(namespace_value(namespace, "selected_preset", ""))
    context = RequestContext(
        profile=str(namespace_value(namespace, "profile", "")),
        preset=selected_preset or str(namespace_value(namespace, "preset", "")),
        cmake=str(namespace_value(namespace, "cmake", "")),
        environment_setup=str(
            namespace_value(namespace, "environment_setup", "")
        ),
        jobs=namespace_value(namespace, "jobs", None),
    )
    output = OutputOptions(
        color=str(namespace_value(namespace, "color", "auto")),
        mode=OutputMode(namespace_value(namespace, "output_mode", OutputMode.AUTO)),
    )
    if action is Action.CONFIGURE:
        return ConfigureRequest(
            context=context,
            output=output,
            fresh=bool(namespace_value(namespace, "fresh", False)),
            defines=tuple(namespace_value(namespace, "defines", ())),
        )
    if action in {Action.BUILD, Action.REBUILD}:
        request_type = BuildRequest if action is Action.BUILD else RebuildRequest
        target = str(namespace_value(namespace, "target", "all"))
        additional = namespace_value(namespace, "additional_targets", ())
        return request_type(
            context=context,
            output=output,
            target=target,
            additional_targets=tuple(name for name in dict.fromkeys(additional) if name != target),
        )
    if action is Action.TEST:
        positional_selection = str(namespace_value(namespace, "selection", ""))
        selectors = namespace_value(namespace, "selectors", ())
        listing = positional_selection == "list"
        positional_filter = ""
        if listing or any(mark in name for name in selectors for mark in ".*?:/"):
            if len(selectors) > 1:
                raise BuildToolError("Use one list query or one case filter for a single target.")
            positional_filter = selectors[0] if selectors else ""
            selectors = ()
        if listing and namespace_value(namespace, "timeout", None) is not None:
            raise BuildToolError("--timeout requires test execution.")
        report_path = namespace_value(namespace, "report", None)
        return NativeTestRequest(
            context=context,
            output=output,
            target="" if listing else positional_selection,
            additional_targets=tuple(name for name in dict.fromkeys(selectors) if name != positional_selection),
            test_filter="" if listing else positional_filter,
            test_operation="list" if listing else "run",
            test_query=positional_filter if listing else "",
            test_isolate=bool(namespace_value(namespace, "isolate", False)),
            test_parallel_jobs=namespace_value(namespace, "test_jobs", None),
            test_report_enabled=report_path is not None,
            test_report_path=report_path if isinstance(report_path, Path) else None,
            test_timeout_seconds=int(namespace_value(namespace, "timeout", 300)),
        )
    if action is Action.RUN:
        run_arguments = tuple(namespace_value(namespace, "run_arguments", ()) or ())
        if run_arguments:
            if run_arguments[0] != "--":
                raise BuildToolError("Pass application arguments after 'run --'.")
            run_arguments = run_arguments[1:]
        return RunRequest(
            context=context,
            output=output,
            project_path=namespace_value(namespace, "project_path", None),
            run_arguments=run_arguments,
        )
    if action is Action.PURGE:
        return PurgeRequest(
            context=context,
            output=output,
            all_presets=bool(namespace_value(namespace, "all_presets", False)),
            yes=bool(namespace_value(namespace, "yes", False)),
        )
    if action in {Action.PATH, Action.OPEN}:
        return LocationRequest(
            context=context,
            output=output,
            action=action,
            location=str(namespace_value(namespace, "location", "")),
            all_locations=bool(
                namespace_value(namespace, "all_locations", False)
            ),
        )
    return SimpleRequest(context=context, output=output, action=action)


def run(
    namespace: argparse.Namespace,
    *,
    registry: object,
    repository_root: Path,
    stdout: TextIO,
    stderr: TextIO,
    repository_context: RepositoryContext | None = None,
    command_io: CommandIO | None = None,
    session_state: dict[str, object] | None = None,
) -> int:
    del registry, command_io
    repository = repository_context or RepositoryContext.load(repository_root)
    request = request_from_namespace(namespace)
    return execute_request(
        request,
        stdout=stdout,
        stderr=stderr,
        session_state=session_state,
        repository_context=repository,
    )
