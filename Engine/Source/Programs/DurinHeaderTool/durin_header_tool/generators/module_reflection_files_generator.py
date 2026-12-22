from pathlib import Path
import logging
import time

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.cache.phase_inputs import (
    collect_dependency_digests,
    collect_header_fingerprints,
    export_context,
    reusable_source,
    source_context_digest,
    same_cache_context,
)
from durin_header_tool.cache.phase_state import (
    ReflectionPhaseState,
    canonical_json_bytes,
    load_export_phase_state,
    load_reflection_phase_state,
    save_reflection_phase_state,
    sha256_bytes,
)
from durin_header_tool.model.generated_output import (
    generated_output_names,
    header_generated_paths,
    module_generated_source_name,
    output_key,
)
from durin_header_tool.model.reflection_generation import ReflectionHeaderGenerationResult
from durin_header_tool.model.reflection_info import (
    ReflectedHeaderInfo,
    TOOL_VERSION,
)
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.source import SourceHeader
from durin_header_tool.parser.reflection_parser import PARSER_CONTEXT_VERSION, parse_reflection_header, bind_reflection_header
from durin_header_tool.resolver.reflection_resolver import load_available_symbols
from durin_header_tool.writers.reflection_header_writer import generate_header_content
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content


_GENERATOR_OPTIONS_HASH = "cpp-packages-namespace-scoped-v2"


def _reflection_cache_context_digest(module_name) -> str:
    return sha256_bytes(canonical_json_bytes({
        "Source": source_context_digest(module_name),
        "GeneratorOptionsHash": _GENERATOR_OPTIONS_HASH,
        "ParserContextVersion": PARSER_CONTEXT_VERSION,
    }))


def _reuse_generated_outputs(
    output_dir: Path,
    header: str,
    previous: ReflectionPhaseState,
    state: ReflectionPhaseState,
) -> bool:
    for path in header_generated_paths(output_dir, header):
        digest = previous.generated_output_digests.get(path.name)
        if digest is None or not path.exists() or utils.calc_sha256(path) != digest:
            return False
        state.generated_output_digests[path.name] = digest
    return True


def make_new_reflection_state(
    module_name: str,
    old_state: ReflectionPhaseState | None = None,
) -> ReflectionPhaseState:
    state = ReflectionPhaseState(
        module=module_name,
        runtime_variant=configs.RUNTIME_VARIANT,
        platform=configs.ARCH,
        tool_fingerprint=configs.TOOL_FINGERPRINT or TOOL_VERSION,
        context_digest=_reflection_cache_context_digest(module_name),
        dependency_exports=collect_dependency_digests(module_name, include_self=True),
    )
    previous = old_state if same_cache_context(old_state, state) else None
    state.reflect_headers = collect_header_fingerprints(module_name, previous)
    state.generated_outputs = sorted(generated_output_names(module_name, state.reflect_headers))
    return state


def _cleanup_stale_generated_outputs(module_name: str, output_names: list[str]) -> None:
    if not output_names:
        return

    output_dir = utils.get_module_dht_output_dir(module_name)
    for output_name in output_names:
        (output_dir / output_name).unlink(missing_ok=True)
    logging.debug(
        "[DHT] Reflection %s: removed %d stale generated outputs",
        module_name,
        len(output_names),
    )


def _resolve_reflection_header(
    module_name: str,
    header: str,
    symbols: dict[str, ExportedSymbolInfo],
    source: SourceHeader | None,
) -> ReflectedHeaderInfo:
    if source is None:
        return parse_reflection_header(module_name, header, exported_symbols=symbols)
    return bind_reflection_header(module_name, source, symbols)


def _render_reflection_output(
    header_info: ReflectedHeaderInfo,
    symbols: dict[str, ExportedSymbolInfo],
) -> ReflectionHeaderGenerationResult:
    return ReflectionHeaderGenerationResult(
        header=header_info.header,
        generated_header=generate_header_content(header_info),
        generated_source=generate_cpp_content(header_info, symbols),
        class_count=len(header_info.classes),
        property_count=sum(len(class_info.properties) for class_info in header_info.classes),
    )


def _prepare_reflection_outputs(
    previous: ReflectionPhaseState | None,
    state: ReflectionPhaseState,
) -> tuple[list[ReflectionHeaderGenerationResult], int, int]:
    # A new export can shadow a previously resolved name even when the old
    # symbol still exists. Invalidate the whole module on dependency changes.
    if not same_cache_context(previous, state):
        previous = None
    if previous is not None and previous.dependency_exports != state.dependency_exports:
        logging.debug("[DHT] Reflection %s: dependency exports changed", state.module)
        previous = None

    output_dir = utils.get_module_dht_output_dir(state.module)
    symbols = None
    pending = []
    resolved_count = parsed_count = 0
    export_state = None
    for header, fingerprint in state.reflect_headers.items():
        result = None
        if previous is not None and previous.reflect_headers.get(header) == fingerprint:
            result = previous.results_by_header.get(header)
        if result is not None:
            if not _reuse_generated_outputs(output_dir, header, previous, state):
                pending.append(result)
        else:
            if symbols is None:
                symbols = load_available_symbols(state.module)
                export_state = load_export_phase_state(state.module)
                if not same_cache_context(export_state, export_context(state.module)):
                    export_state = None
            start_time = time.perf_counter()
            source = reusable_source(export_state, header, fingerprint)
            header_info = _resolve_reflection_header(state.module, header, symbols, source)
            result = _render_reflection_output(header_info, symbols)
            resolved_count += 1
            parsed_count += source is None
            logging.debug(
                "[DHT] Reflection %s: generated %s (%d classes, %d properties) in %.0f ms",
                state.module, header, result.class_count, result.property_count,
                (time.perf_counter() - start_time) * 1000.0,
            )
            pending.append(result)
        state.results_by_header[header] = result
    return pending, resolved_count, parsed_count


def _write_reflection_output(
    output_dir: Path,
    result: ReflectionHeaderGenerationResult,
    state: ReflectionPhaseState,
) -> None:
    header_path, source_path = header_generated_paths(output_dir, result.header)
    for path, content in ((header_path, result.generated_header), (source_path, result.generated_source)):
        state.generated_output_digests[path.name] = sha256_bytes(utils.generate_file(path, content))


def _write_reflection_files(
    state: ReflectionPhaseState,
    pending: list[ReflectionHeaderGenerationResult],
) -> tuple[int, int]:
    module_name = state.module
    output_dir = utils.get_module_dht_output_dir(module_name)
    class_count = property_count = 0
    for result in pending:
        _write_reflection_output(output_dir, result, state)
        class_count += result.class_count
        property_count += result.property_count

    module_source = (
        "// Generated module reflection source.\n\n"
        '#include "DObject/Package.h"\n\n'
        "namespace\n{\n"
        f"\tstruct FRegisterCppPackage_{module_name}\n\t{{\n"
        f"\t\tFRegisterCppPackage_{module_name}() {{ Durin::RegisterCompiledInPackage(\"{module_name}\"); }}\n"
        "\t};\n"
        f"\tstatic FRegisterCppPackage_{module_name} GRegisterCppPackage_{module_name};\n"
        "}\n"
    )
    utils.generate_file(output_dir / module_generated_source_name(module_name), module_source)
    return class_count, property_count


def generate_reflection_files(module_name: str) -> None:
    start_time = time.perf_counter()
    logging.debug("[DHT] Reflection %s: preparing phase state", module_name)
    old_state = load_reflection_phase_state(module_name)
    new_state = make_new_reflection_state(module_name, old_state)

    # A late parse error must leave previously published files untouched.
    pending, resolved_count, parsed_count = _prepare_reflection_outputs(old_state, new_state)
    class_count, property_count = _write_reflection_files(new_state, pending)
    old_outputs = set(old_state.generated_outputs) if old_state else set()
    old_pending_cleanup = set(old_state.pending_cleanup_outputs) if old_state else set()
    new_outputs = set(map(output_key, new_state.generated_outputs))
    new_state.pending_cleanup_outputs = sorted(
        name for name in old_outputs | old_pending_cleanup if output_key(name) not in new_outputs
    )
    save_reflection_phase_state(new_state)
    if new_state.pending_cleanup_outputs:
        _cleanup_stale_generated_outputs(module_name, new_state.pending_cleanup_outputs)
        new_state.pending_cleanup_outputs = []
        save_reflection_phase_state(new_state)
    elapsed_ms = (time.perf_counter() - start_time) * 1000.0
    logging.info(
        "[DHT] Reflection %s: prepared %d/%d headers (%d resolved, %d parsed, %d rematerialized, "
        "%d classes, %d properties) in %.0f ms",
        module_name,
        len(pending),
        len(new_state.reflect_headers),
        resolved_count,
        parsed_count,
        len(pending) - resolved_count,
        class_count,
        property_count,
        elapsed_ms,
    )
