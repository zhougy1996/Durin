"""Transport and report handling for native tools with captured stdout."""

from __future__ import annotations

import io
import json
from pathlib import Path
from typing import Any, TextIO

from .build.errors import BuildToolError
from .build.models import OutputMode
from .build.output import BuildOutput
from .errors import DevToolError
from .json_contract import parse_json_contract
from .runtime_program import (
    ExecutableDescription, RuntimeProcessPolicy, invoke_runtime_program,
    locate_executable, resolve_project, select_runtime,
)

ASSET_EXECUTABLE = ExecutableDescription("Asset maintenance", "DurinAssetTool", "DurinAssetTool")


def select_host(namespace, repository):
    return select_runtime(repository, profile_name=getattr(namespace, "profile", None) or "",
                          preset_name=getattr(namespace, "preset", None) or "")


def asset_inputs(namespace, selection, executable_resolver):
    repository = selection.repository
    executable = (executable_resolver(namespace, repository.root) if executable_resolver
                  else locate_executable(selection, ASSET_EXECUTABLE))
    project = getattr(namespace, "project_path", None) or repository.config.paths.default_game_project
    return executable, resolve_project(repository, Path(project))


def capture(selection, description, arguments, *, stderr, interruption_message,
            command_runner=None, executable=None, report_on_failure=False, heartbeat=True) -> str | None:
    """Return None on interruption. Only some tools emit a report on nonzero exit."""
    try:
        return invoke_runtime_program(
            selection, description, arguments,
            output=BuildOutput(color="never", output_mode=OutputMode.COMPACT, stdout=io.StringIO(), stderr=stderr),
            policy=RuntimeProcessPolicy(interruption_message=interruption_message,
                                        show_heartbeat=heartbeat, capture_output=True),
            executable_override=executable, command_runner=command_runner,
        )
    except BuildToolError as error:
        if error.exit_code == 130:
            print(interruption_message, file=stderr)
            return None
        diagnostic = error.output_excerpt
        if report_on_failure:
            output = diagnostic
            if error.log_path is not None and error.log_path.is_file():
                output = error.log_path.read_text(encoding="utf-8")
            # Startup failures can precede the tool's structured report.
            if output.lstrip().startswith("{"):
                return output
            diagnostic = diagnostic or output
        if diagnostic:
            print(diagnostic, file=stderr)
        raise


def read_report(output: str, *, label: str, tool: str, schema: str) -> dict[str, Any]:
    return parse_json_contract(output, label=label, source=f"from {tool}",
                               schema_path=Path(__file__).resolve().parents[1] / "schemas" / schema)


def package_report(output: str, *, label: str, schema: str) -> dict[str, Any]:
    report = read_report(output, label=label, tool="DurinAssetTool", schema=schema)
    previous = ""
    for package in report["packages"]:
        path = package["packagePath"]
        if path < previous:
            raise DevToolError(f"{label} package order is not deterministic.")
        previous = path
    return report


def print_json(report: dict[str, Any], stdout: TextIO) -> None:
    print(json.dumps(report, separators=(",", ":"), ensure_ascii=False), file=stdout)
