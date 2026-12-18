"""Profile serial DHT export and isolated module generation from the checkout root."""
import argparse
from dataclasses import asdict
import hashlib
import os
from pathlib import Path
import platform
import re
import shutil
import sys
import time
from unittest.mock import patch


sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from durin_header_tool import config, io
from durin_header_tool.cache.phase_state import (
    canonical_json_bytes, export_state_path, load_export_phase_state, reflection_state_path,
)
from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols
from durin_header_tool.generators.module_export_file_generator import generate_module_export_file
from durin_header_tool.model.export_info import load_module_export_file
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner

# Windows process pools import the main script before running the DHT initializer.
if __name__ == "__mp_main__":
    config.environment.DURIN_ENGINE_PROJECT_DIR = Path(os.environ["DHT_BENCH_ENGINE"])

MODULES = ("CoreDObject", "Engine", "DurinEd")


def classify(source):
    """Estimate declaration shape only. Never use these counts to route real headers."""
    scanner = CppSourceScanner(source)
    code = "".join(c if scanner.is_code_position(i) or c == "\n" else " " for i, c in enumerate(source))
    flags = []
    if re.search(r"^\s*#\s*(?:if|ifdef|ifndef|elif)\b", code, re.M):
        flags.append("conditional")
    if re.search(r"\bDFUNCTION\s*\(", code):
        flags.append("function")
    # Count local macros and declarations outside simple names, single public
    # bases and named enum underlying types as complex.
    simple = re.compile(
        r"(?:class|struct|enum(?:\s+class)?)\s+(?:\w+_API\s+)?\w+(?:\s+final)?"
        r"(?:\s*:\s*(?:public\s+)?(?:::)?\w+(?:::\w+)*)?\s*\{"
    )
    markers = list(re.finditer(r"\bD(?:CLASS|STRUCT|ENUM)\s*\(", code))
    if not markers or re.search(r"^\s*#\s*(define|undef)\b", code, re.M):
        flags.append("complex")
    else:
        for marker in markers:
            end = scanner.find_matching_parenthesis(marker.end() - 1)
            if end is None or not simple.match(code[end + 1:].lstrip()):
                flags.append("complex")
                break
    return "+".join(flags) or "simple"


def serial(root, rounds):
    config.init_configs()
    headers = {}
    manifest = {}
    for module in MODULES:
        cfg = config.get_module_config(module)
        for header in cfg.reflect_headers:
            data = (cfg.module_dir / header).read_bytes()
            key = f"{module}/{header}"
            headers[key] = (module, header)
            manifest[key] = [classify(data.decode("utf-8")), hashlib.sha256(data).hexdigest()]
    (root / "inputs.json").write_bytes(canonical_json_bytes(manifest))
    for module, header in list(headers.values())[:4]:
        extract_header_export_symbols(module, header)

    for index in range(rounds):
        samples = {}
        raw = {}
        for key, (module, header) in headers.items():
            start = time.perf_counter()
            symbols = extract_header_export_symbols(module, header)
            elapsed = time.perf_counter() - start
            samples[key] = elapsed
            raw[key] = {name: symbol.to_json() for name, symbol in symbols.items()}
        check_snapshot(root / "raw.json", canonical_json_bytes(raw))
        (root / f"serial-{index}.json").write_bytes(canonical_json_bytes(samples))
        print("serial", index, sum(samples.values()), flush=True)


def check_snapshot(path, data):
    if path.exists():
        if path.read_bytes() != data:
            raise ValueError(f"Unstable output: {path}")
    else:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_bytes(data)


def prepare_project(engine):
    source = config.DURIN_ENGINE_PROJECT_DIR
    project = config.DurinProjectConfig.from_file(source / "Engine.dproject")

    def copy(path):
        dest = engine / path.resolve().relative_to(source)
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(path, dest)

    copy(project.config_file_path)
    for name, relative in project.modules.items():
        descriptor = source / relative
        copy(descriptor)
        if name in MODULES:
            module = config.DurinModuleConfig.from_file(descriptor)
            for header in module.reflect_headers:
                copy(module.module_dir / header)
    config.environment.DURIN_ENGINE_PROJECT_DIR = engine
    os.environ["DHT_BENCH_ENGINE"] = str(engine)
    config.init_configs()
    if config.get_project_config("Engine").project_dir != engine:
        raise ValueError("Benchmark must use the isolated project")


def generate():
    from durin_header_tool.generators.module_reflection_files_generator import generate_reflection_files

    times = {}
    for module in MODULES:
        for phase in (generate_module_export_file, generate_reflection_files):
            start = time.perf_counter()
            phase(module, max_workers=4)
            times[f"{module}/{phase.__name__}"] = time.perf_counter() - start
    return times


def snapshot(root, modules=MODULES):
    files = {}
    raw = {}
    for module in modules:
        output = io.get_module_dht_output_dir(module)
        for path in output.rglob("*"):
            if path.is_file():
                name = f"{module}/{path.relative_to(output).as_posix()}"
                data = path.read_bytes()
                check_snapshot(root / name, data)
                files[name] = hashlib.sha256(data).hexdigest()
        state = load_export_phase_state(module)
        for header, symbols in state.to_json()["RawSymbolsByHeader"].items():
            raw[f"{module}/{header}"] = symbols
    check_snapshot(root / "raw.json", canonical_json_bytes(raw))
    check_snapshot(root / "files.json", canonical_json_bytes(files))
    return files


def pipeline(root, rounds):
    engine = root / "Engine"
    prepare_project(engine)
    actor = engine / "Source/Runtime/Engine/Public/Engine/Actor.h"
    original = actor.read_bytes()
    edits = {
        "property": (b'Category = "Tick"', b'Category = "TickBenchmark"'),
        "signature": (b"GetActorLabel() const -> std::string;", b"GetActorLabel() const -> bool;"),
    }
    for index in range(rounds):
        times = {"cold": generate()}
        base = snapshot(root / "cold")
        times["warm"] = generate()
        snapshot(root / "cold")
        for label, (old, new) in edits.items():
            if original.count(old) != 1:
                raise ValueError(f"Update the {label} fixture")
            actor.write_bytes(original.replace(old, new))
            times[label] = generate()
            files = snapshot(root / label)
            changed = {key for key in base if files.get(key) != base[key]}
            if not changed or ("Engine/Engine.export" in changed) != (label == "signature"):
                raise ValueError(f"Unexpected {label} changes: {changed}")
            actor.write_bytes(original)
            if label == "property":
                generate()
                snapshot(root / "cold")
        (root / f"pipeline-{index}.json").write_bytes(canonical_json_bytes(times))
        print(index, {key: sum(value.values()) for key, value in times.items()}, flush=True)
        (engine / "Intermediate").rename(root / f"cache-{index}")


def diagnostics(root):
    from durin_header_tool.generators.module_reflection_files_generator import generate_reflection_files

    """Run real phase publishers with two synthetic headers and a known good cache."""
    prepare_project(root / "Engine")
    module = "CoreDObject"
    cfg = config.get_module_config(module)
    base, child = "Public/Base.h", "Public/Child.h"
    cfg.reflect_headers = [base, child]
    (cfg.module_dir / "Public").mkdir(exist_ok=True)
    (cfg.module_dir / base).write_text(
        "DCLASS() class ABase {\nGENERATED_BODY()\npublic:\nDFUNCTION()\nvirtual void Run();\n};\n",
        encoding="utf-8",
    )
    path = cfg.module_dir / child
    path.write_text("DCLASS() class AChild : public ABase { GENERATED_BODY() };", encoding="utf-8")
    generate_module_export_file(module)
    generate_reflection_files(module)

    def published():
        return io.get_module_export_file_path(module).read_bytes(), export_state_path(module).read_bytes()

    previous = published()
    errors = {}
    fixtures = {
        "macro": "#if UNKNOWN_SWITCH\nDCLASS() class AChild {};\n#endif",
        "base": "DCLASS() class AChild : public AMissing { GENERATED_BODY() };",
        "override": "DCLASS() class AChild : public ABase {\nGENERATED_BODY()\npublic:\nDFUNCTION()\nvoid Run() override;\n};",
    }
    for case, source in fixtures.items():
        path.write_text(source, encoding="utf-8")
        try:
            generate_module_export_file(module)
        except ValueError as exc:
            errors[case] = str(exc)
        else:
            raise ValueError(f"Expected export failure for {case}")
        if published() != previous:
            raise ValueError(f"Export or state changed after {case}")

    path.write_text("DCLASS() class ABase { GENERATED_BODY() };", encoding="utf-8")
    generate_module_export_file(module)
    duplicate = load_module_export_file(io.get_module_export_file_path(module))
    errors["duplicate_owner"] = duplicate.Symbols["ABase"].Header
    def reflection_outputs():
        output = io.get_module_dht_output_dir(module)
        return reflection_state_path(module).read_bytes(), {
            path.relative_to(output): path.read_bytes()
            for path in output.rglob("*") if path.is_file() and path.suffix in (".cpp", ".h")
        }

    previous_reflection = reflection_outputs()
    if not previous_reflection[1]:
        raise ValueError("Expected a successful Reflection publication")
    for case, (source, expected) in {
        "metadata": ("DSTRUCT() struct FData {\nGENERATED_BODY()\nDPROPERTY(InvalidFlag)\nint32 Value;\n};",
                     "InvalidFlag"),
        "reflection": ("DSTRUCT() struct FData {\nGENERATED_BODY()\nDPROPERTY()\nIncludedAlias Value;\n};",
                       "IncludedAlias"),
        "hiding": ("DCLASS() class AChild : public ABase {\nGENERATED_BODY()\nvoid Run(int Value);\n};",
                   "hides reflected ancestor"),
        "script": ("DCLASS() class AChild {\nGENERATED_BODY()\nDPROPERTY(ScriptReadWrite) int32 Value;\n};",
                   "requires Edit"),
        "enumerator": ("DENUM() enum class EMode {\nReady DMETA(BadFlag)\n};", "BadFlag"),
    }.items():
        path.write_text(source, encoding="utf-8")
        generate_module_export_file(module)
        try:
            generate_reflection_files(module)
        except ValueError as exc:
            if expected not in str(exc):
                raise
            errors[case] = str(exc)
        else:
            raise ValueError(f"Expected Reflection to reject {case}")
        if reflection_outputs() != previous_reflection:
            raise ValueError(f"Reflection outputs or state changed after {case}")
    (root / "diagnostics.json").write_bytes(canonical_json_bytes(errors))


def workspace(root, variant):
    """Capture cold serial models, then verify cache reuse and stable publication."""
    from durin_header_tool.generators import module_reflection_files_generator as reflection
    from graphlib import TopologicalSorter
    import json
    from durin_header_tool.config.project_config import PROJECT_CONFIGS
    from durin_header_tool.io import path_helper

    config.RUNTIME_VARIANT = variant
    files = json.loads((config.DURIN_ROOT_DIR / "Durin.dworkspace").read_bytes())["Projects"]
    config.init_configs([config.DURIN_ROOT_DIR / path for path in files])
    enabled = set().union(*(config.collect_enabled_modules_for_project(project, variant)
                            for project in PROJECT_CONFIGS))
    graph = {}
    for module in sorted(enabled):
        if config.get_module_config(module).has_export_file():
            graph[module] = set(config.collect_all_dependent_module_with_export_file(module)) - {module}
    modules = list(TopologicalSorter(graph).static_order())
    inputs = {}
    for module in modules:
        cfg = config.get_module_config(module)
        for header in cfg.reflect_headers:
            source = (cfg.module_dir / header).read_bytes()
            inputs[f"{module}/{header}"] = hashlib.sha256(source).hexdigest()
    models = {}
    samples = {}
    resolve = reflection._resolve_reflection_header
    def capture(module_name, header, symbols):
        key = f"{module_name}/{header}"
        start = time.perf_counter()
        info = resolve(module_name, header, symbols)
        samples[key] = {"resolve_s": time.perf_counter() - start}
        if key in models:
            raise ValueError(f"Repeated parse of {key}")
        models[key] = asdict(info)
        return info

    with (
        patch.object(path_helper, "get_project_intermediate_dir", lambda project: root / project),
        patch.object(reflection, "_resolve_reflection_header", capture),
    ):
        for run in ("cold", "warm"):
            for module in modules:
                if not io.get_module_intermediate_build_dir(module).resolve().is_relative_to(root):
                    raise ValueError(f"Unexpected output for {module}")
                generate_module_export_file(module)
                reflection.generate_reflection_files(module)
            if models.keys() != inputs.keys():
                raise ValueError(f"Unexpected {run} header set: {models.keys() ^ inputs.keys()}")
            files = snapshot(root / "outputs", modules)
    for name, values in (("inputs", inputs), ("models", models), ("samples", samples)):
        check_snapshot(root / f"{name}.json", canonical_json_bytes(values))
    count = len(inputs)
    print(variant, len(modules), "modules", count, "headers", len(files), "files")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=["serial", "pipeline", "diagnostics", "workspace"])
    parser.add_argument("output", type=Path)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--variant", choices=["DurinEditor", "DurinGame"])
    args = parser.parse_args()
    if (args.mode == "workspace") != bool(args.variant):
        parser.error("Use --variant with workspace only")
    root = args.output.resolve()
    if args.rounds < 1 or not root.is_relative_to((config.DURIN_ROOT_DIR / "Build").resolve()):
        parser.error("Use positive rounds and a fresh directory under Build/")
    root.mkdir(parents=True)
    print(platform.platform(), sys.version, flush=True)
    if args.mode == "workspace":
        workspace(root, args.variant)
    elif args.mode == "diagnostics":
        diagnostics(root)
    elif args.mode == "serial":
        serial(root, args.rounds)
    else:
        pipeline(root, args.rounds)


if __name__ == "__main__":
    main()
