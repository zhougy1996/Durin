"""Project Cook command hosted by DurinAssetTool."""

from __future__ import annotations

import argparse
from pathlib import Path
from typing import Any, Callable, Mapping, Sequence, TextIO

from . import native_client as client
from .context import RepositoryContext
from .errors import DevToolError
from .game_targets import backend_path, game_configuration


def _read_report(output: str) -> dict[str, Any]:
    return client.package_report(output, label="Cook run report", schema="cook-run-v2.schema.json")


def _render_human(report: Mapping[str, Any], stdout: TextIO) -> None:
    packages: Sequence[Mapping[str, Any]] = report["packages"]
    hits = sum(package["status"] == "cook-hit" for package in packages)
    omitted = sum(package["status"] == "omitted" for package in packages)
    failed = sum(package["status"] in {"failed", "unsupported"} for package in packages)
    print(
        f"Cook {report['status']}: {len(packages)} package(s), {hits} Cook hit(s), "
        f"{omitted} omitted, {failed} failed, {report['changedBytes']} changed byte(s), "
        f"{report['reusedBytes']} reused byte(s).",
        file=stdout,
    )
    if report["diagnostic"]:
        print(f"  {report['code']}: {report['diagnostic']}", file=stdout)
    if why := report.get("explanation"):
        print(f"{why['package']}  {why['selection']}", file=stdout)
        if why["policyRule"]:
            print(f"  {why['policyRule']}", file=stdout)
        for step in why["chain"]:
            print(f"  {step['via']}  {step['package']}", file=stdout)
        if why["reuseDecision"]:
            print(f"  {why['reuseDecision']}", file=stdout)
        for change in why["changedInputs"]:
            print(f"  {change}", file=stdout)
    for package in packages:
        if package["status"] not in {"failed", "unsupported", "cancelled"}:
            continue
        print(
            f"  {package['packagePath']} [{package['stage']}] "
            f"{package['code']}: {package['diagnostic']}",
            file=stdout,
        )


def run(
    namespace: argparse.Namespace,
    *,
    repository_root: Path,
    repository_context: RepositoryContext,
    stdout: TextIO,
    stderr: TextIO,
    command_runner: Callable[..., str] | None = None,
    executable_resolver: Callable[[argparse.Namespace, Path], Path] | None = None,
    **_kwargs: object,
) -> int:
    repository = repository_context
    selection = client.select_host(namespace, repository)
    target = namespace.target or selection.profile.platform.casefold()
    if target not in {"win64", "macos"}:
        raise DevToolError(
            f'Cannot infer a Cook target from build platform "{selection.profile.platform}". '
            "Select --target win64 or --target macos."
        )
    executable, project = client.asset_inputs(namespace, selection, executable_resolver)
    output = (repository_root / namespace.output_path).resolve()
    arguments = ["cook", f"--project={project}", f"--output={output}", f"--target={target}", "--profile=game"]
    if receipt := getattr(namespace, "target_receipt", None):
        arguments.append(f"--target-receipt={(repository.root / receipt).resolve()}")
    else:
        configuration = game_configuration(selection, namespace.configuration)
        arguments.extend([f"--backend-metadata={backend_path(selection)}", f"--configuration={configuration}"])
        arguments.extend(f"--allowed-preset={name}" for name in selection.profile.presets)
    arguments.append("--json")
    arguments.extend(f"--root={root}" for root in namespace.roots)
    if package := getattr(namespace, "explain_package", None):
        arguments.append(f"--explain-package={package}")
    if namespace.no_incremental:
        arguments.append("--no-incremental")
    if namespace.dry_run:
        arguments.append("--dry-run")

    native_output = client.capture(
        selection, client.ASSET_EXECUTABLE, arguments, executable=executable, stderr=stderr,
        interruption_message="Project Cook cancelled.", command_runner=command_runner, report_on_failure=True,
    )
    if native_output is None:
        return 130
    report = _read_report(native_output)
    if namespace.output_format == "json":
        client.print_json(report, stdout)
    else:
        _render_human(report, stdout)
    if report["status"] == "cancelled":
        return 130
    return 0 if report["status"] == "succeeded" else 1
