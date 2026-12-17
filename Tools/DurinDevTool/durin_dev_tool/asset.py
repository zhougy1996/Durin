"""Authored asset checking and canonical resave commands."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Any, Callable, Mapping, Sequence, TextIO

from . import native_client as client
from .context import RepositoryContext
from .errors import DevToolError

SCHEMA_VERSION = 3


def _render_human(report: Mapping[str, Any], stdout: TextIO) -> None:
    packages: Sequence[Mapping[str, Any]] = report["packages"]
    groups = {
        "Incompatible": [p for p in packages if p["compatibility"] == "Incompatible"],
        "Unsupported": [p for p in packages if p["compatibility"] == "Unsupported"],
        "Failed": [p for p in packages if p["inspection"] == "Failed"],
        "Stale": [p for p in packages if p["freshness"] == "Stale"],
        "Resave recommended": [p for p in packages if p["canonicalizationEvidence"] or p["deprecatedRouteEvidence"]],
    }
    compatible = sum(p["compatibility"] == "Compatible" for p in packages)
    summary = ", ".join(f"{len(items)} {label.lower()}" for label, items in groups.items())
    print(f"Asset compatibility audit: {len(packages)} package(s); {compatible} compatible, {summary}.", file=stdout)
    for label, selected in groups.items():
        if not selected:
            continue
        print(f"\n{label} ({len(selected)}):", file=stdout)
        for package in selected:
            print(f"  {package['packagePath']}", file=stdout)
            for finding in package["findings"]:
                print(
                    f"    [{finding['code']}] {finding['diagnostic']}",
                    file=stdout,
                )
            if label != "Resave recommended":
                continue
            for evidence in package["canonicalizationEvidence"]:
                print(
                    f"    [Canonicalization] {evidence['storedIdentity']} -> "
                    f"{evidence['currentIdentity']} "
                    f"({evidence['kind']} {evidence['location']}: "
                    f"{evidence['logicalPath']})",
                    file=stdout,
                )
            for evidence in package["deprecatedRouteEvidence"]:
                print(
                    f"    [DeprecatedRoute] {evidence['declaringType']}."
                    f"{evidence['storedFieldName']} -> {evidence['deprecatedPropertyName']}",
                    file=stdout,
                )


def _arguments(namespace, project: Path) -> list[str]:
    command = getattr(namespace, "asset_command", "check")
    arguments = [command, f"--project={project}"]
    if command == "check":
        return [*arguments, "--json"]
    if command == "identity-audit":
        return arguments
    if command == "resave":
        scopes = namespace.scopes or ()
        if bool(scopes) == bool(namespace.whole_project):
            raise DevToolError("Asset resave requires either explicit scopes or --all.")
        arguments.extend(scopes or ["--all"])
        if getattr(namespace, "recompress_texture_sources", False):
            arguments.append("--recompress-texture-sources")
        if (plugin := getattr(namespace, "plugin_content", None)) is not None:
            arguments.append(f"--plugin-content={plugin}")
    elif command == "material-template":
        arguments.append(namespace.destination)
    elif command not in ("material-functions", "material-foundation", "material-rust"):
        raise DevToolError(f"Unsupported asset command: {command}")
    # DevTool executes actions by default. The native host defaults to preview.
    if not namespace.dry_run:
        arguments.append("--apply")
    if command == "resave" and namespace.output_format == "json":
        arguments.append("--json")
    return arguments


def run(
    namespace: argparse.Namespace,
    *,
    repository_root: Path,
    repository_context: RepositoryContext | None = None,
    stdout: TextIO,
    stderr: TextIO,
    command_runner: Callable[..., str] | None = None,
    executable_resolver: Callable[[argparse.Namespace, Path], Path] | None = None,
    **_kwargs: object,
) -> int:
    repository = repository_context or RepositoryContext.load(repository_root)
    selection = client.select_host(namespace, repository)
    executable, project = client.asset_inputs(namespace, selection, executable_resolver)
    arguments = _arguments(namespace, project)
    command = arguments[0]
    output = client.capture(
        selection, client.ASSET_EXECUTABLE, arguments, executable=executable, stderr=stderr,
        interruption_message=f"Asset {command} cancelled.", command_runner=command_runner,
    )
    if output is None:
        return 130
    if command != "check":
        print(output, end="" if output.endswith("\n") else "\n", file=stdout)
        return 0
    report = client.package_report(output, label="Asset audit report", schema="asset-audit-v3.schema.json")
    if namespace.output_format == "json":
        client.print_json(report, stdout)
    else:
        _render_human(report, stdout)
    return 0
