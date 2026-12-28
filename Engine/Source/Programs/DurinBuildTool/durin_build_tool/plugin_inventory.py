"""Publish the project's selected native artifacts without inferring membership from DLL scans."""
import json
from pathlib import Path
import shutil

from durin_build.build_depfile import write_depfile

from .build_identity import read_identity
from .file_utils import file_sha256


def _read_inventory(inputs: Path):
    identity, _, rows = read_identity(inputs, game=False)
    modules = []
    sources = {}
    paths = {}
    reading_sources = False
    for row in rows:
        if row.values == ["---"] and not reading_sources:
            reading_sources = True
        elif not reading_sources:
            module, owner, dependencies = row.fields(3, tagged=False)
            modules.append((row, module, owner, dependencies))
        else:
            name, path = row.fields(2, tagged=False)
            if not name or not path or name in sources:
                raise row.error(f"Invalid or duplicate plugin binary: {name}")
            if not Path(path).is_file():
                raise row.error(f"Missing plugin binary file for {name}: {path}")
            sources[name] = path
            paths[name] = "Runtime/" + Path(path).name
    if not reading_sources:
        raise ValueError(f"{inputs}:{len(identity) + len(rows) + 1}: Missing '---' before plugin binaries")
    if len(set(paths.values())) != len(paths):
        raise ValueError("Native dependency filenames collide in plugin build closure")

    binaries = []
    for row, module, owner, dependencies in modules:
        names = [name for name in dependencies.split(";") if name]
        for name in [module, *names]:
            if name not in paths:
                raise row.error(f"Plugin module {module} references missing binary {name}")
        binaries.append(dict(Module=module, Owner=owner, Path=paths[module],
                             RuntimeDependencies=sorted({paths[name] for name in names})))
    return identity, sources, paths, binaries


def publish(catalog_file: Path, inputs: Path, output: Path, depfile: Path | None = None):
    identity, sources, paths, binaries = _read_inventory(inputs)
    core_sha = file_sha256(Path(sources["Core"])) if "Core" in sources else None
    catalog = json.loads(catalog_file.read_text(encoding="utf-8"))
    manifest = dict(SchemaVersion=2, Inputs=catalog["Inputs"],
                    Identity=identity.manifest(core_sha), Binaries=binaries)
    for name, source in sources.items():
        target = output / paths[name]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    output.mkdir(parents=True, exist_ok=True)
    destination = output / "PluginBuild.json"
    if depfile:
        # Track staged copies by their resolved filenames so removing one
        # invalidates the inventory even when the original DLL is current.
        write_depfile(depfile, destination, (output / path for path in paths.values()))
    temporary = destination.with_suffix(".tmp")
    temporary.write_text(json.dumps(manifest, sort_keys=True, indent=2) + "\n", encoding="utf-8")
    temporary.replace(destination)
    return manifest
