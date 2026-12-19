"""Measure uncached header generation; compare output digests across revisions."""
import argparse
import hashlib
import json
import platform
import statistics
import sys
import time
from pathlib import Path
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from durin_header_tool import config as configs
from durin_header_tool.generators.module_reflection_files_generator import (
    _render_reflection_output,
    _resolve_reflection_header,
)
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.resolver.reflection_resolver import load_available_symbols
from reflection_snapshots import resolved_symbol_dependencies_for_header


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--compare", type=Path)
    parser.add_argument("--rounds", type=int, default=3)
    parser.add_argument("--module", default="Engine")
    parser.add_argument("--header", action="append")
    args = parser.parse_args()
    if args.rounds < 1:
        parser.error("--rounds must be positive")
    if args.compare and args.compare.resolve() == args.output.resolve():
        parser.error("--output must not overwrite the --compare baseline")
    configs.ARCH = "Win64"
    configs.RUNTIME_VARIANT = "DurinEditor"
    configs.init_configs()
    symbols = load_available_symbols(args.module)
    headers = args.header or [
        "Public/Materials/MaterialExpression.h",
        "Public/Materials/MaterialExpressionIO.h",
        "Public/Materials/MaterialExpressionArithmetic.h",
        "Public/StaticMesh/StaticMesh.h",
        "Public/Components/PointLightComponent.h",
    ]
    # Warm native loading and filesystem caches. Generation itself never reads
    # phase bundles or publishes outputs, so each timed round parses the header.
    for header in headers:
        _render_reflection_output(_resolve_reflection_header(args.module, header, symbols, None), symbols)
    original = CppSourceScanner.__init__
    samples = []
    for header in headers:
        for iteration in range(args.rounds):
            counts = {"scanners": 0, "scanned_characters": 0}

            def counted(self, source):
                counts["scanners"] += 1
                counts["scanned_characters"] += len(source)
                original(self, source)

            with mock.patch.object(CppSourceScanner, "__init__", counted):
                start = time.perf_counter()
                info = _resolve_reflection_header(args.module, header, symbols, None)
                result = _render_reflection_output(info, symbols)
                seconds = time.perf_counter() - start
            dependencies = resolved_symbol_dependencies_for_header(info, symbols)
            samples.append({"header": header, "iteration": iteration, "seconds": seconds, **counts,
                            "header_sha256": hashlib.sha256(result.generated_header.encode("utf-8")).hexdigest(),
                            "source_sha256": hashlib.sha256(result.generated_source.encode("utf-8")).hexdigest(),
                            "dependencies_sha256": hashlib.sha256(json.dumps(dependencies,
                                sort_keys=True).encode("utf-8")).hexdigest()})
        current = [sample for sample in samples if sample["header"] == header]
        print(f"{header}: median {statistics.median(s['seconds'] for s in current):.6f}s, "
              f"{current[0]['scanners']} scanners", flush=True)
    report = {"python": sys.version, "platform": platform.platform(), "module": args.module,
              "rounds": args.rounds, "arch": configs.ARCH, "runtime_variant": configs.RUNTIME_VARIANT,
              "samples": samples}
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2), encoding="utf-8")
    if args.compare:
        previous = json.loads(args.compare.read_text(encoding="utf-8"))
        for header in headers:
            digests = {(sample["header_sha256"], sample["source_sha256"], sample["dependencies_sha256"])
                       for sample in [*previous["samples"], *samples] if sample["header"] == header}
            if len(digests) != 1 or not any(s["header"] == header for s in previous["samples"]):
                raise RuntimeError(f"Generated output or dependencies changed: {header}")
        print("All generated header, source and dependency digests match.")


if __name__ == "__main__":
    main()
