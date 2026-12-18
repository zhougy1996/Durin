"""Diagnostic dependency snapshots shared by DHT tests and benchmarks."""
from collections.abc import Iterator
import json

from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import ReflectedHeaderInfo


def resolved_symbol_dependencies_for_header(
    header_info: ReflectedHeaderInfo, symbols: dict[str, ExportedSymbolInfo],
) -> dict[str, dict[str, str]]:
    names = set()
    for record in (*header_info.classes, *header_info.structs):
        for prop in record.properties:
            names.update(node.referenced_type for node in prop.walk_postorder() if node.referenced_type)

    for cls in header_info.classes:
        base = cls.base_qualified_name
        ancestors = set()
        while base in symbols and base not in ancestors:
            ancestors.add(base)
            base = symbols[base].BaseQualifiedName
        names.update(ancestors)
        for function in cls.functions:
            names.update(_function_type_names(function.return_kind))
            for parameter in function.parameters:
                names.update(_function_type_names(parameter.kind))

    return {name: _symbol_dependency_snapshot(symbols[name]) for name in sorted(names) if name in symbols}


def _function_type_names(value: str | dict) -> Iterator[str]:
    if isinstance(value, dict):
        if "Name" in value:
            yield value["Name"]
        for key in ("Inner", "Key", "Value"):
            if key in value:
                yield from _function_type_names(value[key])


def _symbol_dependency_snapshot(symbol: ExportedSymbolInfo) -> dict[str, str]:
    return {
        "GeneratedHelperReference": symbol.generated_symbol.helper_reference,
        "NamespacePath": "/".join(
            ("inline:" if segment.is_inline else "namespace:") + segment.name
            for segment in symbol.NamespacePath
        ),
        "API": symbol.API,
        "BaseQualifiedName": symbol.BaseQualifiedName,
        "Functions": json.dumps(symbol.Functions, sort_keys=True),
        "Kind": symbol.Kind,
        "UnderlyingType": symbol.UnderlyingType,
    }
