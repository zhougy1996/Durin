"""Project source declarations and resolve the public export against current dependencies."""
import re
from dataclasses import replace

from durin_header_tool.model.source import SourceHeader
from durin_header_tool.parser.declaration_reader import read_source
from durin_header_tool.parser.function_parser import project_functions
from durin_header_tool.model.export_info import (
    ExportedSymbolInfo, ModuleExportInfo, repeated_function_error, visible_functions,
)
from durin_header_tool.resolver.reflection_resolver import (
    resolve_symbol,
    symbol_resolution_diagnostic,
)


_INTEGER = re.compile(r"u?int(?:8|16|32|64)")


def extract_header_export_symbols(module_name: str, header: str) -> dict[str, ExportedSymbolInfo]:
    return project_exports(read_source(module_name, header))


def project_exports(raw: SourceHeader) -> dict[str, ExportedSymbolInfo]:
    symbols = {}
    for decl in raw.declarations:
        key = decl.qualified_name
        symbol = ExportedSymbolInfo.from_declaration(raw, decl)
        if symbol.Kind == "enum" and symbol.UnderlyingType not in ("int", "unsigned char"):
            if not (_INTEGER.fullmatch(symbol.UnderlyingType) and symbol.NamespacePath
                    and symbol.NamespacePath[0].name == "Durin"):
                line = decl.line
                raise ValueError(f"{raw.header}: line {line}: unsupported underlying type for enum {key}")
        symbol.Functions = project_functions(decl, symbol)
        symbols[key] = symbol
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
    raw_symbols = {}
    for header, symbols in sorted(raw_symbols_by_header.items()):
        for name, symbol in symbols.items():
            if name in raw_symbols:
                raise ValueError(f"Duplicate reflected type '{name}' in {raw_symbols[name].Header} and {header}")
            raw_symbols[name] = symbol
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
