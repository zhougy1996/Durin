"""Validate configured native tests and publish the DevTool registry."""

import json
import os
from pathlib import Path
import re

from .cmake_records import read_records


def dimension(target: str, key: str, values: str) -> list[str]:
    result = set()
    for raw in values.split(";") if values else ():
        value = raw.lower()
        if not re.fullmatch(r"[a-z][a-z0-9]*(?:-[a-z0-9]+)*", value):
            raise ValueError(f"{target}: {key} value '{raw}' is invalid. Use a lowercase slug.")
        if value in result:
            raise ValueError(f"{target}: {key} metadata contains duplicate value '{value}'.")
        result.add(value)
    return sorted(result)


def parse_target(name, kind, domains, modules, backends, locks, owner) -> dict:
    if kind not in {"ordinary", "qualification", "characterization"}:
        raise ValueError(f"{name} KIND '{kind}' is invalid.")
    return {
        "name": name,
        "kind": kind,
        "domains": dimension(name, "domains", domains),
        "modules": dimension(name, "modules", modules),
        "backends": dimension(name, "backends", backends),
        "resourceLocks": locks.split(";") if locks else [],
        "privateSourceOwner": owner,
    }


def source_paths(base: str, sources: str, *, skip_expressions: bool = False):
    for source in sources.split(";"):
        if source and not (skip_expressions and source.startswith("$<")):
            yield Path(os.path.normpath(Path(base) / source))


def check_private_source(path: Path, target: dict, tests: Path | None, owner_dir: str) -> None:
    if "Private" not in path.parts or path.suffix not in {".c", ".cc", ".cpp", ".cxx"}:
        return
    canonical = path.resolve()
    if tests and canonical.is_relative_to(tests):
        return
    name, owner = target["name"], target["privateSourceOwner"]
    if not owner:
        raise ValueError(f"{name} compiles production-private source {path}. "
                         "Link the production module or declare PRIVATE_SOURCE_OWNER.")
    if not owner_dir:
        raise ValueError(f"{name} PRIVATE_SOURCE_OWNER '{owner}' is not a configured production module target.")
    if not canonical.is_relative_to((Path(owner_dir) / "Private").resolve()):
        raise ValueError(f"{name} production-private source {path} is not owned by {owner}.")


def read_declarations(records: Path) -> list[dict]:
    targets = []
    claims = {}
    native_root = None

    def claim(path: Path, owner: str) -> None:
        if path in claims:
            raise ValueError(f"Native test source {path} is assigned to both {claims[path]} and {owner}.")
        claims[path] = owner

    declarations = []
    for row in read_records(records):
        if row.tag == "inventory":
            if native_root is not None:
                raise row.error("Duplicate native test inventory")
            root, sources = row.fields(2)
            native_root = Path(root)
            inventory = set(source_paths(root, sources))
        else:
            declarations.append(row)

    for row in declarations:
        if row.tag == "exclude":
            for path in source_paths(*row.fields(2)):
                if not path.exists():
                    raise ValueError(f"Excluded native-test source does not exist: {path}")
                claim(path, "configuration exclusion")
            continue
        if row.tag != "target":
            raise row.error(f"Unexpected native-test record: {row.tag}")
        *metadata, base, test_dir, owner_dir, sources = row.fields(11)
        try:
            target = parse_target(*metadata)
        except ValueError as exc:
            raise row.error(str(exc)) from exc
        targets.append(target)
        tests = Path(test_dir).resolve() if test_dir else None
        for path in source_paths(base, sources, skip_expressions=True):
            if native_root and path.is_relative_to(native_root) and path.suffix in {".cpp", ".mm"}:
                claim(path, target["name"])
            check_private_source(path, target, tests, owner_dir)

    if native_root:
        for message, paths in (
            ("Native test sources are not assigned to an execution domain", inventory - claims.keys()),
            ("Native test ownership contains missing sources", claims.keys() - inventory),
        ):
            if paths:
                raise ValueError(message + ":\n  " + "\n  ".join(map(str, sorted(paths))))
        print(f"Validated unique ownership for {len(inventory)} native test sources")
    return targets


def publish(records: Path, output: Path, source: str, binary: str, preset: str = "", *,
            graph: Path | None = None, plan_output: Path | None = None, windows: bool = False) -> None:
    targets = read_declarations(records)
    targets.sort(key=lambda target: target["name"])
    if graph is not None and plan_output is not None:
        from .file_utils import write_if_changed
        from .native_test_deployment import plan_deployment
        from .native_test_graph import resolve_tests

        resolved = resolve_tests(graph)
        difference = resolved.keys() ^ {target["name"] for target in targets}
        if difference:
            raise ValueError(f"{graph}: test roots differ from registry: {sorted(difference)}")
        plan = plan_deployment(resolved, windows=windows)
        write_if_changed(plan_output, json.dumps(plan, sort_keys=True, separators=(",", ":")) + "\n")
    registry = {
        "schemaVersion": 10,
        "identity": {"sourceDir": source, "binaryDir": binary, "preset": preset or Path(binary).name},
        "targets": targets,
    }
    output.parent.mkdir(parents=True, exist_ok=True)
    temporary = output.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(registry, separators=(",", ":")) + "\n", encoding="utf-8")
    temporary.replace(output)
    print(f"Generated native-test registry ({len(targets)} targets): {output}")
