"""Publish/package the declared export tool component; never invoked by the worker."""
import json
import os
import shutil
import subprocess
from pathlib import Path

from .file_utils import file_sha256, write_if_changed


def write(path, value):
    path.parent.mkdir(parents=True, exist_ok=True)
    path.write_text(json.dumps(value, indent=2), encoding="utf-8")


def generate_backend(engine, runtime, cmake, output):
    """Configure-time product sets; clients never reconstruct build output paths."""
    from durin_build.cmake_presets import preset_build_directory, preset_cache_string, resolve_configure_presets
    from durin_build.workspace import load_workspace_manifest

    root = engine.parent
    manifest = json.loads((root / "CMakePresets.json").read_text(encoding="utf-8"))
    presets = resolve_configure_presets(manifest)
    visible = {p["name"] for p in manifest["configurePresets"] if not p.get("hidden", False)}
    projects = [entry.name for entry in load_workspace_manifest(root)]
    games = []
    for preset in presets.values():
        cache = lambda key: preset_cache_string(preset, key, required=False)
        configuration = cache("CMAKE_BUILD_TYPE")
        if preset.name not in visible or cache("DURIN_RUNTIME_VARIANT") != "DurinGame" or configuration not in {"Debug", "Release"}:
            continue
        system = cache("CMAKE_SYSTEM_NAME")
        hosts = preset.values.get("vendor", {}).get("microsoft.com/VisualStudioSettings/CMake/1.0", {}).get("hostOS", [])
        platform = "MacOS" if system == "Darwin" or (not system and hosts == ["macOS"]) else "Win64" if system == "Windows" or (not system and hosts == ["Windows"]) else None
        if platform is None:
            raise ValueError("Game preset needs CMAKE_SYSTEM_NAME or an explicit hostOS: " + preset.name)
        artifacts = preset_build_directory(preset, root=root)
        for project in projects:
            games.append(dict(Project=project, Platform=platform, Name=preset.name, Configuration=configuration,
                              TargetReceipt=str(artifacts / "TargetReceipts" / project / configuration / "TargetReceipt.json"),
                              ArtifactsRoot=str(artifacts), DependenciesRoot=str(engine / "External")))
    backend = dict(SchemaVersion=1, Kind="source-stage", WorkingDirectory=str(root), CMake=str(cmake),
                   AssetTool=str(runtime / ("DurinAssetTool.exe" if os.name == "nt" else "DurinAssetTool")), Games=games)
    if os.name == "nt":
        backend["Environment"] = {k: os.environ[k] for k in ("PATH", "INCLUDE", "LIB", "LIBPATH") if k in os.environ}
    write_if_changed(output, json.dumps(backend, indent=2), newline=os.linesep)


def mac_loader_name(source):
    # Linker aliases can differ from the Mach-O install name used by dyld.
    lines = subprocess.check_output(["otool", "-arch", "arm64", "-D", source], text=True).splitlines()
    if len(lines) != 2 or lines[1] != "@rpath/" + Path(lines[1]).name:
        raise ValueError(f"Expected a colocated macOS library: {source}")
    return Path(lines[1]).name


def publish(recipe, runtime, engine, compatibility, abi, backend_file, platform):
    runtime.mkdir(parents=True, exist_ok=True)
    files = {}
    for line in recipe.read_text(encoding="utf-8").splitlines():
        if not line.strip():
            continue
        source = Path(line)
        name = mac_loader_name(source) if platform == "MacOS" and source.suffix == ".dylib" else source.name
        dest = runtime / name
        digest = file_sha256(source)
        if dest.name in files and files[dest.name] != digest:
            raise ValueError("Conflicting tool component file: " + dest.name)
        if source.resolve() != dest.resolve():
            shutil.copy2(source, dest)
        files[dest.name] = digest
    backend = runtime / "ExportBackend.json"
    data = json.loads(backend_file.read_text(encoding="utf-8"))
    if platform not in {"MacOS", "Win64"}:
        raise ValueError("Unsupported export component platform")
    mac = platform == "MacOS"
    asset_tool = "DurinAssetTool" if mac else "DurinAssetTool.exe"
    data.update(Component="ExportComponent.json", AssetTool=asset_tool, PolicyFile="ExportPolicy.json")
    write(backend, data)
    shutil.copy2(engine / "Source/Developer/GameExport/Contracts" / ("macos-system-v1.json" if mac else "win64-system-v1.json"), runtime / "ExportPolicy.json")
    for item in [backend, runtime / "ExportPolicy.json"]:
        files[item.name] = file_sha256(item)
    for schema in (engine / "Source/Developer/GameExport/Contracts").glob("*.schema.json"):
        target = runtime / "Contracts" / schema.name
        target.parent.mkdir(exist_ok=True)
        shutil.copy2(schema, target)
        files[target.relative_to(runtime).as_posix()] = file_sha256(target)
    component = dict(SchemaVersion=1, Name="DurinExportTool", ProtocolVersion=1,
                     EngineBuild="source:" + compatibility, Platform=platform, Architecture="arm64" if mac else "x64", ToolchainABI=abi,
                     DefaultBackend="source", EngineRoot=str(engine), Worker="DurinExportTool" if mac else "DurinExportTool.exe", AssetTool=asset_tool,
                     Capabilities=["preview", "stage-prebuilt", "export-prebuilt", "build-source", "cook", "verify", "archive"],
                     Files=[dict(Path=p, Sha256=h) for p, h in sorted(files.items())],
                     Schemas=sorted(p for p in files if p.startswith("Contracts/")), ProviderMetadata=[], BackendMetadata="ExportBackend.json")
    write(runtime / "ExportComponent.json", component)


def bundle(component_file, project, receipt_file, destination, cook=None):
    """Build an isolated reuse-only component from explicit tool/product receipts."""
    from durin_build.workspace import load_workspace_manifest

    if destination.exists():
        raise ValueError("Bundle destination must be new")
    component = json.loads(component_file.read_text(encoding="utf-8"))
    receipt = json.loads(receipt_file.read_text(encoding="utf-8"))
    engine = Path(component["EngineRoot"]).resolve()
    workspace = engine.parent
    project = project.resolve()
    projects = load_workspace_manifest(workspace)
    if not any(entry.path == project and entry.name == receipt["Identity"]["Project"] for entry in projects):
        raise ValueError(f"Project does not match the workspace and receipt: {project}")
    root = component_file.parent
    destination.mkdir(parents=True)
    for record in component["Files"]:
        source = (root / record["Path"]).resolve()
        if not source.is_relative_to(root.resolve()) or file_sha256(source) != record["Sha256"]:
            raise ValueError("Stale/invalid component input: " + record["Path"])
        target = destination / record["Path"]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    # Only declared project catalog descriptors, not build trees or native source.
    metadata = [workspace / "Durin.dworkspace", *(entry.path for entry in projects)]
    builtin_plugins = engine / "BuiltinPlugins.json"
    if builtin_plugins.is_file():
        metadata.append(builtin_plugins)
    for entry in projects:
        plugins = entry.path.parent / "Configs/Plugins.json"
        if plugins.is_file():
            metadata.append(plugins)
        for folder, pattern in [("Source", "*.dmodule"), ("Plugins", "*.dmodule"), ("Plugins", "*.dplugin")]:
            metadata.extend((entry.path.parent / folder).rglob(pattern))
    for source in metadata:
        target = destination / "Metadata" / source.relative_to(workspace)
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    backend_source = json.loads((root / component["BackendMetadata"]).read_text(encoding="utf-8"))
    games = [g for g in backend_source["Games"] if g.get("Project") == receipt["Identity"]["Project"] and g["Configuration"] == receipt["Identity"]["Configuration"] and g.get("Platform", "Win64") == receipt["Identity"].get("Platform", "Win64")]
    if len(games) != 1:
        raise ValueError("One matching source product set is required")
    roots = dict(Engine=engine, Project=project.parent, Artifacts=Path(games[0]["ArtifactsRoot"]), Dependencies=Path(games[0]["DependenciesRoot"]))
    targets = dict(Engine=destination / "Metadata/Engine", Project=destination / "Products/Project",
                   Artifacts=destination / "Products/Artifacts", Dependencies=destination / "Products/Dependencies")
    for product in receipt["Products"]:
        source_record = product["Source"]
        source = (roots[source_record["Root"]] / source_record["Path"]).resolve()
        if not source.is_relative_to(roots[source_record["Root"]].resolve()) or file_sha256(source) != product["Sha256"]:
            raise ValueError("Stale/invalid native product")
        target = targets[source_record["Root"]] / source_record["Path"]
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)
    for target in targets.values():
        target.mkdir(parents=True, exist_ok=True)
    shutil.copy2(receipt_file, destination / "TargetReceipt.json")
    backend = dict(SchemaVersion=1, Kind="prebuilt-stage", Component="ExportComponent.json",
                   TargetReceipt="TargetReceipt.json", ArtifactsRoot="Products/Artifacts",
                   DependenciesRoot="Products/Dependencies", ProjectProductsRoot="Products/Project",
                   PolicyFile="ExportPolicy.json", AssetTool=component["AssetTool"],
                   CMake="cmake.exe" if component["Platform"] == "Win64" else backend_source["CMake"])
    write(destination / "ExportBackend.json", backend)
    if cook:
        subprocess.run([root / component["Worker"], "copy-prebuilt-cook", cook, destination / "TargetReceipt.json", destination / "Cook"], check=True)
        backend["CookDirectory"] = "Cook"
        write(destination / "ExportBackend.json", backend)
    component.update(DefaultBackend="prebuilt", EngineRoot="Metadata/Engine", Capabilities=["preview", "stage-prebuilt", "export-prebuilt", "verify", "archive"])
    component["Files"] = [dict(Path=p.relative_to(destination).as_posix(), Sha256=file_sha256(p))
                          for p in sorted(destination.rglob("*")) if p.is_file() and p.name != "ExportComponent.json"]
    write(destination / "ExportComponent.json", component)
