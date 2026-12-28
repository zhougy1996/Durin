"""Plan the plugin inventory and its native build inputs from CMake link closures."""
from pathlib import Path


def plan(graph: Path) -> tuple[str, list[str]]:
    header, *rows = graph.read_text(encoding="utf-8").splitlines()
    lines = header.split("\t")
    modules = []
    libraries = set()
    binaries = {}
    for row in rows:
        tag, name, *fields = row.split("\t")
        if tag == "module":
            owner, closure = fields
            modules.append((name, owner, closure.split(";")))
        elif tag == "target":
            kind, path = fields
            if kind in {"SHARED_LIBRARY", "MODULE_LIBRARY"}:
                libraries.add(name)
            # Core supplies the engine identity even for a content-only catalog.
            if name == "Core" or name in libraries:
                binaries[name] = path
        else:
            raise ValueError(f"Unknown plugin inventory record: {tag}")

    for module, owner, closure in modules:
        if module not in libraries:
            raise ValueError(f"Plugin module {module} has no native binary")
        dependencies = [name for name in closure if name != module and name in libraries]
        lines.append("\t".join((module, owner, ";".join(dependencies))))
    lines.append("---")
    lines.extend(f"{name}\t{path}" for name, path in binaries.items())
    return "\n".join(lines) + "\n", list(binaries)
