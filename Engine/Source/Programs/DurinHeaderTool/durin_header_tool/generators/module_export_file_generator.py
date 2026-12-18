import logging
import time

from durin_header_tool import config as configs
from durin_header_tool.cache.phase_inputs import (
    collect_dependency_digests,
    collect_header_fingerprints,
    same_cache_context,
)
from durin_header_tool.cache.phase_state import (
    ExportPhaseState,
    canonical_json_bytes,
    load_export_phase_state,
    save_export_phase_state,
    sha256_bytes,
)
from durin_header_tool.model.export_info import (
    ModuleExportSchemaMismatchError,
    ModuleExportInfo,
    load_module_export_file,
    save_module_export_file,
)
from durin_header_tool.model.reflection_info import SYMBOL_NAME_SCHEME, TOOL_VERSION
from durin_header_tool.extractors.declaration_reader import EXPORT_GRAMMAR_VERSION
from durin_header_tool import io as utils
from durin_header_tool.resolver.reflection_resolver import load_dependency_symbols
from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols, resolve_module_export_info


_GENERATOR_OPTIONS_HASH = "namespace-scoped-v2"
def _export_cache_context_digest() -> str:
    return sha256_bytes(
        canonical_json_bytes(
            {
                "GeneratorOptionsHash": _GENERATOR_OPTIONS_HASH,
                "ExportGrammarVersion": EXPORT_GRAMMAR_VERSION,
                "SymbolNameScheme": SYMBOL_NAME_SCHEME,
            }
        )
    )


def _load_previous_export(module_name: str) -> tuple[ModuleExportInfo | None, ExportPhaseState | None]:
    export_file_path = utils.get_module_export_file_path(module_name)
    old_export_info = None

    if export_file_path.exists():
        try:
            old_export_info = load_module_export_file(export_file_path)
        except ModuleExportSchemaMismatchError as error:
            logging.debug(
                "[DHT] Export %s: ignoring incompatible export schema in %s (found %r, expected %d)",
                module_name,
                export_file_path,
                error.found,
                error.expected,
            )
        except (OSError, UnicodeError, ValueError, TypeError, AttributeError, KeyError) as error:
            logging.debug(
                "[DHT] Export %s: ignoring invalid export %s (%s)",
                module_name,
                export_file_path,
                error,
            )

    return old_export_info, load_export_phase_state(module_name)


def _is_export_current(old_state: ExportPhaseState, new_state: ExportPhaseState) -> bool:
    return (
        old_state.dependency_exports == new_state.dependency_exports
        and old_state.reflect_headers == new_state.reflect_headers
        and set(old_state.raw_symbols_by_header) == set(new_state.reflect_headers)
        and old_state.resolved_export_digest == utils.calc_sha256(utils.get_module_export_file_path(new_state.module))
    )


def _build_module_export_from_state(
    old_state: ExportPhaseState | None,
    new_state: ExportPhaseState,
) -> tuple[dict[str, dict], int]:
    module_name = new_state.module
    raw_symbols_by_header: dict[str, dict] = {}
    parsed_count = 0
    for header, fingerprint in new_state.reflect_headers.items():
        symbols = None
        if old_state is not None and old_state.reflect_headers.get(header) == fingerprint:
            symbols = old_state.raw_symbols_by_header.get(header)
            if symbols is None:
                logging.debug("[DHT] Export %s: cache miss for unchanged %s", module_name, header)
            else:
                logging.debug("[DHT] Export %s: reused %s from export (%d symbols)", module_name, header, len(symbols))
        if symbols is None:
            symbols = extract_header_export_symbols(module_name, header)
            parsed_count += 1
        raw_symbols_by_header[header] = symbols
    return raw_symbols_by_header, parsed_count


def generate_module_export_file(module_name: str) -> None:
    start_time = time.perf_counter()
    old_export_info, old_state = _load_previous_export(module_name)
    new_state = ExportPhaseState(
        module=module_name,
        runtime_variant=configs.RUNTIME_VARIANT,
        platform=configs.ARCH,
        tool_fingerprint=configs.TOOL_FINGERPRINT or TOOL_VERSION,
        context_digest=_export_cache_context_digest(),
        dependency_exports=collect_dependency_digests(module_name, include_self=False),
        reflect_headers=collect_header_fingerprints(module_name, old_state),
    )
    # Dependency changes require fresh resolution but do not affect raw declarations.
    if not same_cache_context(old_state, new_state):
        old_state = None
    if old_state is not None and old_export_info is not None and _is_export_current(old_state, new_state):
        elapsed_ms = (time.perf_counter() - start_time) * 1000.0
        logging.info(
            "[DHT] Export %s: up to date (%d headers, %d symbols) in %.0f ms",
            module_name,
            len(new_state.reflect_headers),
            len(old_export_info.Symbols),
            elapsed_ms,
        )
        return

    logging.debug("[DHT] Export %s: scanning %d reflected headers", module_name, len(new_state.reflect_headers))
    raw_symbols_by_header, parsed_header_count = _build_module_export_from_state(old_state, new_state)
    dependency_symbols = load_dependency_symbols(module_name)
    export_info = resolve_module_export_info(
        module_name,
        raw_symbols_by_header,
        dependency_symbols,
    )
    new_state.raw_symbols_by_header = raw_symbols_by_header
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
