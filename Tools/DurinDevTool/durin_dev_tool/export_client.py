"""Shared JSON-lines transport for Stage and Export."""

from __future__ import annotations

import json
import subprocess
from pathlib import Path

from .errors import DevToolError
from .json_contract import decode_json_contract
from .native_client import select_host
from .runtime_program import ExecutableDescription, locate_executable, resolve_project

WORKER = ExecutableDescription("Export tool", "DurinExportTool", "DurinExportTool")


def prepare(namespace, repository):
    host = select_host(namespace, repository)
    project = resolve_project(repository, namespace.project_path)
    worker = locate_executable(host, WORKER)
    request = dict(ProtocolVersion=1, Kind="request", RequestId="DevTool1",
                   ProjectFile=str(project), Platform=host.profile.platform,
                   Output=str((repository.root / namespace.output_dir).resolve()))
    if namespace.cook_dir is not None:
        request["CookDirectory"] = str((repository.root / namespace.cook_dir).resolve())
    return host, worker, request


def _events(stream, request_id, send):
    cancelled = False
    while True:
        try:
            for line in stream:
                if len(line.encode("utf-8")) > 1024 * 1024:
                    raise DevToolError("Export worker event exceeds protocol limit")
                yield decode_json_contract(line, label="Export event", source="from DurinExportTool")
            return
        except KeyboardInterrupt:
            if not cancelled:
                send(dict(ProtocolVersion=1, Kind="cancel", RequestId=request_id))
                cancelled = True


def dispatch_worker(executable: Path, request: dict, *, stderr) -> dict:
    """Keep stdin open through cleanup, including after a cancellation request."""
    with subprocess.Popen([str(executable), "--protocol=1"], stdin=subprocess.PIPE,
                          stdout=subprocess.PIPE, stderr=stderr, text=True, encoding="utf-8") as child:
        assert child.stdin is not None and child.stdout is not None

        def send(frame):
            payload = json.dumps(frame, ensure_ascii=False)
            if len(payload.encode("utf-8")) > 1024 * 1024:
                raise DevToolError("Export request exceeds protocol limit")
            child.stdin.write(payload + "\n")
            child.stdin.flush()

        result = None
        sequence = -1
        try:
            send(request)
            for event in _events(child.stdout, request["RequestId"], send):
                if (not isinstance(event, dict) or event.get("ProtocolVersion") != 1
                        or event.get("RequestId") != request["RequestId"]
                        or type(event.get("Sequence")) is not int or event["Sequence"] <= sequence
                        or (sequence == -1 and event["Sequence"] != 0)
                        or event.get("Kind") not in ("progress", "cancelAcknowledged", "result")
                        or result is not None):
                    raise DevToolError("Invalid export worker event sequence/version/correlation")
                sequence = event["Sequence"]
                if event["Kind"] == "result":
                    result = event
        finally:
            child.stdin.close()
        code = child.wait(timeout=30)
        if (result is None or result.get("ExitCode") != code or result.get("ChildrenRetired") is not True
                or not isinstance(result.get("Message"), str)):
            raise DevToolError("Export worker exited without a matching terminal/cleanup result")
        if code or result.get("Status") != "succeeded":
            raise DevToolError(f"Export {result.get('Category')}: {result.get('Message')}")
        return result


def execute(worker, request, output_format, stdout, stderr):
    report = dispatch_worker(worker, request, stderr=stderr)
    print(json.dumps(report) if output_format == "json" else report["Message"], file=stdout)
    return report["ExitCode"]
