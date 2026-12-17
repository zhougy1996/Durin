"""Explicit-root offline cache maintenance; format the native bounded report."""
from __future__ import annotations

import argparse
from pathlib import Path
from typing import TextIO

from . import native_client as client
from .context import RepositoryContext
from .errors import DevToolError
from .runtime_program import ExecutableDescription

EXECUTABLE = ExecutableDescription("DDC maintenance", "DurinCacheTool", "DurinCacheTool")


def run(namespace: argparse.Namespace, *, repository_context: RepositoryContext,
        stdout: TextIO, stderr: TextIO, command_runner=None, **_kwargs) -> int:
    # Preserve symbolic links for the native containment check.
    root = (repository_context.root / namespace.root).absolute()
    arguments = [namespace.operation, f"--root={root}"]
    for flag in ("max-entries", "max-file-bytes", "max-read-bytes", "max-working-bytes"):
        value = getattr(namespace, flag.replace("-", "_"))
        if value is not None:
            if value <= 0:
                raise DevToolError("Cache limits must be positive.")
            arguments.append(f"--{flag}={value}")
    output = client.capture(
        client.select_host(namespace, repository_context), EXECUTABLE, arguments,
        stderr=stderr, interruption_message="Cache maintenance canceled; rerun to continue.",
        heartbeat=False, command_runner=command_runner,
    )
    if output is None:
        return 130
    report = client.read_report(output, label="DDC maintenance report", tool="DurinCacheTool",
                                schema="cache-maintenance-v1.schema.json")
    if report["operation"] != namespace.operation or Path(report["root"]) != root:
        raise DevToolError("DDC maintenance report does not match the requested operation/root.")
    if namespace.output_format == "json":
        client.print_json(report, stdout)
    elif not report["complete"]:
        print(report.get("diagnostic", "Cache maintenance failed."), file=stderr)
    else:
        print(f"Cache {namespace.operation}: {report['root']}", file=stdout)
        print(f"Records: {report['recordFiles']} files / {report['recordBytes']} bytes; "
              f"values: {report['valueFiles']} files / {report['valueBytes']} bytes.", file=stdout)
        print(f"Verified: {report['verifiedFiles']}; invalid: {report['invalidFiles']}; "
              f"missing: {report['missingValues']}; unsupported: {report['unsupportedFiles']}; "
              f"removed: {report['removedFiles']} files / {report['removedBytes']} bytes; "
              f"unrelated root entries retained: {report['otherRootEntries']}.", file=stdout)
        for diagnostic in report["diagnostics"]:
            print(f"  {diagnostic}", file=stdout)
    return 0 if report["complete"] and report["valid"] else 1
