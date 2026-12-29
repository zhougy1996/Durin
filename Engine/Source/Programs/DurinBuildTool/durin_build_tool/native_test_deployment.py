"""Plan the shared native-test Bin writers without resolving platform binary names."""
import hashlib
import ntpath
import posixpath
import re

from .native_test_graph import ResolvedTest


def _writer_name(kind: str, label: str, identity: str) -> str:
    # Match string(MAKE_C_IDENTIFIER) and the deployment targets already in Ninja.
    identifier = re.sub(r"[^A-Za-z0-9_]", "_", label)
    if identifier[:1].isdigit():
        identifier = "_" + identifier
    digest = hashlib.sha256(identity.encode("utf-8")).hexdigest()[:12]
    return f"DurinTestDeploy{kind}_{identifier}_{digest}"


def plan_deployment(tests: dict[str, ResolvedTest], *, windows: bool) -> dict:
    paths = ntpath if windows else posixpath

    def normalize(value: str) -> str:
        path = paths.normpath(value)
        return path.replace("\\", "/") if windows else path

    def identity(value: str) -> str:
        return value.lower() if windows else value

    writers = {}
    binaries = {}
    files_by_destination = {}
    consumers = {}
    for name, test in sorted(tests.items()):
        destination = normalize(test.root.destination)
        selected = set()
        for target, node in sorted(test.nodes.items()):
            if target != name and not node.imported and node.kind in {"SHARED_LIBRARY", "MODULE_LIBRARY"}:
                binary = identity(destination), target
                if binary not in binaries:
                    writer = _writer_name("Target", target, f"{destination}|target|{target}")
                    binaries[binary] = writer
                    writers[writer] = {"target": target, "bin": destination}
                selected.add(binaries[binary])

            # Any reachable node can publish files, including a static bridge
            # or an imported library whose own image we must not deploy.
            for raw in sorted(node.files):
                source = normalize(raw)
                if not paths.isabs(source) or not paths.basename(source):
                    raise node.row.error(f"{name}: invalid runtime file on {target}: {raw!r}")
                filename = paths.basename(source)
                output = normalize(f"{destination}/{filename}")
                key = identity(output)
                if key in files_by_destination:
                    writer = files_by_destination[key]
                    existing = writers[writer]["file"]
                    if identity(existing) != identity(source):
                        raise node.row.error(
                            f"{name}: runtime deployment collision for {output}: {existing} and {source}")
                else:
                    writer = _writer_name("File", filename, key)
                    files_by_destination[key] = writer
                    writers[writer] = {"file": source, "bin": destination}
                selected.add(writer)
        consumers.setdefault(tuple(sorted(selected)), []).append(name)

    # A writer identifies both its source and its destination. Sharing the
    # entire set preserves the exact runtime inputs of every consumer.
    groups = {}
    dependencies_by_test = {}
    for members, names in consumers.items():
        dependencies = members
        if len(names) > 1 and len(members) > 1:
            digest = hashlib.sha256(";".join(members).encode()).hexdigest()[:12]
            group = f"DurinTestGroup_{digest}"
            groups[group] = members
            dependencies = (group,)
        for name in names:
            dependencies_by_test[name] = dependencies
    return {"schemaVersion": 2, "writers": writers, "groups": groups, "tests": dependencies_by_test}
