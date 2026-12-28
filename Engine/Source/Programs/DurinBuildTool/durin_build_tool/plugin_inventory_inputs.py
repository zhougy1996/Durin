"""Plan the plugin inventory and its native build inputs from CMake link closures."""
from pathlib import Path

from .build_identity import graph_identity
from .cmake_records import read_records


def plan(graph: Path) -> tuple[str, list[str]]:
    header, *rows = read_records(graph, minimum=1)
    identity, _ = graph_identity(header, game=False)
    lines = list(identity)
    modules = []
    libraries = set()
    binaries = {}
    for row in rows:
        if row.tag == "module":
            name, owner, closure = row.fields(3)
            modules.append((row, name, owner, closure.split(";")))
        elif row.tag == "target":
            name, kind, path = row.fields(3)
            if kind in {"SHARED_LIBRARY", "MODULE_LIBRARY"}:
                libraries.add(name)
            # Core supplies the engine identity even for a content-only catalog.
            if name == "Core" or name in libraries:
                binaries[name] = path
        else:
            raise row.error(f"Unknown plugin inventory record: {row.tag}")

    for row, module, owner, closure in modules:
        if module not in libraries:
            raise row.error(f"Plugin module {module} has no native binary")
        dependencies = [name for name in closure if name != module and name in libraries]
        lines.append("\t".join((module, owner, ";".join(dependencies))))
    lines.append("---")
    lines.extend(f"{name}\t{path}" for name, path in binaries.items())
    return "\n".join(lines) + "\n", list(binaries)
