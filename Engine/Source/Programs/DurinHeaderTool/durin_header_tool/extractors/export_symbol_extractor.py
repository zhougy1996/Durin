import logging
import time
from dataclasses import replace

from durin_header_tool.extractors.declaration_reader import read_export_symbols

from durin_header_tool.model.export_info import (
    ExportedSymbolInfo, ModuleExportInfo, repeated_function_error, visible_functions,
)
from durin_header_tool.resolver.reflection_resolver import (
    resolve_symbol,
    symbol_resolution_diagnostic,
)


def extract_header_export_symbols(
    module_name: str,
    header: str,
) -> dict[str, ExportedSymbolInfo]:
    header_start_time = time.perf_counter()
    logging.debug("[DHT] Export %s: parsing %s", module_name, header)
    symbols = read_export_symbols(module_name, header)
    elapsed_ms = (time.perf_counter() - header_start_time) * 1000.0
    logging.debug(
        "[DHT] Export %s: scanned %s (%d symbols) in %.0f ms",
        module_name,
        header,
        len(symbols),
        elapsed_ms,
    )
    return symbols


def _resolve_base_name(
    symbol: ExportedSymbolInfo,
    available_symbols: dict[str, ExportedSymbolInfo],
) -> str:
    base_name = symbol.BaseQualifiedName
    if not base_name:
        return ""
    resolution = resolve_symbol(
        base_name, available_symbols,
        declaring_namespace=symbol.Namespace, kinds=("class",),
    )
    if not resolution.resolved:
        raise ValueError(symbol_resolution_diagnostic(
            resolution, symbol.Header, f"reflected class '{symbol.QualifiedName}' base",
        ))
    return resolution.qualified_name


def resolve_module_export_info(
    module_name: str,
    raw_symbols_by_header: dict[str, dict[str, ExportedSymbolInfo]],
    dependency_symbols: dict[str, ExportedSymbolInfo],
) -> ModuleExportInfo:
    raw_symbols = {
        qualified_name: symbol
        for header_symbols in raw_symbols_by_header.values()
        for qualified_name, symbol in header_symbols.items()
    }
    available_symbols = {**dependency_symbols, **raw_symbols}
    export_info = ModuleExportInfo(Module=module_name)
    for qualified_name, raw_symbol in sorted(raw_symbols.items()):
        export_info.Symbols[qualified_name] = replace(
            raw_symbol,
            BaseQualifiedName=_resolve_base_name(raw_symbol, available_symbols),
            Functions=[dict(function) for function in raw_symbol.Functions],
        )
        for function in export_info.Symbols[qualified_name].Functions:
            function["Signature"] = function["Signature"].resolve(available_symbols, raw_symbol.Namespace)
            if not function["Signature"].valid():
                raise ValueError(f"DFUNCTION {qualified_name}::{function['Name']}: unsupported resolved function type")
    all_symbols = {**dependency_symbols, **export_info.Symbols}
    for symbol in export_info.Symbols.values():
        if not symbol.Functions:
            continue
        inherited = visible_functions(all_symbols.get(symbol.BaseQualifiedName), all_symbols)
        for local in symbol.Functions:
            if ancestor := inherited.get(local["Name"]):
                raise repeated_function_error(symbol.Header, local["Line"], symbol.QualifiedName, *ancestor)
    return export_info
