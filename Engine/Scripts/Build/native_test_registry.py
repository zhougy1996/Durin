"""Validate configured native tests and publish the DevTool registry."""

import json
import os
from pathlib import Path
import re
import sys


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
    with records.open(encoding="utf-8") as rows:
        for line in rows:
            tag, *fields = line.rstrip("\n").split("\t")
            if tag == "inventory":
                root, sources = fields
                native_root = Path(root)
                inventory = set(source_paths(root, sources))
            else:
                declarations.append((tag, fields))

    for tag, fields in declarations:
        if tag == "exclude":
            for path in source_paths(*fields):
                if not path.exists():
                    raise ValueError(f"Excluded native-test source does not exist: {path}")
                claim(path, "configuration exclusion")
            continue
        if tag != "target":
            raise ValueError(f"Unexpected native-test record: {tag}")
        *metadata, base, test_dir, owner_dir, sources = fields
        target = parse_target(*metadata)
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


def publish(records: str, output: str, source: str, binary: str, preset: str = "") -> None:
    targets = read_declarations(Path(records))
    targets.sort(key=lambda target: target["name"])
    registry = {
        "schemaVersion": 10,
        "identity": {"sourceDir": source, "binaryDir": binary, "preset": preset or Path(binary).name},
        "targets": targets,
    }
    path = Path(output)
    path.parent.mkdir(parents=True, exist_ok=True)
    temporary = path.with_suffix(".json.tmp")
    temporary.write_text(json.dumps(registry, separators=(",", ":")) + "\n", encoding="utf-8")
    temporary.replace(path)
    print(f"Generated native-test registry ({len(targets)} targets): {path}")


if __name__ == "__main__":
    try:
        publish(*sys.argv[1:])
    except ValueError as error:
        sys.exit(str(error))
