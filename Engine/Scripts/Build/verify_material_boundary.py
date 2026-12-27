"""Qualify existing Win64 Ninja/MSVC material producers and cooked consumers."""

import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile


GAME_MODULES = {"Engine", "RenderCore", "Renderer", "VulkanRHI", "Launch", "Water", "Sandbox", "DurinLauncher"}
BUILD_MODULES = ("ShaderBuild", "DerivedDataCache")
PRODUCERS = (
    b"@MIR@", b"?Build@DMaterialExpression", b"FMaterialCompilerEnvironment",
    b"GenerateMaterialProgramSlang", b"BuildMaterialShaderMapId", b"PrepareMaterialShaderJobs",
    b"SnapshotMaterialCompilerInput", b"TranslateValidatedMaterialGraph", b"FMaterialTranslatedProgram",
    b"MaterialTranslationCodec", b"FShaderCompilingManager", b"FMaterialGraphCapture",
    b"IShaderBuildModule", b"BeginMaterialCook", b"Encode@FMaterialCookedMapCodec",
    b"PrepareAuthoredShaders", b"RequestMaterialRecompile", b"GetMaterialCompileStatus",
    b"BuildCookedShaderLibrary", b"StartMaterialCompilerEnvironmentWarmup",
)
EXPRESSION_BUILD = b"?Build@DMaterialExpressionAdd@"
DECODE = b"?Decode@FMaterialCookedMapCodec@"


def require(condition, message):
    if not condition:
        raise RuntimeError(message)


def reject_producers(data, origin):
    for marker in PRODUCERS:
        require(marker not in data, f"{origin}: unexpected producer {marker.decode()}")


def probe_api(build, command, editor):
    # Use Engine's real defines and include paths, without cached PCH content or object output.
    prefix, separator, _ = command.partition(" /Yu")
    require(separator and " /Fo" not in prefix, "Unrecognized MSVC compile command")
    headers = Path("Engine/Source/Runtime/Engine/Public/Materials")
    source = "".join(f'#include "Materials/{h.name}"\n' for h in sorted(headers.glob("*.h")))
    source += '#include "Shader/IShaderBuildModule.h"\n'
    with tempfile.TemporaryDirectory(dir=build) as directory:
        probe = Path(directory) / "MaterialProbe.cpp"
        probe.write_text(source, encoding="utf-8")
        api = subprocess.check_output(f'{prefix} /Y- /EP "{probe}"', cwd=build)
    for marker in (b"GetMaterialResourceStatus", b"DMaterialExpressionAdd", b"ValidateMaterialShaderMap"):
        require(marker in api, f"Incomplete public API probe: missing {marker}")
    mir = re.search(rb"\bMIR\s*::|namespace\s+(?:Durin::)?MIR\b", api)
    if editor:
        require(mir and b"GenerateMaterialProgramSlang" in api and b"MIR::FEmitter" in api,
                "Missing Editor compiler API")
    else:
        require(not mir, "Active Game MIR declarations")
        reject_producers(api, "Game headers")


def link_inputs(build, config, modules):
    # Only inspect objects selected for the actual link, never stale files in a build directory.
    graph = (build / "build.ninja").read_text(encoding="utf-8")
    rule = re.compile(rf": CXX_(?:SHARED_LIBRARY|EXECUTABLE)_LINKER__(\w+)_{config} ")
    images = {}
    objects = set()
    for line in graph.splitlines():
        match = rule.search(line)
        if not match or match[1] not in modules:
            continue
        output = re.split(r"(?<!\$) ", line[6:match.start()])[0].replace("$:", ":").replace("$ ", " ")
        images[match[1]] = build / output
        inputs = line[match.end():].split(" |")[0]
        paths = [Path(x.replace("$ ", " ")) for x in re.split(r"(?<!\$) ", inputs) if x.endswith(".obj")]
        require(paths, f"No objects found for {match[1]}")
        objects.update(paths)
    require(images.keys() == modules, f"Missing link rules: {modules - images.keys()}")
    return images, sorted(objects)


def check_sources(build, objects, variant, editor):
    database = json.loads((build / "compile_commands.json").read_text(encoding="utf-8"))
    commands = {Path(entry["output"]): entry for entry in database}
    sources = {}
    for obj in objects:
        entry = commands[obj]
        path = Path(entry["file"])
        command = entry["command"]
        require(path.is_file(), f"Missing source {path}")
        require(not re.search(r" [/-]GL\b", command), f"{obj}: LTO requires additional symbol evidence")
        for flag in ("DURIN_WITH_EDITOR", "DURIN_WITH_EDITORONLY_DATA"):
            require(f"-D{flag}={int(editor)}" in command, f"{path}: unexpected {flag}")
        require(f'DURIN_RUNTIME_VARIANT=\\"{variant}\\"' in command, f"Wrong variant for {path}")
        if not editor:
            for module in BUILD_MODULES:
                require(f"/{module}/" not in command.replace("\\", "/"), f"{path} depends on {module}")
        if path.name.startswith("Material"):
            sources[path.name] = entry
    generated_dir = Path(sources["MaterialExpression.gen.cpp"]["file"]).parent
    for name in ("MaterialExpression", "MaterialFunction"):
        generated = Path(sources[name + ".gen.cpp"]["file"])
        require(variant in generated.parts and f"Z_Construct_DClass_D{name}" in generated.read_text(),
                f"Missing {variant} registration in {generated}")
    if not editor:
        for path in generated_dir.glob("Material*.gen.*"):
            data = path.read_bytes()
            reject_producers(data, path)
            require(b"MaterialIR.h" not in data and b"MIR::" not in data, f"MIR in {path}")
    probe_api(build, sources["MaterialInterface.cpp"]["command"], editor)


def check_objects(build, dumpbin, objects, editor):
    defined = set()
    unresolved = set()
    controls = {DECODE, b"StaticClass@DMaterialFunction@", b"StaticClass@DMaterialExpression@"}
    if editor:
        controls.add(EXPRESSION_BUILD)
    for start in range(0, len(objects), 12):
        batch = objects[start:start + 12]
        symbols = subprocess.check_output([dumpbin, "/nologo", "/symbols", *batch], cwd=build)
        require(symbols.count(b"COFF SYMBOL TABLE") == len(batch), f"Incomplete COFF tables: {batch}")
        if not editor:
            reject_producers(symbols, batch)
        for marker in controls:
            if marker in symbols:
                for line in symbols.splitlines():
                    if marker in line and b"External " in line:
                        if b" UNDEF " in line:
                            unresolved.add(marker)
                        elif b" SECT" in line:
                            defined.add(marker)
    require(controls <= defined, f"Missing definitions: {controls - defined}")
    require(DECODE in unresolved, "Missing cooked map decode reference")


def check_images(dumpbin, images, variant, editor):
    for module, image in images.items():
        table = subprocess.check_output([dumpbin, "/nologo", "/imports", "/exports", image])
        require(b".dll" in table, f"No imports in {image}")
        if not editor:
            reject_producers(table, image)
            for name in BUILD_MODULES:
                require(f"-{name}.dll".encode() not in table, f"{image} imports {name}")
        if module == "Engine":
            for marker in (f"{variant}-Core.dll".encode(), b"?GetMaterialResourceStatus@DMaterialInterface@",
                           b"?ValidateMaterialShaderMap@", b"?Evaluate@FUniformExpressionSet@"):
                require(marker in table, f"{image}: missing {marker}")
            if editor:
                require(EXPRESSION_BUILD in table and b"@MIR@" in table, "Missing Editor MIR exports")


def check_receipt(build, config, images):
    # Workspace fingerprints also describe build tools. Only the deployed closure is authoritative.
    path = build / "TargetReceipts" / "Sandbox" / config / "TargetReceipt.json"
    receipt = json.loads(path.read_text(encoding="utf-8"))
    identity = receipt["Identity"]
    require(identity["Configuration"] == config and identity["RuntimeVariant"] == "DurinGame",
            f"Unexpected receipt identity: {path}")
    modules = {entry["Name"] for entry in receipt["Modules"]}
    require(images.keys() <= modules, f"Missing modules in {path}: {images.keys() - modules}")
    for entry in receipt["Modules"]:
        modules.update(entry["Linked"], entry["Dynamic"])
    for name in BUILD_MODULES:
        require(name not in modules and all(name not in item["Destination"] for item in receipt["Products"]),
                f"{name} in {path}")
    products = {(item["Module"], Path(item["Source"]["Path"]).name): item["Sha256"]
                for item in receipt["Products"]}
    for module, image in images.items():
        digest = hashlib.sha256(image.read_bytes()).hexdigest()
        require(products.get((module, image.name)) == digest, f"Stale or missing product for {image}")


def audit(build, config, variant):
    print(f"Checking {build}", flush=True)
    editor = variant == "DurinEditor"
    cache = (build / "CMakeCache.txt").read_text(encoding="utf-8")
    compiler = re.search(r"^CMAKE_CXX_COMPILER:FILEPATH=(.+)$", cache, re.MULTILINE)
    require(compiler, f"Missing C++ compiler in {build}")
    dumpbin = Path(compiler[1]).with_name("dumpbin.exe")
    images, objects = link_inputs(build, config, {"Engine"} if editor else GAME_MODULES)
    check_sources(build, objects, variant, editor)
    check_images(dumpbin, images, variant, editor)
    check_objects(build, dumpbin, objects, editor)
    if not editor and config != "Shipping":
        check_receipt(build, config, images)
    print(f"Verified {len(images)} linked images and {len(objects)} objects", flush=True)


if __name__ == "__main__":
    root = Path(sys.argv[1]).resolve().parent
    audit(root / "Win64-Debug-DurinEditor", "Debug", "DurinEditor")
    for configuration in ("Debug", "Release", "Shipping"):
        audit(root / f"Win64-{configuration}-DurinGame", configuration, "DurinGame")
