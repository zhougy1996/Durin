"""Generate the configure-time export backend from workspace Game presets."""
import json
import os

from .file_utils import write_if_changed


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
