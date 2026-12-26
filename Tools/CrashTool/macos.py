"""Offline Apple stack rendering. Never use a report path as a symbol file."""
from __future__ import annotations

from collections import defaultdict
import json
from pathlib import Path
import re
import subprocess
import tempfile
from uuid import UUID

from .artifacts import CrashArtifact
from .report import CrashAnalysis
from .symbols import identities


def _resolve(image: dict, frames: list[dict], root: Path, timeout: int) -> str:
    try:
        key = str(UUID(str(image.get("uuid"))))
        arch = image.get("arch")
        if arch not in ("arm64", "arm64e", "x86_64", "x86_64h"):
            return "unsupported architecture"
        directory = root / key
        if root.suffix == ".dSYM":
            bundles = [root]
        elif directory.is_dir():
            bundles = directory.glob("*.dSYM")
        else:
            bundles = root.glob("*.dSYM")
        status = "missing dSYM"
        # A copied bundle may have been renamed independently of its DWARF file.
        for dwarf in (file for bundle in bundles for file in bundle.glob("Contents/Resources/DWARF/*")
                      if file.is_file()):
            if (key, arch) not in identities(dwarf):
                status = "UUID or architecture mismatch"
                continue
            base = image["base"]
            for start in range(0, len(frames), 256):
                group = frames[start:start + 256]
                command = ["xcrun", "atos", "-arch", arch, "-o", str(dwarf), "-l", hex(base)]
                # Non-leaf arm64 PCs are return addresses. Ask for the preceding
                # call as well, but use it only for a line-zero result in the same function.
                callers = [frame for frame in group if arch in ("arm64", "arm64e")
                           and frame["index"] and frame["offset"] >= 4]
                command.extend(hex(base + frame["offset"]) for frame in group)
                command.extend(hex(base + frame["offset"] - 4) for frame in callers)
                result = subprocess.run(command, check=True, text=True, capture_output=True, timeout=timeout)
                lines = result.stdout.splitlines()
                if len(lines) != len(group) + len(callers):
                    return "unexpected atos frame count"
                pattern = re.compile(r"(.+?) \(in .+?\)(?: \((.+):(\d+)\))?")
                sites = {frame["offset"]: pattern.fullmatch(line)
                         for frame, line in zip(callers, lines[len(group):])}
                for frame, line in zip(group, lines):
                    match = pattern.fullmatch(line)
                    if not match:
                        continue
                    frame["function"] = match[1]
                    if match[3] == "0" and frame["index"]:
                        site = sites.get(frame["offset"])
                        if site and site[1] == match[1] and site[3] and int(site[3]) > 0:
                            match = site
                            frame["callSiteOffset"] = frame["offset"] - 4
                    if match[3] and int(match[3]) > 0:
                        frame.update(file=match[2], line=int(match[3]))
            return "matched"
        return status
    except (OSError, ValueError, subprocess.SubprocessError) as error:
        return f"symbolication failed: {error}"


def analyze_incident(artifact: CrashArtifact, incident: dict, symbols: Path,
                     logs: Path, timeout: int) -> CrashAnalysis:
    images = [{key: image.get(key) for key in ("name", "uuid", "arch", "base", "size")}
              for image in incident["usedImages"]]
    grouped = defaultdict(list)
    threads = []
    fault = incident["faultingThread"]
    for index, thread in enumerate(incident["threads"]):
        frames = []
        for raw in thread.get("frames", []):
            module = raw["imageIndex"]
            frame = dict(index=len(frames), module=module, offset=raw["imageOffset"], function=raw.get("symbol"))
            frames.append(frame)
            grouped[module].append(frame)
        threads.append(dict(id=thread.get("id"), name=thread.get("name") or thread.get("queue"),
                            crashed=index == fault, frames=frames))
    for index, frames in grouped.items():
        images[index]["status"] = _resolve(images[index], frames, symbols, timeout)

    values = artifact.values
    report = dict(pid=incident["pid"], runtime=values.get("RuntimeVariant"),
                  configuration=values.get("BuildConfiguration"), crashId=values.get("CrashId"),
                  exception=incident.get("exception"), faultingThread=fault, threads=threads, modules=images)
    lines = [f"{report['runtime']} {report['configuration']} PID {report['pid']}",
             f"Exception: {report['exception']}"]
    for index in sorted(range(len(threads)), key=lambda i: i != fault):
        thread = threads[index]
        lines.append(f"Thread {index} id={thread['id']} {thread['name'] or ''}" +
                     (" (crashed)" if thread["crashed"] else ""))
        for number, frame in enumerate(thread["frames"]):
            image = images[frame["module"]]
            location = f" {frame['file']}:{frame['line']}" if "file" in frame else ""
            if "callSiteOffset" in frame:
                location += f" (call site +{frame['callSiteOffset']:#x})"
            lines.append(f"  #{number:02} {image['name']}+{frame['offset']:#x} {frame['function'] or '?'}{location}")
    lines.append("Modules")
    for image in images:
        lines.append(f"  {image['name']} {image['arch']} {image['uuid']} {image.get('status', 'unused')}")
    logs.mkdir(parents=True, exist_ok=True)
    output = Path(tempfile.mkdtemp(prefix="apple-", dir=logs))
    path = output / "CrashReport.txt"
    path.write_text("\n".join(lines) + "\n", encoding="utf-8")
    (output / "CrashReport.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    resolved = sum("file" in frame for frame in threads[fault]["frames"])
    diagnostic = f"Apple incident report: {resolved} faulting-thread frames with source lines."
    if not resolved:
        diagnostic += " Check module diagnostics and --symbols."
    return CrashAnalysis(path, "\n".join(lines[:50])[:12000], diagnostic,
                         exit_code=0 if resolved else 1, faulting_thread=threads[fault]["id"])
