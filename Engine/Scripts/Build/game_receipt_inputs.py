"""Assemble Build.inputs at configure time, before CMake resolves target paths."""
from pathlib import Path
import re
import sys


def identifier(target: str) -> str:
    # Match the C identifiers used by existing receipt readers for imported targets.
    name = re.sub(r"[^a-zA-Z0-9_]", "_", target)
    return "_" + name if name[:1].isdigit() else name


def target_records(fields, platform, project, suffix):
    name, kind, owner, descriptor, linked, dynamic, binary, filename, license_id, provenance = fields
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
            raise ValueError(f"Redistributed native target {name} needs license/provenance declarations")
    if bool(license_id) != bool(provenance):
        raise ValueError(f"{name} requires both license and provenance")
    yield ("product", module, category, binary, f"Binaries/{platform}/{filename}", license_id, provenance)


def assemble(graph: Path) -> str:
    header, *rows = graph.read_text(encoding="utf-8").splitlines()
    engine, platform, arch, config, variant, abi, project, compiler, suffix, compatibility = header.split("\t")
    lines = [engine, platform, arch, config, variant, abi, project]
    if platform == "Win64":
        toolset = re.search(r"/MSVC/([0-9.]+)/bin/", compiler.replace("\\", "/"))
        if not toolset:
            raise ValueError("Win64 Game receipts require the explicit MSVC runtime toolset version")
        lines.append(f"crt\t{toolset[1]}.0")
    lines.append(f"compat-file\t{compatibility}")
    inputs = []
    for row in rows:
        tag, *fields = row.split("\t")
        if tag == "target":
            lines.extend("\t".join(record) for record in target_records(fields, platform, project, suffix))
        elif tag == "file":
            target, declaration = fields
            path, destination, kind, license_id, provenance = declaration.split("|")
            lines.append("\t".join(("file", identifier(target), path, destination, kind, license_id, provenance)))
        elif tag == "input":
            inputs.append(row)
        else:
            raise ValueError(f"Unknown Game receipt input: {tag}")
    lines.extend(dict.fromkeys(inputs))
    return "\n".join(lines) + "\n"


if __name__ == "__main__":
    try:
        sys.stdout.buffer.write(assemble(Path(sys.argv[1])).encode("utf-8"))
    except ValueError as error:
        sys.exit(str(error))
