"""Tool component recipes remain independent of the source-development client."""
import hashlib
import json
from pathlib import Path
import sys
import pytest

ROOT = Path(__file__).resolve().parents[5]
sys.path.insert(0, str(ROOT / "Engine/Source/Programs/DurinBuildTool"))
from durin_build_tool import export_component as component
from durin_build_tool.cli import main
from durin_build_tool.export_backend import generate_backend
from durin_build_tool.export_component_inputs import plan


def test_export_plan_selects_platform_binaries_and_matching_dependencies(tmp_path):
    graph = tmp_path / "targets.tsv"
    graph.write_text(
        "EXECUTABLE\t\tFALSE\ttool\t$<TARGET_RUNTIME_DLLS:Tool>\n"
        "MODULE_LIBRARY\t\tTRUE\tplugin\tunused\n"
        "SHARED_LIBRARY\t\tTRUE\tshared\tunused\n"
        "UNKNOWN_LIBRARY\t/vendor/lib.1.dylib\tTRUE\tdylib\tunused\n"
        "UNKNOWN_LIBRARY\t/vendor/lib.a\tTRUE\tarchive\tunused\n"
        "STATIC_LIBRARY\t\tFALSE\tstatic\tunused\n"
        "INTERFACE_LIBRARY\t\tFALSE\theaders\tunused\n",
        encoding="utf-8",
    )
    recipe, dependencies = plan("Win64", "cmake.exe", graph)
    assert dependencies == ["cmake.exe", "tool", "$<TARGET_RUNTIME_DLLS:Tool>", "plugin", "shared"]
    assert recipe == "cmake.exe\ntool\n$<JOIN:$<TARGET_RUNTIME_DLLS:Tool>,\n>\nplugin\nshared\n"
    recipe, dependencies = plan("MacOS", "cmake", graph)
    assert recipe.splitlines() == dependencies == ["tool", "plugin", "shared", "dylib"]


def fixture(tmp_path, platform="Win64"):
    workspace = tmp_path / "workspace"
    engine = workspace / "Engine"
    project = workspace / "Example/Example.dproject"
    for file, data in [(workspace / "Durin.dworkspace", '{"Projects":["Engine/Engine.dproject","Example/Example.dproject"]}'),
                       (engine / "Engine.dproject", '{"ProjectName":"Engine"}'),
                       (project, '{"ProjectName":"Example"}'),
                       (engine / "Source/Runtime/Native/Native.dmodule", '{}'),
                       (engine / "Source/Runtime/Native/Secret.cpp", 'source unavailable after packaging'),
                       (engine / "Source/Developer/GameExport/Contracts/win64-system-v1.json", '{}'),
                       (engine / "Source/Developer/GameExport/Contracts/macos-system-v1.json", '{"SystemPolicy":"macos-system-v1"}'),
                       (engine / "Source/Developer/GameExport/Contracts/example.schema.json", '{}')]:
        file.parent.mkdir(parents=True, exist_ok=True)
        file.write_text(data)
    (engine / "CMakeLists.txt").touch()
    (project.parent / "CMakeLists.txt").touch()
    files = tmp_path / "inputs"
    files.mkdir()
    names = (["DurinExportTool", "DurinAssetTool", "libNative.dylib"] if platform == "MacOS"
             else ["DurinExportTool.exe", "DurinAssetTool.exe", "cmake.exe", "Native.dll"])
    for name in names:
        (files / name).write_text(name)
    recipe = tmp_path / "recipe"
    recipe.write_text("\n".join(str(p) for p in files.iterdir()))
    runtime = tmp_path / "runtime"
    backend = tmp_path / "backend.json"
    backend.write_text(json.dumps(dict(SchemaVersion=1, Kind="source-stage", Games=[dict(Project="Example", Configuration="Release", ArtifactsRoot=str(tmp_path / "artifacts"), DependenciesRoot=str(engine / "External"))])))
    component.publish(recipe, runtime, engine, "test", backend, platform)
    return engine, project, runtime, recipe


def test_mac_component_publishes_native_tool_names_and_policy(tmp_path, monkeypatch):
    monkeypatch.setattr(component.subprocess, "check_output", lambda args, **kw: "image:\n@rpath/libNative.1.dylib\n")
    _, _, runtime, _ = fixture(tmp_path, "MacOS")
    metadata = json.loads((runtime / "ExportComponent.json").read_text())
    assert (metadata["Platform"], metadata["Architecture"]) == ("MacOS", "arm64")
    assert metadata["Worker"] == "DurinExportTool"
    assert (runtime / "libNative.1.dylib").read_text() == "libNative.dylib"
    assert metadata["AssetTool"] == "DurinAssetTool"
    assert json.loads((runtime / "ExportPolicy.json").read_text())["SystemPolicy"] == "macos-system-v1"


def test_component_inventory_binds_worker_tools_and_metadata(tmp_path):
    _, _, runtime, _ = fixture(tmp_path)
    value = json.loads((runtime / "ExportComponent.json").read_text())
    assert value["DefaultBackend"] == "source"
    files = {f["Path"]: f["Sha256"] for f in value["Files"]}
    assert {value["Worker"], value["BackendMetadata"], value["AssetTool"], "ExportPolicy.json"} <= files.keys()
    assert all(hashlib.sha256((runtime / p).read_bytes()).hexdigest() == h for p, h in files.items())


def test_bundle_uses_receipt_products_and_catalog_metadata_without_native_source(tmp_path, monkeypatch):
    engine, project, runtime, _ = fixture(tmp_path)
    (engine / "BuiltinPlugins.json").write_text('{"Descriptors":["Built/Built.dplugin"]}')
    for root, name in ((engine, "Built"), (project.parent, "Group/Extra")):
        plugin = root / "Plugins" / name
        (plugin / "Native").mkdir(parents=True)
        (plugin / f"{plugin.name}.dplugin").write_text(json.dumps({
            "SchemaVersion": 1, "Id": plugin.name,
            "Modules": [{"Name": plugin.name, "Path": "Native", "Host": "Editor", "Phase": "EditorReady"}],
        }))
        (plugin / f"Native/{plugin.name}.dmodule").write_text("{}")
        (plugin / "Native/Other.dmodule").touch()
        (plugin / "Native/Nested.dplugin").touch()
        (plugin / "Native/Secret.hpp").touch()
    (engine / "Plugins/Unlisted.dplugin").touch()
    (project.parent / "Configs").mkdir()
    (project.parent / "Configs/Plugins.json").write_text('{"Plugins":{}}')
    product = engine / "Native.dll"
    product.write_text("native product")
    receipt = tmp_path / "TargetReceipt.json"
    receipt.write_text(json.dumps(dict(SchemaVersion=2, Status="succeeded", Identity=dict(Project="Example", Configuration="Release"), Products=[dict(Source=dict(Root="Engine", Path="Native.dll"), Sha256=hashlib.sha256(product.read_bytes()).hexdigest())])))
    cook = tmp_path / "cook"
    (cook / "Logs").mkdir(parents=True)
    (cook / "CookManifest.bin").write_text("manifest")
    (cook / "Logs/discard.log").write_text("log")
    dest = tmp_path / "bundle"
    def copy_declared(args, *, check):
        assert check and args == [runtime / "DurinExportTool.exe", "copy-prebuilt-cook", cook, dest / "TargetReceipt.json", dest / "Cook"]
        args[-1].mkdir()
        (args[-1] / "CookManifest.bin").write_bytes((cook / "CookManifest.bin").read_bytes())

    monkeypatch.setattr(component.subprocess, "run", copy_declared)
    assert main([
        "bundle-export-component", "--component", str(runtime / "ExportComponent.json"),
        "--project", str(project), "--receipt", str(receipt), "--output", str(dest), "--cook", str(cook),
    ]) == 0
    assert (dest / "Cook/CookManifest.bin").read_text() == "manifest"
    assert not list(dest.rglob("*.cpp"))
    assert (dest / "Metadata/Engine/Source/Runtime/Native/Native.dmodule").exists()
    assert (dest / "Metadata/Engine/BuiltinPlugins.json").is_file()
    for root, name in (("Engine", "Built"), ("Example", "Group/Extra")):
        plugin = dest / "Metadata" / root / "Plugins" / name
        assert (plugin / f"{plugin.name}.dplugin").is_file()
        assert [p.name for p in (plugin / "Native").iterdir()] == [f"{plugin.name}.dmodule"]
    assert not (dest / "Metadata/Engine/Plugins/Unlisted.dplugin").exists()
    assert (dest / "Metadata/Example/Configs/Plugins.json").is_file()
    assert (dest / "Metadata/Engine/Native.dll").read_bytes() == product.read_bytes()
    assert not (dest / "Cook/Logs").exists()
    data = json.loads((dest / "ExportComponent.json").read_text())
    assert data["DefaultBackend"] == "prebuilt" and "build-source" not in data["Capabilities"]
    assert all(hashlib.sha256((dest / f["Path"]).read_bytes()).hexdigest() == f["Sha256"] for f in data["Files"])
    with pytest.raises(ValueError, match="new"):
        component.bundle(runtime / "ExportComponent.json", project, receipt, dest, cook)


def test_recipe_rejects_conflicting_loader_file_names(tmp_path):
    engine, _, runtime, recipe = fixture(tmp_path)
    another = tmp_path / "different/Native.dll"
    another.parent.mkdir()
    another.write_text("different")
    recipe.write_text(recipe.read_text() + "\n" + str(another))
    with pytest.raises(ValueError, match="Conflicting"):
        component.publish(recipe, runtime, engine, "test", tmp_path / "backend.json", "Win64")


def test_generated_products_follow_resolved_preset_paths_and_platforms(tmp_path):
    engine = tmp_path / "Engine"
    engine.mkdir()
    (engine / "Engine.dproject").write_text('{"ProjectName":"Engine"}')
    (engine / "CMakeLists.txt").touch()
    example = tmp_path / "Game Files"
    example.mkdir()
    (example / "Example.dproject").write_text('{"ProjectName":"Example"}')
    (example / "CMakeLists.txt").touch()
    (tmp_path / "Durin.dworkspace").write_text('{"Projects":["Engine/Engine.dproject","Game Files/Example.dproject"]}')
    (tmp_path / "CMakePresets.json").write_text(json.dumps(dict(version=3, configurePresets=[
        dict(name="base", hidden=True, vendor={"microsoft.com/VisualStudioSettings/CMake/1.0":{"hostOS":["Windows"]}}, cacheVariables=dict(DURIN_RUNTIME_VARIANT="DurinGame", CMAKE_BUILD_TYPE="Release")),
        dict(name="CustomGame", inherits="base", binaryDir="${sourceDir}/Different/Products"),
        dict(name="MacGame", binaryDir="${sourceDir}/MacProducts", cacheVariables=dict(DURIN_RUNTIME_VARIANT="DurinGame", CMAKE_BUILD_TYPE="Debug", CMAKE_SYSTEM_NAME="Darwin"))])))
    path = tmp_path / "backend.json"
    generate_backend(engine, tmp_path / "runtime", tmp_path / "cmake", path)
    games = json.loads(path.read_text())["Games"]
    assert [game["Project"] for game in games] == ["Engine", "Example", "Engine", "Example"]
    custom, mac = games[1::2]
    assert custom["Name"] == "CustomGame" and custom["Platform"] == "Win64"
    assert Path(custom["TargetReceipt"]) == tmp_path / "Different/Products/TargetReceipts/Example/Release/TargetReceipt.json"
    assert mac["Platform"] == "MacOS" and mac["Configuration"] == "Debug"

    stamp = path.stat().st_mtime_ns
    generate_backend(engine, tmp_path / "runtime", tmp_path / "cmake", path)
    assert path.stat().st_mtime_ns == stamp
    (example / "Example.dproject").write_text('{"ProjectName":"Mismatch"}')
    with pytest.raises(ValueError, match="Mismatch.dproject"):
        generate_backend(engine, tmp_path / "runtime", tmp_path / "cmake", path)
    assert path.stat().st_mtime_ns == stamp


def test_bundle_checks_workspace_and_receipt_before_copying(tmp_path):
    engine, project, runtime, _ = fixture(tmp_path)
    receipt = tmp_path / "receipt.json"
    receipt.write_text('{"SchemaVersion":2,"Status":"succeeded","Identity":{"Project":"Engine"}}')
    destination = tmp_path / "bundle"
    original = receipt.read_bytes()
    for invalid in ({"SchemaVersion": 1}, {"SchemaVersion": 2, "Status": "succeeded", "Unexpected": True}):
        receipt.write_text(json.dumps(invalid))
        with pytest.raises(ValueError, match="Rebuild GameReceipt"):
            component.bundle(runtime / "ExportComponent.json", project, receipt, destination)
        assert not destination.exists()
    receipt.write_bytes(original)
    with pytest.raises(ValueError, match="workspace and receipt"):
        component.bundle(runtime / "ExportComponent.json", project, receipt, destination)
    (engine.parent / "Durin.dworkspace").write_text('{"Projects":["Example/Example.dproject"]}')
    with pytest.raises(ValueError, match="begin with Engine"):
        component.bundle(runtime / "ExportComponent.json", project, receipt, destination)
    assert not destination.exists()
