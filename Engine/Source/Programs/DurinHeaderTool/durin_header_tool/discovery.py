"""Discover the reflection inputs needed to construct the native build graph."""
import hashlib
import json
import os
from pathlib import Path

from durin_header_tool import config, io
from durin_header_tool.model.generated_output import generated_output_names
from durin_header_tool.model.source import TYPE_MARKERS
from durin_header_tool.parser.annotation_parser import has_type_annotation
from durin_header_tool.parser.preprocessor import active_source, parser_definitions
from durin_header_tool.parser.source_context import HeaderSourceContext, decode_header


_TYPE_BYTES = tuple(marker.encode() for marker in TYPE_MARKERS)


def is_reflected(path: Path) -> bool:
    data = path.read_bytes()
    if not any(marker in data for marker in _TYPE_BYTES):
        return False
    try:
        context = HeaderSourceContext(decode_header(data))
        # Native macro definitions can contain continuations unsupported by DHT.
        if not has_type_annotation(context):
            return False
        active, _ = active_source(context)
        return active is context or has_type_annotation(active)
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
        generated_output_names(name, headers)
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


def discover(modules, manifest: Path | None = None):
    """Populate every module before any consumer resolves export dependencies."""
    roots = {name: config.get_module_config(name).module_dir.as_posix() for name in modules}
    for name, headers in _scan(roots, manifest, check=False).items():
        module = config.get_module_config(name)
        module.reflect_headers = headers
        module.resolved_exports = None


def check_manifest(manifest: Path, _project_files=()):
    """Let CMake recreate missing or obsolete configure inputs."""
    try:
        roots = json.loads(manifest.with_suffix(".inputs").read_bytes())["modules"]
    except (FileNotFoundError, ValueError, TypeError, KeyError):
        manifest.touch()
        return
    _scan(roots, manifest, check=True)
