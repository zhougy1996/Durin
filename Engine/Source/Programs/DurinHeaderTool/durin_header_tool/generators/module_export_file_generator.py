import logging
import time

from durin_header_tool.cache.phase_inputs import (
    collect_dependency_digests,
    collect_header_fingerprints,
    export_context,
    reusable_source,
    same_cache_context,
)
from durin_header_tool.cache.phase_state import (
    ExportPhaseState,
    load_export_phase_state,
    save_export_phase_state,
    sha256_bytes,
)
from durin_header_tool.model.export_info import save_module_export_file
from durin_header_tool.parser.declaration_reader import read_source
from durin_header_tool import io as utils
from durin_header_tool.resolver.reflection_resolver import load_dependency_symbols
from durin_header_tool.extractors.export_symbol_extractor import project_exports, resolve_module_export_info


def _is_export_current(old_state: ExportPhaseState, new_state: ExportPhaseState) -> bool:
    path = utils.get_module_export_file_path(new_state.module)
    return (
        old_state.dependency_exports == new_state.dependency_exports
        and old_state.reflect_headers == new_state.reflect_headers
        and old_state.source_records.keys() == new_state.reflect_headers.keys()
        and path.is_file()
        and old_state.resolved_export_digest == utils.calc_sha256(path)
    )


def generate_module_export_file(module_name: str) -> None:
    start_time = time.perf_counter()
    old_state = load_export_phase_state(module_name)
    new_state = export_context(module_name)
    if not same_cache_context(old_state, new_state):
        old_state = None
    new_state.dependency_exports = collect_dependency_digests(module_name, include_self=False)
    new_state.reflect_headers = collect_header_fingerprints(module_name, old_state)
    if old_state is not None and _is_export_current(old_state, new_state):
        elapsed_ms = (time.perf_counter() - start_time) * 1000.0
        logging.info(
            "[DHT] Export %s: up to date (%d headers) in %.0f ms",
            module_name,
            len(new_state.reflect_headers),
            elapsed_ms,
        )
        return

    logging.debug("[DHT] Export %s: scanning %d reflected headers", module_name, len(new_state.reflect_headers))
    parsed_header_count = 0
    raw_symbols_by_header = {}
    for header, fingerprint in new_state.reflect_headers.items():
        source = reusable_source(old_state, header, fingerprint)
        if source is None:
            source = read_source(module_name, header)
            parsed_header_count += 1
            new_state.source_records[header] = source.to_json()
        else:
            new_state.source_records[header] = old_state.source_records[header]
        raw_symbols_by_header[header] = project_exports(source)
    dependency_symbols = load_dependency_symbols(module_name)
    export_info = resolve_module_export_info(
        module_name,
        raw_symbols_by_header,
        dependency_symbols,
    )
    new_state.resolved_export_digest = sha256_bytes(save_module_export_file(export_info))
    save_export_phase_state(new_state)
    elapsed_ms = (time.perf_counter() - start_time) * 1000.0
    logging.info(
        "[DHT] Export %s: updated %d/%d headers, wrote %d symbols in %.0f ms",
        module_name,
        parsed_header_count,
        len(new_state.reflect_headers),
        len(export_info.Symbols),
        elapsed_ms,
    )
