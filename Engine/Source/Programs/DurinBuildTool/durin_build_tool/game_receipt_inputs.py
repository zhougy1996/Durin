"""Assemble Build.inputs at configure time, before CMake resolves target paths."""
from pathlib import Path
import re

from durin_build.deployment_paths import validate_deployment_destination

from .build_identity import graph_identity
from .cmake_records import read_records


def identifier(target: str) -> str:
    # Match the C identifiers used by existing receipt readers for imported targets.
    name = re.sub(r"[^a-zA-Z0-9_]", "_", target)
    return "_" + name if name[:1].isdigit() else name


def target_records(row, platform, project, suffix):
    name, kind, owner, descriptor, linked, dynamic, binary, filename, license_id, provenance = row.fields(10)
    module = identifier(name)
    links = ";".join(identifier(link) for link in linked.split(";"))
    yield ("module", module, owner or "Engine", links, dynamic)
    if kind not in {"EXECUTABLE", "SHARED_LIBRARY", "MODULE_LIBRARY"}:
        return
    if name == "DurinLauncher":
        category, filename = "Executable", project + suffix
    else:
        category = "NativeLibrary"
        if not descriptor and not license_id:
            raise row.error(f"Redistributed native target {name} needs license/provenance declarations")
    if bool(license_id) != bool(provenance):
        raise row.error(f"{name} requires both license and provenance")
    yield ("product", module, category, binary, f"Binaries/{platform}/{filename}", license_id, provenance)


def assemble(graph: Path) -> str:
    header, *rows = read_records(graph, minimum=1)
    identity, (project, compiler, suffix, compatibility) = graph_identity(header, game=True)
    lines = [*identity, project]
    if identity.Platform == "Win64":
        toolset = re.search(r"/MSVC/([0-9.]+)/bin/", compiler.replace("\\", "/"))
        if not toolset:
            raise header.error("Win64 Game receipts require the explicit MSVC runtime toolset version")
        lines.append(f"crt\t{toolset[1]}.0")
    lines.append(f"compat-file\t{compatibility}")
    inputs = []
    for row in rows:
        if row.tag == "target":
            lines.extend("\t".join(record) for record in target_records(row, identity.Platform, project, suffix))
        elif row.tag == "file":
            target, path, destination, kind, license_id, provenance = row.fields(6)
            if not path:
                raise row.error(f"Missing RuntimeFiles source for {target}")
            try:
                validate_deployment_destination(destination)
            except ValueError as exc:
                raise row.error(str(exc)) from exc
            lines.append("\t".join(("file", identifier(target), path, destination, kind, license_id, provenance)))
        elif row.tag == "input":
            inputs.append(f"input\t{row.required_value()}")
        else:
            raise row.error(f"Unknown Game receipt input: {row.tag}")
    lines.extend(dict.fromkeys(inputs))
    return "\n".join(lines) + "\n"
