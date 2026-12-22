"""Discover the reflection inputs needed to construct the native build graph."""
import hashlib
import json
import os
from pathlib import Path
import re

from durin_header_tool import config, io
from durin_header_tool.model.generated_output import validate_unique_reflected_header_stems
from durin_header_tool.model.source import TYPE_MARKERS
from durin_header_tool.parser.preprocessor import active_source, parser_definitions
from durin_header_tool.parser.source_context import HeaderSourceContext


_TYPE = re.compile(r"\b(?:" + "|".join(TYPE_MARKERS) + r")\b")
_TYPE_BYTES = tuple(marker.encode() for marker in TYPE_MARKERS)


def is_reflected(path: Path) -> bool:
    data = path.read_bytes()
    if not any(marker in data for marker in _TYPE_BYTES):
        return False
    try:
        source = data.decode("utf-8-sig").replace("\r\n", "\n")
        context = HeaderSourceContext(source)
        # Macro definition headers can contain native continuations unsupported by DHT.
        if not any(context.scanner.is_code_position(match.start())
                   and not source[source.rfind("\n", 0, match.start()) + 1:match.start()].lstrip().startswith("#")
                   for match in _TYPE.finditer(source)):
            return False
        context, _ = active_source(context)
        return any(context.scanner.is_code_position(match.start())
                   for match in _TYPE.finditer(context.source))
    except ValueError as error:
        raise ValueError(f"{path}: {error}") from error


def candidates(module_dir: Path):
    platform = "Windows" if config.ARCH == "Win64" else config.ARCH
    excluded = {"Windows", "MacOS", "Linux"} - {platform}

    def walk(directory):
        with os.scandir(directory) as entries:
            for entry in entries:
                if entry.is_dir(follow_symlinks=False):
                    if entry.name not in excluded:
                        yield from walk(entry.path)
                elif entry.name.lower().endswith((".h", ".hpp")) and entry.is_file():
                    yield entry

    for folder in ("Public", "Private"):
        directory = module_dir / folder
        if directory.is_dir():
            yield from walk(directory)


def enabled_modules():
    return sorted(set().union(*(
        config.collect_enabled_modules_for_project(project, config.RUNTIME_VARIANT)
        for project in config.project_config.PROJECT_CONFIGS
    )))


def _cached_files(cache: Path, context: list) -> dict:
    try:
        saved = json.loads(cache.read_bytes())
    except (OSError, ValueError):
        return {}
    if isinstance(saved, dict) and saved.get("context") == context and isinstance(saved.get("files"), dict):
        return saved["files"]
    return {}


def _classify(entry: os.DirEntry, record) -> list:
    stat = entry.stat()
    stamp = [stat.st_mtime_ns, stat.st_size]
    if (isinstance(record, list) and len(record) == 3 and record[:2] == stamp
            and isinstance(record[2], bool)):
        return record
    return [*stamp, is_reflected(Path(entry))]


def _write_depfile(manifest: Path, files: dict):
    # Depfile inputs may disappear before CMake checks its source globs.
    def escape(path):
        return path.replace("$", "$$").replace(" ", "\\ ").replace("#", "\\#")

    deps = " ".join(escape(path) for path in sorted(files))
    io.generate_file(manifest.with_suffix(".d"), f"{escape(manifest.as_posix())}: {deps}\n")


def _scan(roots: dict[str, str], manifest: Path | None, *, check: bool):
    context = [config.TOOL_FINGERPRINT, config.ARCH, config.RUNTIME_VARIANT, parser_definitions()]
    previous = _cached_files(manifest.with_suffix(".cache"), context) if manifest else {}
    files = {}
    result = {}
    for name, root in roots.items():
        module_dir = Path(root)
        headers = []
        for entry in candidates(module_dir):
            key = entry.path.replace(os.sep, "/")
            files[key] = _classify(entry, previous.get(key))
            if files[key][2]:
                header = Path(entry).relative_to(module_dir).as_posix()
                if any(c in header for c in '";$\r\n'):
                    raise ValueError(f"Unsupported character in reflected header path: {key}")
                headers.append(header)
        validate_unique_reflected_header_stems(headers)
        result[name] = sorted(headers)

    if manifest:
        state = json.dumps({"context": context, "files": files}, sort_keys=True)
        io.generate_file(manifest.with_suffix(".cache"), state)
        if check:
            _write_depfile(manifest, files)
        else:
            # Refresh Ninja's depfile after a glob change even for ordinary headers.
            digest = hashlib.sha256(json.dumps(sorted(files)).encode()).hexdigest()
            inputs = {"modules": roots, "candidates": digest}
            io.generate_file(manifest.with_suffix(".inputs"), json.dumps(inputs, sort_keys=True))
        io.generate_file(manifest, json.dumps(result, sort_keys=True, indent=2) + "\n")
    return result


def _module_roots(modules):
    return {name: config.get_module_config(name).module_dir.as_posix() for name in modules}


def discover(modules, manifest: Path | None = None):
    """Populate every module before any consumer resolves export dependencies."""
    roots = _module_roots(modules)
    for name, headers in _scan(roots, manifest, check=False).items():
        config.get_module_config(name).reflect_headers = headers


def check_manifest(manifest: Path, project_files=()):
    """Use the module selection already resolved by CMake preparation."""
    inputs = json.loads(manifest.with_suffix(".inputs").read_bytes())
    if isinstance(inputs, list):
        # Ninja may run the previous tree's check before CMake regenerates it.
        config.init_configs(project_files)
        roots = _module_roots(enabled_modules())
    else:
        roots = inputs["modules"]
    _scan(roots, manifest, check=True)


def load_manifest(path: Path):
    for name, headers in json.loads(path.read_bytes()).items():
        config.get_module_config(name).reflect_headers = headers
