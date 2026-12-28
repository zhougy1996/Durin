"""Qualify existing Win64 material producers and cooked consumers."""

import json
from pathlib import Path
import re
import sys
import tempfile

from msvc_evidence import MsvcBuild, compile_flags, has_external, preprocess, require

sys.path.insert(0, str(Path(__file__).resolve().parents[2] / "Source/Programs/DurinBuildTool"))
from durin_build_tool.target_receipt import publish


RUNTIME = {"Engine", "RenderCore", "Renderer", "ShaderFormat", "VulkanRHI", "Launch",
           "Water", "Sandbox", "DurinLauncher"}
PRODUCTION = {"MaterialEditor", "ShaderBuild", "DerivedDataCache"}
EDITOR = {"Engine", "RenderCore", "ShaderFormat", "MaterialEditor", "ShaderBuild", "WaterEditor"}
# Match capability families, independent of the expression catalog.
PRODUCERS = (
    b"@MIR@", b"?Build@DMaterialExpression", b"?GetMenuCategory@DMaterialExpression",
    b"?GetCreationName@DMaterialExpression", b"FUniformExpressionBuilder",
    b"SnapshotMaterialCompilerInput", b"GenerateMaterialProgramSlang", b"FMaterialGraphCapture",
    b"FMaterialCompilerEnvironment", b"PrepareMaterialShaderJobs", b"BuildMaterialShaderMapId",
    b"PrepareAuthoredShaders", b"RequestMaterialRecompile", b"BeginMaterialCook", b"Encode@FMaterialCookedMapCodec",
    b"IShaderBuildModule", b"FShaderCompilingManager", b"FShaderCompilerOutput",
    b"FShaderCompilerError", b"FShaderCompileOptions", b"FShaderCookedLibraryRecord", b"EncodeShaderCookedLibrary",
    b"EncodeMetadata@ShaderCompiledOutput", b"FinalizeMetalLibrary", b"DecodeShaderCode",
)
DECODE = b"?Decode@FMaterialCookedMapCodec@"


def reject_producers(data, origin):
    for marker in PRODUCERS:
        if marker in data:
            raise RuntimeError(f"{origin}: unexpected producer {marker.decode()}")


def check_api(build, entry, editor, headers, shared, producers):
    text = "".join(f'#include "{header}"\n' for header in headers)
    api = preprocess(build.root, compile_flags(entry), entry["file"], text)
    for token in shared:
        require(token in api, f"Incomplete {entry['file']} API probe: missing {token}")
    for token in producers:
        require((token in api) == editor, f"{entry['file']}: unexpected visibility of {token}")
    if not editor:
        require(not re.search(rb"\bMIR\s*::|namespace\s+(?:Durin::)?MIR\b", api), "Active Game MIR declarations")
        reject_producers(api, entry["file"])


def check_sources(build, objects, variant, editor):
    sources = {}
    for obj in objects:
        entry = build.commands[obj]
        path = Path(entry["file"])
        args = compile_flags(entry)
        flags = {arg[2:] for arg in args if arg.startswith(("-D", "/D"))}
        for key, value in (("DURIN_WITH_EDITOR", int(editor)), ("DURIN_WITH_EDITORONLY_DATA", int(editor)),
                           ("DURIN_RUNTIME_VARIANT", f'"{variant}"')):
            require({f for f in flags if f.partition("=")[0] == key} == {f"{key}={value}"},
                    f"{path}: unexpected {key}")
            require(not any(arg in (f"/U{key}", f"-U{key}") for arg in args), f"{path}: undefined {key}")
        if not editor:
            for module in PRODUCTION:
                require(f"/{module}/" not in entry["command"].replace("\\", "/"), f"{path} depends on {module}")
        sources[path.name] = entry
        if not editor and path.name.endswith(".gen.cpp"):
            reject_producers(path.read_bytes(), path)
            if path.name.startswith("Material"):
                header = path.with_suffix(".h")
                reject_producers(header.read_bytes(), header)
    for name in ("MaterialExpression", "MaterialFunction"):
        generated = Path(sources[name + ".gen.cpp"]["file"])
        require(variant in generated.parts and f"Z_Construct_DClass_D{name}" in generated.read_text(encoding="utf-8-sig"),
                f"Missing {variant} registration in {generated}")
    materials = Path("Engine/Source/Runtime/Engine/Public/Materials")
    check_api(build, sources["MaterialInterface.cpp"], editor,
              [f"Materials/{h.name}" for h in sorted(materials.glob("*.h"))],
              [b"GetMaterialResourceStatus", b"DMaterialExpression", b"IsCompleteDefaultSurface"],
              [b"GetMenuCategory", b"GetCreationName", b"MIR::FEmitter", b"GenerateMaterialProgramSlang"])
    check_api(build, sources["ShaderCookedLibrary.cpp"], editor,
              ["Shader/" + name + ".h" for name in ("Shader", "ShaderBuildRequest", "ShaderCompilerCore",
               "ShaderCompiledOutput", "ShaderCookedLibrary", "ShaderDiagnostics", "IShaderBuildModule")]
              + ["ShaderFormat.h"],
              [b"FShaderRuntimeRequest", b"DecodeShaderMetadata", b"ResolveSharedShaderCode"],
              [b"FShaderCompilerOutput", b"FShaderCookedLibraryRecord", b"EncodeShaderCookedLibrary",
               b"FinalizeMetalLibrary", b"DecodeShaderCode"])


def check_objects(build, objects, editor):
    controls = {DECODE, b"StaticClass@DMaterialFunction@", b"StaticClass@DMaterialExpression@"}
    if editor:
        controls.update((b"?Build@DMaterialExpression", b"?DeclareInputs@FUniformExpressionBuilder@"))
    missing = controls.copy()
    referenced = False
    for batch, data in build.symbols(objects):
        if not editor:
            reject_producers(data, batch)
        missing = {m for m in missing if not has_external(data, m, defined=True)}
        referenced = referenced or has_external(data, DECODE, defined=False)
    require(not missing, f"Missing definitions: {missing}")
    require(referenced, "Missing cooked map decode reference")


def check_images(build, modules, editor):
    controls = {
        "Engine": ([b"?GetMaterialResourceStatus@DMaterialInterface@", b"?IsComplete@FMaterialShaderMap@",
                    b"?Evaluate@FUniformExpressionSet@"], [b"?GetMenuCategory@DMaterialExpression", b"@MIR@"]),
        "RenderCore": ([b"LoadContent", b"LoadShaderCode"], [b"EncodeShaderCookedLibrary"]),
        "ShaderFormat": ([b"DecodeShaderMetadata", b"ResolveSharedShaderCode"], [b"FinalizeMetalLibrary"]),
    }
    for module in sorted(modules):
        imports, exports = build.image_tables(module)
        if not editor:
            reject_producers(imports, module)
            reject_producers(exports, module)
            for name in re.findall(rb"DurinGame-([\w]+)\.dll", imports):
                require(name.decode() in modules, f"{module}: undeclared runtime dependency {name}")
            for name in PRODUCTION:
                require(f"-{name}.dll".encode() not in imports, f"{module} imports {name}")
        if module in controls:
            shared, producers = controls[module]
            for marker in shared + (producers if editor else []):
                require(marker in exports, f"{module}: missing {marker}")


def check_receipt(build, config, modules):
    # Recompute all product and input hashes using the publisher's root and plugin rules.
    folder = build.root / "TargetReceipts" / "Sandbox" / config
    receipt = json.loads((folder / "TargetReceipt.json").read_text(encoding="utf-8"))
    project = Path.cwd() / "Sandbox"
    with tempfile.TemporaryDirectory(dir=build.root) as directory:
        expected = publish(folder / "Build.inputs", Path.cwd(), build.root, project / "Sandbox.dproject",
                           project / "Intermediate/Build/Win64/DurinGame/PluginCatalog.json",
                           Path(directory) / "TargetReceipt.json")
    require(expected == receipt, f"Invalid or stale Sandbox receipt in {folder}")
    identity = receipt["Identity"]
    require(identity["Configuration"] == config and identity["RuntimeVariant"] == "DurinGame"
            and identity["Project"] == "Sandbox" and identity["Platform"] == "Win64", f"Wrong identity in {folder}")
    deployed = {entry["Name"] for entry in receipt["Modules"]}
    require(not PRODUCTION & deployed, f"Producer dependency: {PRODUCTION & deployed}")
    binaries = {item["Module"]: item for item in receipt["Products"] if item["Kind"] in ("NativeLibrary", "Executable")}
    require(modules <= binaries.keys(), f"Missing products: {modules - binaries.keys()}")
    for module in modules:
        ref = binaries[module]["Source"]
        base = {"Project": project, "Engine": Path.cwd() / "Engine"}[ref["Root"]]
        require(base / ref["Path"] == build.images[module], f"Wrong linked image: {module}")
    for item in receipt["Products"]:
        require(not any(name in item["Destination"] for name in PRODUCTION), f"Producer in {item['Destination']}")
    print(f"Verified {len(receipt['Products'])} receipt products", flush=True)


def audit(root, config, variant):
    print(f"Checking {root}", flush=True)
    editor = variant == "DurinEditor"
    build = MsvcBuild(root, config, variant)
    modules = EDITOR if editor else {m for m, p in build.images.items()
                                     if p.name.startswith("DurinGame-") or p.name == "DurinGame.exe"}
    if not editor:
        require(RUNTIME <= modules, f"Missing runtime images: {RUNTIME - modules}")
        require(not PRODUCTION & modules, f"Unexpected producer modules: {PRODUCTION & modules}")
        if config != "Shipping":
            check_receipt(build, config, modules)
    objects = build.linked_objects(modules)
    check_sources(build, objects, variant, editor)
    check_images(build, modules, editor)
    check_objects(build, objects, editor)
    print(f"Verified {len(modules)} linked images and {len(objects)} objects", flush=True)


if __name__ == "__main__":
    root = Path(sys.argv[1]).resolve().parent
    audit(root / "Win64-Debug-DurinEditor", "Debug", "DurinEditor")
    for configuration in ("Debug", "Release", "Shipping"):
        audit(root / f"Win64-{configuration}-DurinGame", configuration, "DurinGame")
