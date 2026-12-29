"""Version 1 of the private native-test graph uses unquoted CMake TSV.

Every declaration contributes a root and the direct nodes changed since the
previous revision in its scope. Tabs and line breaks are forbidden by
durin_tsv_record. Only lists use semicolons, escaped in literal paths.
"""
from dataclasses import dataclass, field
from pathlib import Path
import re

from .cmake_records import Record, read_records
from .target_graph import MissingDependency, TargetGraph


@dataclass(frozen=True)
class Node:
    row: Record
    source_dir: str
    kind: str
    imported: bool
    files: tuple[str, ...]
    links: frozenset[str]


@dataclass(frozen=True)
class Root:
    row: Record
    source_file: str
    destination: str
    runtime_only: frozenset[str]


@dataclass
class View:
    nodes: dict[str, Node] = field(default_factory=dict)
    roots: dict[str, Root] = field(default_factory=dict)


def _names(row: Record, text: str) -> frozenset[str]:
    names = frozenset(text.split(";")) if text else frozenset()
    if any(not name or "$<" in name for name in names):
        raise row.error("Expected resolved target names")
    return names


def _views(path: Path) -> dict[tuple[str, str, str, int], View]:
    header, *records = read_records(path, minimum=1)
    if header.values != ["native-test-graph", "1"]:
        raise header.error("Expected native-test-graph version 1")
    views = {}
    for row in records:
        if row.tag not in ("node", "root"):
            raise row.error(f"Unknown graph record {row.tag!r}")
        project, directory, config, revision, name, source, *data = row.fields(10 if row.tag == "node" else 8)
        if not all((project, directory, config, name, source)) or ";" in name or "$<" in name:
            raise row.error("Missing scope, concrete target name or source location")
        if not re.fullmatch(r"[1-9][0-9]*", revision):
            raise row.error(f"Invalid graph revision {revision!r}")
        view = views.setdefault((project, directory, config, int(revision)), View())
        if row.tag == "node":
            kind, imported, files, links = data
            if kind not in {"EXECUTABLE", "STATIC_LIBRARY", "OBJECT_LIBRARY", "INTERFACE_LIBRARY",
                            "SHARED_LIBRARY", "MODULE_LIBRARY", "UNKNOWN_LIBRARY", "UTILITY"}:
                raise row.error(f"{source}: invalid type {kind!r} for {name}")
            if imported not in ("TRUE", "FALSE"):
                raise row.error(f"{source}: invalid import flag for {name}")
            if name in view.nodes:
                raise row.error(f"{source}: duplicate node {name} at revision {revision}")
            paths = tuple(item.replace(r"\;", ";") for item in re.split(r"(?<!\\);", files)) if files else ()
            if any(not item or "$<" in item for item in paths):
                raise row.error(f"{source}: invalid runtime path for {name}")
            view.nodes[name] = Node(row, source, kind, imported == "TRUE", paths, _names(row, links))
        else:
            destination, runtime = data
            if not destination or name in view.roots:
                raise row.error(f"{source}: missing destination or duplicate root {name}")
            view.roots[name] = Root(row, source, destination, _names(row, runtime))
    return views


@dataclass(frozen=True)
class ResolvedTest:
    root: Root
    linked: frozenset[str]
    runtime: frozenset[str]
    nodes: dict[str, Node]


def resolve_tests(path: Path) -> dict[str, ResolvedTest]:
    """Freeze each test's reachable metadata before applying later deltas."""
    results = {}
    previous = None
    for (project, directory, config, _), view in sorted(_views(path).items()):
        scope = project, directory, config
        if scope != previous:
            graph = TargetGraph()
            nodes = {}
            previous = scope
        nodes.update(view.nodes)
        try:
            graph.update({name: node.links for name, node in view.nodes.items()})
        except MissingDependency as exc:
            node = view.nodes[exc.owner]
            raise node.row.error(f"{node.source_dir}: {exc} in {scope}") from exc
        for name, root in view.roots.items():
            if name in results:
                raise root.row.error(f"Duplicate test root {name}")
            try:
                linked = graph.closure([name])
                redundant = linked & root.runtime_only
                if redundant:
                    raise ValueError(f"lists linked target {min(redundant)} as runtime-only")
                # Resolve all extras against the original graph. They may reach
                # each other or share ordinary linked dependencies.
                runtime = graph.closure(sorted(root.runtime_only))
                results[name] = ResolvedTest(root, linked, runtime,
                                             {key: nodes[key] for key in linked | runtime})
            except ValueError as exc:
                raise root.row.error(f"{root.source_file}: {name}: {exc}") from exc
    return results
