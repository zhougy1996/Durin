"""Associate a Durin context with a modern Apple crash incident."""
from __future__ import annotations

from datetime import datetime
import json
import os
from pathlib import Path
from tempfile import NamedTemporaryFile
import time
from uuid import UUID

from .artifacts import CrashArtifact, _context_timestamp


def _validate_stack(report: dict) -> None:
    threads, images = report["threads"], report["usedImages"]
    fault = report["faultingThread"]
    if not isinstance(threads, list) or type(fault) is not int or not 0 <= fault < len(threads):
        raise ValueError("invalid faulting thread")
    if not isinstance(images, list) or not images:
        raise ValueError("missing images")
    for image in images:
        if not isinstance(image, dict) or type(image.get("base")) is not int or not 0 <= image["base"] < 2**64:
            raise ValueError("invalid image base")
        if "size" in image and (type(image["size"]) is not int or image["size"] < 0):
            raise ValueError("invalid image size")
    for thread in threads:
        if not isinstance(thread, dict) or not isinstance(thread.get("frames", []), list):
            raise ValueError("invalid thread")
        for frame in thread.get("frames", []):
            index, offset = frame["imageIndex"], frame["imageOffset"]
            if type(index) is not int or not 0 <= index < len(images) or type(offset) is not int or offset < 0:
                raise ValueError("invalid frame reference")
            image = images[index]
            if image["base"] + offset >= 2**64 or (image.get("size") and offset >= image["size"]):
                raise ValueError("frame outside image")


def parse_incident(data: bytes, artifact: CrashArtifact) -> dict:
    try:
        header, payload = data.split(b"\n", 1)
        metadata, report = json.loads(header), json.loads(payload)
        values = artifact.values
        if metadata["bug_type"] != "309" or report["pid"] != int(values["ProcessId"]):
            raise ValueError("incident type or PID mismatch")
        stamp = _context_timestamp(values)
        captured = datetime.strptime(report["captureTime"], "%Y-%m-%d %H:%M:%S.%f %z")
        if stamp is None or abs((captured - stamp).total_seconds()) > 5:
            raise ValueError("capture time mismatch")
        expected = Path(values["ExecutableImagePath"])
        actual = Path(report["procPath"])
        identity = values.get("ExecutableUuid")
        if identity and UUID(identity) != UUID(metadata["slice_uuid"]):
            raise ValueError("executable UUID mismatch")
        # Apple hides external volume and home directory components.
        if actual != expected and not (identity and "*" in actual.parts and actual.name == expected.name):
            raise ValueError("executable path mismatch")
        if values.get("SignalName") and report["exception"]["signal"] != values["SignalName"]:
            raise ValueError("signal mismatch")
        _validate_stack(report)
        if identity and not any(image.get("name") == expected.name and
                                image.get("uuid", "").lower() == identity.lower()
                                for image in report["usedImages"]):
            raise ValueError("main image missing or mismatched")
        return report
    except (KeyError, TypeError, AttributeError, RecursionError) as error:
        raise ValueError(f"malformed incident: {error}") from error


def find_incident(artifact: CrashArtifact, explicit: Path | None, wait: float,
                  roots: tuple[Path, ...] | None = None) -> dict:
    retained = artifact.directory / "SystemCrash.ips"
    if explicit or retained.is_file():
        return parse_incident((explicit or retained).read_bytes(), artifact)
    if roots is None:
        roots = (Path.home() / "Library/Logs/DiagnosticReports", Path("/Library/Logs/DiagnosticReports"))
    deadline = time.monotonic() + wait
    name = Path(artifact.values.get("ExecutableImagePath", "")).name
    while True:
        matches = {}
        for root in roots:
            try:
                candidates = [file for file in root.glob("*.ips") if file.name.startswith(name)]
            except OSError:
                continue
            for file in candidates:
                try:
                    data = file.read_bytes()
                    matches[data] = parse_incident(data, artifact)
                except (OSError, ValueError):
                    continue
        if len(matches) > 1:
            raise ValueError("ambiguous incident reports, select one with --report")
        if matches:
            data, report = matches.popitem()
            # Publish only a complete copy, without overwriting a concurrent analysis.
            try:
                with NamedTemporaryFile(dir=artifact.directory) as output:
                    output.write(data)
                    output.flush()
                    os.link(output.name, retained)
            except FileExistsError:
                return parse_incident(retained.read_bytes(), artifact)
            except OSError:
                # Read-only copied contexts can still be analyzed.
                pass
            return report
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise ValueError("no matching incident report, retry later or supply --report")
        time.sleep(min(0.5, remaining))
