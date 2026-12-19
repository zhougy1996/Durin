from dataclasses import dataclass, field, fields
from pathlib import Path
import json
from durin_header_tool.model.function_signature import FunctionSignature

from durin_header_tool import io as utils
from durin_header_tool.model.reflection_info import (
    GeneratedSymbol,
    NamespaceSegment,
    make_generated_symbol,
)

EXPORT_SCHEMA_VERSION = 13


class ModuleExportSchemaMismatchError(ValueError):
    def __init__(self, module_export_file_path: Path, found: object) -> None:
        self.module_export_file_path = module_export_file_path
        self.found = found
        self.expected = EXPORT_SCHEMA_VERSION
        super().__init__(
            f"Module export file '{module_export_file_path}' uses schema {found}; "
            f"expected {self.expected}."
        )


@dataclass
class ExportedSymbolInfo:
    Kind: str
    ShortName: str
    Namespace: str
    QualifiedName: str
    Header: str
    API: str
    NamespacePath: tuple[NamespaceSegment, ...] = ()
    BaseQualifiedName: str = ""
    IsScoped: bool = False
    UnderlyingType: str = ""
    Functions: list[dict] = field(default_factory=list)

    def __post_init__(self) -> None:
        if not self.NamespacePath:
            self.NamespacePath = tuple(
                NamespaceSegment(segment)
                for segment in self.Namespace.split("::")
                if segment
            )

    @classmethod
    def from_declaration(cls, source, decl):
        path = tuple(NamespaceSegment(part.name, part.is_inline) for part in decl.path)
        return cls(decl.kind, decl.name, "::".join(s.name for s in decl.path), decl.qualified_name,
                   source.header, source.api, path, decl.base, decl.scoped, decl.underlying)

    @property
    def generated_symbol(self) -> GeneratedSymbol:
        return make_generated_symbol(self.Kind, self.ShortName, self.NamespacePath)

    def to_json(self) -> dict[str, object]:
        result = {field_info.name: getattr(self, field_info.name) for field_info in fields(self)}
        result["Functions"] = [dict(f, Signature=f["Signature"].to_json()) for f in self.Functions]
        result["NamespacePath"] = [
            {"Name": segment.name, "IsInline": segment.is_inline}
            for segment in self.NamespacePath
        ]
        return result

    @classmethod
    def from_json(cls, data: object) -> "ExportedSymbolInfo":
        expected_fields = {field_info.name for field_info in fields(cls)}
        if not isinstance(data, dict) or set(data) != expected_fields:
            raise ValueError("The exported symbol has an invalid JSON object shape.")
        for field_name in expected_fields - {"NamespacePath", "IsScoped", "Functions"}:
            if not isinstance(data[field_name], str):
                raise ValueError(f"Exported symbol field '{field_name}' must be a string.")
        raw_namespace_path = data["NamespacePath"]
        if not isinstance(raw_namespace_path, list):
            raise ValueError("Exported symbol field 'NamespacePath' must be an array.")
        namespace_path: list[NamespaceSegment] = []
        for raw_segment in raw_namespace_path:
            if (
                not isinstance(raw_segment, dict)
                or set(raw_segment) != {"Name", "IsInline"}
                or not isinstance(raw_segment["Name"], str)
                or not raw_segment["Name"]
                or not isinstance(raw_segment["IsInline"], bool)
            ):
                raise ValueError("Exported symbol NamespacePath contains an invalid segment.")
            namespace_path.append(NamespaceSegment(raw_segment["Name"], raw_segment["IsInline"]))
        if not isinstance(data["IsScoped"], bool):
            raise ValueError("Exported symbol field 'IsScoped' must be a boolean.")
        functions = data["Functions"]
        if not isinstance(functions, list):
            raise ValueError("Exported Functions must be an array")
        names = set()
        decoded_functions = []
        for function in functions:
            if (not isinstance(function, dict)
                    or set(function) != {"Name", "Virtual", "Final", "Signature", "Line"}
                    or not isinstance(function["Name"], str) or not function["Name"]
                    or function["Name"] in names
                    or not isinstance(function["Virtual"], bool)
                    or not isinstance(function["Final"], bool)
                    or (function["Final"] and not function["Virtual"])
                    or type(function["Line"]) is not int or function["Line"] < 1):
                raise ValueError("Invalid exported function summary")
            names.add(function["Name"])
            signature = FunctionSignature.from_json(function["Signature"])
            decoded_functions.append(dict(function, Signature=signature))
        decoded = dict(data, Functions=decoded_functions)
        decoded["NamespacePath"] = tuple(namespace_path)
        symbol = cls(**decoded)
        if symbol.Namespace != symbol.generated_symbol.namespace:
            raise ValueError("Exported symbol Namespace disagrees with NamespacePath.")
        expected_qualified_name = (
            f"{symbol.Namespace}::{symbol.ShortName}" if symbol.Namespace else symbol.ShortName
        )
        if symbol.QualifiedName != expected_qualified_name:
            raise ValueError("Exported symbol QualifiedName disagrees with its semantic fields.")
        return symbol


def class_chain(symbol: ExportedSymbolInfo | None, symbols: dict[str, ExportedSymbolInfo]):
    """Visit the starting class first, stopping at missing or repeated identities."""
    visited = set()
    while symbol and symbol.QualifiedName not in visited:
        visited.add(symbol.QualifiedName)
        yield symbol
        symbol = symbols.get(symbol.BaseQualifiedName)


def visible_functions(symbol, symbols):
    functions = {}
    for owner in class_chain(symbol, symbols):
        for function in owner.Functions:
            functions.setdefault(function["Name"], (owner, function))
    return functions


def repeated_function_error(header, line, owner, base, function):
    name = function["Name"]
    return ValueError(
        f"{header}:{line}: {owner}::{name} repeats DFUNCTION from "
        f"{base.QualifiedName}::{name} at {base.Header}:{function['Line']}. "
        "Remove DFUNCTION for a compatible virtual override or choose a distinct name.")


@dataclass
class ModuleExportInfo:
    SchemaVersion: int = EXPORT_SCHEMA_VERSION
    Module: str = ""
    Symbols: dict[str, ExportedSymbolInfo] = field(default_factory=dict)

    @classmethod
    def from_file(cls, module_export_file_path: Path) -> "ModuleExportInfo":
        raw_json_data = utils.load_json_file(module_export_file_path)
        if not isinstance(raw_json_data, dict) or not isinstance(raw_json_data.get("Symbols", {}), dict):
            raise ValueError(f"Module export file '{module_export_file_path}' has an invalid JSON structure.")
        schema_version = raw_json_data.get("SchemaVersion", 0)
        if schema_version != EXPORT_SCHEMA_VERSION:
            raise ModuleExportSchemaMismatchError(module_export_file_path, schema_version)
        symbols = {
            qualified_name: ExportedSymbolInfo.from_json(symbol_data)
            for qualified_name, symbol_data in raw_json_data.get("Symbols", {}).items()
        }
        return cls(
            SchemaVersion=schema_version,
            Module=raw_json_data.get("Module", ""),
            Symbols=symbols,
        )


def load_module_export_file(module_export_file_path: Path) -> ModuleExportInfo:
    return ModuleExportInfo.from_file(module_export_file_path)


def save_module_export_file(export_info: ModuleExportInfo) -> bytes:
    output_path = utils.get_module_export_file_path(export_info.Module)
    json_data = {
        "SchemaVersion": export_info.SchemaVersion,
        "Module": export_info.Module,
        "Symbols": {
            qualified_name: symbol.to_json()
            for qualified_name, symbol in export_info.Symbols.items()
        },
    }
    # Cached function summaries have sorted keys, while fresh ones follow
    # insertion order. Sort every object so both paths publish identical bytes.
    content = json.dumps(json_data, indent=4, sort_keys=True)
    return utils.generate_file(output_path, content)
