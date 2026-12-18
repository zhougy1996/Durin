"""Diagnostic dependency snapshots shared by DHT tests and benchmarks."""
import json

from durin_header_tool.model.export_info import ExportedSymbolInfo, class_chain
from durin_header_tool.model.reflection_info import ReflectedHeaderInfo


def resolved_symbol_dependencies_for_header(
    header_info: ReflectedHeaderInfo, symbols: dict[str, ExportedSymbolInfo],
) -> dict[str, dict[str, str]]:
    names = set()
    for record in (*header_info.classes, *header_info.structs):
        for prop in record.properties:
            names.update(t.target for t in prop.value_type.walk() if t.target)

    for cls in header_info.classes:
        names.update(base.QualifiedName for base in class_chain(symbols.get(cls.base_qualified_name), symbols))
        for function in cls.functions:
            for value in (function.return_type, *(p.value_type for p in function.parameters)):
                names.update(t.target for t in value.walk() if t.target)

    return {name: _symbol_dependency_snapshot(symbols[name]) for name in sorted(names) if name in symbols}


def _symbol_dependency_snapshot(symbol: ExportedSymbolInfo) -> dict[str, str]:
    return {
        "GeneratedHelperReference": symbol.generated_symbol.helper_reference,
        "NamespacePath": "/".join(
            ("inline:" if segment.is_inline else "namespace:") + segment.name
            for segment in symbol.NamespacePath
        ),
        "API": symbol.API,
        "BaseQualifiedName": symbol.BaseQualifiedName,
        "Functions": json.dumps(symbol.to_json()["Functions"], sort_keys=True),
        "Kind": symbol.Kind,
        "UnderlyingType": symbol.UnderlyingType,
    }
