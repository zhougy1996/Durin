"""Conservative Git-change to native-test selection analysis."""

from __future__ import annotations

import os
import re
import subprocess
from collections import defaultdict
from dataclasses import dataclass
from pathlib import Path, PurePosixPath

from .errors import BuildToolError
from .native_test_registry import NativeTestRegistry, NativeTestTarget


_NON_ALNUM = re.compile(r"[^a-z0-9]")
_DOCUMENTATION_PREFIXES = ("documentation/",)
_NATIVE_TEST_PREFIX = "engine/tests/native/"
_NATIVE_TEST_INFRASTRUCTURE_PREFIXES = (
    "engine/tests/nativetestsupport/",
    "tools/durindevtool/durin_dev_tool/build/native_test_",
)
_NATIVE_TEST_INFRASTRUCTURE_FILES = {
    "cmake/project/projecttargets.cmake",
    "cmakelists.txt",
    "engine/tests/native/cmakelists.txt",
    "tools/durindevtool/durin_dev_tool/build/core.py",
    "tools/durindevtool/durin_dev_tool/build/handler.py",
    "tools/durindevtool/durin_dev_tool/build/operations.py",
    "tools/durindevtool/durin_dev_tool/build/workspace_manifest.py",
    "tools/durindevtool/durin_dev_tool/build/request_validation.py",
    "tools/durindevtool/durin_dev_tool/build/requests.py",
    "tools/durindevtool/durin_dev_tool/build/runtime.py",
    "tools/durindevtool/durin_dev_tool/commands/build_specs.py",
}


@dataclass(frozen=True)
class AffectedTestSelection:
    changed_paths: tuple[str, ...]
    modules: tuple[str, ...]
    domains: tuple[str, ...]
    targets: tuple[NativeTestTarget, ...]
    run_all: bool
    reasons: tuple[str, ...]
    projects: tuple[str, ...] = ()
    decisions: tuple[str, ...] = ()

    @property
    def names(self) -> tuple[str, ...]:
        return tuple(target.name for target in self.targets)


def _run_git(root: Path, arguments: list[str], operation: str) -> str:
    safe_root = str(root.resolve()).replace(os.sep, "/")
    command = [
        "git.exe" if os.name == "nt" else "git",
        "-c",
        f"safe.directory={safe_root}",
        "-c",
        "core.quotePath=false",
        "-C",
        str(root),
        *arguments,
    ]
    try:
        result = subprocess.run(command, check=False, capture_output=True)
    except OSError as error:
        raise BuildToolError(f"Could not run Git while {operation}: {error}") from error
    if result.returncode != 0:
        detail = (result.stderr or result.stdout).decode("utf-8", errors="replace").strip()
        suffix = f": {detail}" if detail else ""
        raise BuildToolError(f"Git failed while {operation}{suffix}")
    return result.stdout.decode("utf-8", errors="surrogateescape")


def _nul_paths(output: str) -> set[str]:
    return {
        path.replace("\\", "/")
        for path in output.split("\0")
        if path
    }


def discover_changed_paths(root: Path, base: str = "") -> tuple[str, ...]:
    """Return tracked and untracked paths changed in this checkout."""
    changed: set[str] = set()
    if base:
        changed.update(
            _nul_paths(
                _run_git(
                    root,
                    ["diff", "--no-renames", "--name-only", "-z", "--diff-filter=ACDMRTUXB", base, "--"],
                    f'comparing native-test impact with base "{base}"',
                )
            )
        )
    else:
        changed.update(
            _nul_paths(
                _run_git(
                    root,
                    ["diff", "--no-renames", "--name-only", "-z", "--diff-filter=ACDMRTUXB", "--"],
                    "reading unstaged native-test impact",
                )
            )
        )
        changed.update(
            _nul_paths(
                _run_git(
                    root,
                    ["diff", "--cached", "--no-renames", "--name-only", "-z", "--diff-filter=ACDMRTUXB", "--"],
                    "reading staged native-test impact",
                )
            )
        )
    changed.update(
        _nul_paths(
            _run_git(
                root,
                ["ls-files", "--others", "--exclude-standard", "-z", "--"],
                "reading untracked native-test impact",
            )
        )
    )
    return tuple(sorted(changed, key=str.casefold))


def _key(value: str) -> str:
    return _NON_ALNUM.sub("", value.casefold())


def _source_module(path: str, registry_modules: dict[str, str]) -> str:
    parts = PurePosixPath(path).parts
    folded_parts = tuple(part.casefold() for part in parts)
    try:
        source_index = folded_parts.index("source")
    except ValueError:
        return ""
    for part in reversed(parts[source_index + 1 :]):
        module = registry_modules.get(_key(part))
        if module:
            return module
    return ""


_HEADERS = {".h", ".hpp", ".hh", ".hxx", ".inl", ".inc", ".ipp"}
_INCLUDE = re.compile(rb'^[ \t]*#[ \t]*(?:include|import)\b[ \t]*(?:[<"]([^>"]+)[>"])?', re.M)


def _include_consumers(
    registry: NativeTestRegistry, inputs: set[str], sources: dict[str, set[str]],
) -> dict[str, set[str]]:
    """Follow literal includes backwards. Ambiguous basenames retain every candidate."""
    if not inputs or registry.root is None:
        return {}
    root = registry.root
    parents: dict[str, set[str]] = defaultdict(set)
    readers: dict[str, set[str]] = defaultdict(set)

    def includes(file: Path, *, fixture: bool) -> set[str]:
        names = set()
        data = file.read_bytes().removeprefix(b"\xef\xbb\xbf").replace(b"\\\n", b"").replace(b"\\\r\n", b"")
        for match in _INCLUDE.finditer(data):
            literal = match[1]
            if literal:
                names.add(literal.decode("utf-8", "replace").replace("\\", "/").split("/")[-1].casefold())
            elif fixture:
                # A computed include could refer to any changed fixture.
                names.update(inputs)
        return names

    def fail(error: OSError) -> None:
        raise error

    for source, owners in sources.items():
        for name in includes(root / source, fixture=True):
            readers[name].update(owners)
            # Some translation units include another registered .cpp with different defines.
            parents[name].add(PurePosixPath(source).name.casefold())
    scan_production = any(PurePosixPath(name).suffix in _HEADERS for name in inputs)
    for project in registry.projects:
        directories = []
        if scan_production:
            directories.append(((root / project.descriptor).parent / "Source", False))
        if project.test_root:
            directories.append((root / project.test_root, True))
        for directory, fixture in directories:
            if not directory.exists():
                continue
            for base, dirs, files in os.walk(directory, onerror=fail):
                dirs[:] = [d for d in dirs if not d.startswith(".") and (fixture or d != "ThirdParty")]
                for filename in files:
                    if os.path.splitext(filename)[1].casefold() in _HEADERS:
                        for name in includes(Path(base) / filename, fixture=fixture):
                            parents[name].add(filename.casefold())

    result: dict[str, set[str]] = {}
    for header in inputs:
        seen: set[str] = set()
        pending = {header}
        owners = set()
        while pending:
            name = pending.pop()
            seen.add(name)
            owners.update(readers.get(name, ()))
            pending.update(parents[name] - seen)
        result[header] = owners
    return result


def analyze_affected_tests(
    registry: NativeTestRegistry,
    changed_paths: tuple[str, ...],
) -> AffectedTestSelection:
    ordinary_targets = tuple(
        target
        for target in registry.targets
        if not target.characterization and not target.qualification
    )
    registry_modules = {
        _key(module): module
        for target in ordinary_targets
        for module in target.modules
    }
    sources: dict[str, set[str]] = defaultdict(set)
    source_owners: dict[str, set[str]] = defaultdict(set)
    for target in registry.targets:
        for source in target.sources:
            sources[source].add(target.name)
            source_owners[source.casefold()].add(target.name)
    ordinary_names = {target.name for target in ordinary_targets}
    opt_in_sources = False
    modules: set[str] = set()
    direct_target_names: set[str] = set()
    all_reasons: set[str] = set()
    projects: set[str] = set()

    excluded = {source.casefold() for source in registry.excluded_sources}
    excluded_paths: list[str] = []
    paths = [PurePosixPath(path.replace("\\", "/")) for path in changed_paths]
    inputs = {
        path.name.casefold() for path in paths
        if not path.as_posix().casefold().startswith(_DOCUMENTATION_PREFIXES)
        and (path.suffix.casefold() in _HEADERS
             or path.as_posix().casefold() in source_owners
             or path.as_posix().casefold() in excluded)
    }
    scan_failure = ""
    try:
        consumers = _include_consumers(registry, inputs, sources)
    except OSError as error:
        # Never narrow a selection with a partial index.
        consumers = {}
        scan_failure = f"cannot read native-test include dependencies ({error})"
    decisions: list[str] = []
    selected_names: set[str] = set()

    for original in paths:
        path = original.as_posix().casefold()
        owner = next((project for project in registry.projects
                      if project.test_root and path.startswith(project.test_root.casefold().rstrip("/") + "/")), None)
        matched = source_owners.get(path, set())
        included = consumers.get(original.name.casefold(), set())
        direct = (matched | included) & ordinary_names
        names: set[str] = set()
        rules: list[str] = []
        fallback = ""
        if path.startswith(_DOCUMENTATION_PREFIXES) or original.name.casefold() == "agents.md":
            rules.append("documentation")
        elif path == "durin.dworkspace":
            fallback = "workspace project membership changed"
        elif path.startswith(_NATIVE_TEST_INFRASTRUCTURE_PREFIXES) or path in _NATIVE_TEST_INFRASTRUCTURE_FILES:
            fallback = "shared native-test discovery or execution infrastructure changed"
        elif scan_failure and original.name.casefold() in inputs:
            fallback = scan_failure
        elif owner or path.startswith(_NATIVE_TEST_PREFIX):
            exists = registry.root is not None and (registry.root / original).is_file()
            names.update(direct)
            if matched or (owner and exists and included):
                opt_in_sources |= not names
                rules.append("registered source" if matched else "include consumers")
                if not names:
                    rules.append("opt-in only")
            elif owner and exists and path in excluded:
                excluded_paths.append(original.as_posix())
                rules.append("excluded by configuration")
            elif owner:
                projects.add(owner.name)
                names.update(t.name for t in ordinary_targets if t.project == owner.name)
                rules.append(f"project fallback {owner.name}")
            else:
                fallback = "native-test source ownership is unknown"
            direct_target_names.update(direct)
        elif any(path == project.descriptor.casefold() for project in registry.projects):
            fallback = "project module or test declaration changed"
        else:
            # Production-private sources and header dependencies supplement module coverage.
            names.update(direct)
            direct_target_names.update(names)
            if names:
                rules.append(f"{len(names)} test consumers")
            module = _source_module(path, registry_modules)
            if module:
                modules.add(module)
                names.update(t.name for t in ordinary_targets if module in t.modules)
                rules.append(f"module {module}")
            elif path.startswith("cmake/") or path.endswith("/cmakelists.txt"):
                fallback = "unbounded CMake build graph changed"
            elif path.startswith(("engine/source/", "engine/content/")):
                fallback = "runtime input outside a registered module changed"

        if fallback:
            all_reasons.add(fallback)
            rules.append(fallback)
            names = ordinary_names
        elif direct:
            rules.append("owners " + ", ".join(sorted(direct)))
        decisions.append(f"{original}: {', '.join(rules) or 'unrelated'} "
                         f"({len(names)} matched, +{len(names - selected_names)})")
        selected_names.update(names)

    selected = tuple(target for target in ordinary_targets if target.name in selected_names)
    reasons: list[str] = []
    if projects:
        reasons.append(f"changed native-test projects: {', '.join(sorted(projects))}")
    if modules:
        reasons.append(f"changed modules: {', '.join(sorted(modules))}")
    if direct_target_names:
        reasons.append(f"changed native-test targets: {', '.join(sorted(direct_target_names))}")
    reasons.extend(sorted(all_reasons))
    if opt_in_sources:
        reasons.append("changed test sources include opt-in coverage; qualification and characterization remain excluded")
    if excluded_paths:
        reasons.append(f"excluded by configuration: {', '.join(excluded_paths)}")
    if not reasons:
        reasons.append("no changed path requires native-test coverage")

    return AffectedTestSelection(
        changed_paths=changed_paths,
        decisions=tuple(decisions),
        modules=tuple(sorted(modules)),
        domains=(),
        targets=() if all_reasons else selected,
        run_all=bool(all_reasons),
        reasons=tuple(reasons),
        projects=tuple(sorted(projects)),
    )
