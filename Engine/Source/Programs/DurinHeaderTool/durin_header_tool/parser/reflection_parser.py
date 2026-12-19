import hashlib
from pathlib import Path
import re
from typing import TypeAlias

from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedEnumInfo,
    ReflectedEnumValueInfo,
    ReflectedHeaderInfo,
    ReflectedPropertyInfo,
    ReflectedStructInfo,
)
from durin_header_tool.model.source import Declaration, SourceHeader
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.declaration_reader import read_source
from durin_header_tool.parser.function_parser import collect_class_methods, function_export
from durin_header_tool.resolver.reflection_resolver import resolve_symbol_name
from durin_header_tool.parser.annotation_parser import AnnotationEntries, AnnotationUses, annotation_entries, validate_calls
from durin_header_tool.parser.property_parser import (
    HeaderPropertyContext,
    _record_properties,
    _string_metadata,
)

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]
PARSER_CONTEXT_VERSION = "source-reflection-v34"
_FILE_ID_READABLE_PREFIX_LENGTH = 48


def _include_path_for_header(header: str) -> str:
    include_path = Path(header.replace("\\", "/")).as_posix()
    if include_path.startswith("Public/"):
        include_path = include_path[len("Public/"):]
    elif include_path.startswith("Private/"):
        include_path = include_path[len("Private/"):]
    return include_path


def _file_id_for_header(module_name: str, header: str) -> str:
    include_path = _include_path_for_header(header)
    identity = f"{module_name}\0{include_path}".encode("utf-8")
    digest = hashlib.sha256(identity).hexdigest()[:32]
    readable_path = re.sub(r"[^A-Za-z0-9]+", "_", include_path).strip("_")
    readable_path = readable_path[:_FILE_ID_READABLE_PREFIX_LENGTH] or "Header"
    return f"FID_DURIN_{module_name}_{readable_path}_{digest}"


def _make_enum(
    declaration: Declaration, symbol: ExportedSymbolInfo, uses: AnnotationUses, annotations,
) -> ReflectedEnumInfo:
    header = symbol.Header
    result = ReflectedEnumInfo(
        short_name=symbol.ShortName,
        namespace=symbol.Namespace,
        qualified_name=symbol.QualifiedName,
        header=header,
        api=symbol.API,
        namespace_path=symbol.NamespacePath,
        is_scoped=symbol.IsScoped,
        underlying_type=symbol.UnderlyingType,
    )

    if declaration.syntax_error:
        raise ValueError(declaration.syntax_error)
    for item in declaration.enumerators:
        value = ReflectedEnumValueInfo(name=item.name)
        if item.metadata is not None:
            offset = item.metadata
            uses.metadata.pop(offset)
            entries = annotation_entries(annotations[offset])
            value.script = script_exposure(entries, {"ScriptName", "ScriptNoExport"}, header)
            value.display_name = _string_metadata(entries, "DisplayName")
        result.values.append(value)
    entries = annotation_entries(annotations[declaration.marker_offset])
    result.script = _type_script(entries, header)
    result.display_name = _string_metadata(entries, "DisplayName")
    result.legacy_names = _type_legacy_names(entries)
    return result


def _type_legacy_names(entries: AnnotationEntries) -> list[str]:
    names = _string_metadata(entries, "LegacyNames")
    return [name.strip() for name in names.split(";")] if names else []


def _type_script(entries: AnnotationEntries, header: str) -> dict:
    return script_exposure(entries, {"ScriptType", "ScriptName", "ScriptNoExport"}, header)


def _validate_property_legacy_names(
    owner_name: str, properties: list[ReflectedPropertyInfo]
) -> None:
    current_names = {prop.name for prop in properties}
    legacy_owners: dict[str, str] = {}
    for prop in properties:
        for legacy_name in prop.legacy_names:
            if legacy_name == prop.name:
                raise ValueError(
                    f"reflected type '{owner_name}' property '{prop.name}': "
                    "LegacyNames must not contain the current property name"
                )
            if legacy_name in current_names:
                raise ValueError(
                    f"reflected type '{owner_name}' property '{prop.name}': legacy name "
                    f"'{legacy_name}' collides with a current property name"
                )
            previous = legacy_owners.get(legacy_name)
            if previous is not None:
                raise ValueError(
                    f"reflected type '{owner_name}' properties '{previous}' and "
                    f"'{prop.name}' share legacy name '{legacy_name}'"
                )
            legacy_owners[legacy_name] = prop.name


def _validate_property_deprecations(owner_name: str, properties: list[ReflectedPropertyInfo]) -> None:
    routes: set[str] = set()
    for prop in properties:
        route = prop.deprecation
        if not route:
            continue
        if route.historical_name in routes:
            raise ValueError(
                f"reflected type '{owner_name}' has duplicate deprecated route '{route.historical_name}'"
            )
        routes.add(route.historical_name)


def _collect_record_members(
    record: ReflectedClassInfo | ReflectedStructInfo,
    context: HeaderPropertyContext,
    symbols: ExportedSymbols | None,
    declaration: Declaration,
) -> None:
    record.generated_body_line = declaration.generated_body_line
    declarations = list(_record_properties(context, declaration, symbols, record))
    _validate_property_legacy_names(record.qualified_name, declarations)
    _validate_property_deprecations(record.qualified_name, declarations)
    for prop in declarations:
        if isinstance(record, ReflectedClassInfo) and prop.has_flag("ScriptReadWrite") and not prop.has_flag("Edit"):
            raise ValueError(f"{record.header}: ScriptReadWrite object property requires Edit")
    record.properties.extend(declarations)


def parse_reflection_header(
    module_name: str,
    header: str,
    exported_symbols: ExportedSymbols | None = None,
) -> ReflectedHeaderInfo:
    raw = read_source(module_name, header)
    return bind_reflection_header(module_name, raw, exported_symbols)


def bind_reflection_header(
    module_name: str, raw: SourceHeader, exported_symbols: ExportedSymbols | None = None,
) -> ReflectedHeaderInfo:
    header = raw.header
    uses = validate_calls(raw.annotations)
    annotations = {a.offset: a for a in raw.annotations}
    property_context = HeaderPropertyContext(uses.properties, {a.key: (a.offset, a.target) for a in raw.aliases})
    # Direct header parses can lack a module export. Only construct missing symbols.
    exports = exported_symbols or {}
    local = {decl.qualified_name: ExportedSymbolInfo.from_declaration(raw, decl)
             for decl in raw.declarations if decl.qualified_name not in exports}
    symbols = exports | local if local else exports
    for symbol in local.values():
        if symbol.BaseQualifiedName:
            symbol.BaseQualifiedName = resolve_symbol_name(
                symbol.BaseQualifiedName, symbols, declaring_namespace=symbol.Namespace, kinds=("class",),
            ) or symbol.BaseQualifiedName
    classes: list[ReflectedClassInfo] = []
    enums: list[ReflectedEnumInfo] = []
    structs: list[ReflectedStructInfo] = []
    for declaration in raw.declarations:
        qualified_name = declaration.qualified_name
        symbol = symbols[qualified_name]
        if symbol.Kind == "enum":
            enums.append(_make_enum(declaration, symbol, uses, annotations))
            continue

        entries = annotation_entries(annotations[declaration.marker_offset])
        identity = dict(short_name=symbol.ShortName, namespace=symbol.Namespace, qualified_name=qualified_name,
                        header=header, api=symbol.API, namespace_path=symbol.NamespacePath)
        if symbol.Kind == "struct":
            record = ReflectedStructInfo(**identity)
            record.legacy_names = _type_legacy_names(entries)
            structs.append(record)
        else:
            base = symbol.BaseQualifiedName
            if base and exported_symbols is not None and (
                base not in symbols or symbols[base].Kind != "class"
            ):
                raise ValueError(f"{header}: reflected class '{qualified_name}' base '{base}' is not an exported class")
            specifiers = uses.classes[declaration.marker_offset]
            if specifiers.export_only:
                continue
            record = ReflectedClassInfo(
                **identity, base_qualified_name=base, is_abstract=specifiers.is_abstract,
                no_class_default_object=specifiers.no_class_default_object,
                display_name=specifiers.display_name, default_object_name=specifiers.default_object_name,
                legacy_names=list(specifiers.legacy_names),
            )
            classes.append(record)
        record.script = _type_script(entries, header)
        _collect_record_members(record, property_context, exported_symbols, declaration)
        if isinstance(record, ReflectedClassInfo):
            collect_class_methods(declaration, symbol, record, symbols, uses.functions)
            if qualified_name in local:
                symbol.Functions = [function_export(f) for f in record.functions]

    if uses.functions:
        line = annotations[min(uses.functions)].line
        raise ValueError(f"{header}:{line}: DFUNCTION requires a supported method in a reflected DCLASS; "
                         "templates and unattached annotations are unsupported")

    if uses.metadata:
        use = uses.metadata[min(uses.metadata)]
        raise ValueError(
            f"DMETA at line {use.line}, column {use.column}: "
            "annotation is only valid on an enumerator in a reflected enum"
        )

    include_path = _include_path_for_header(header)
    file_id = _file_id_for_header(module_name, header)
    return ReflectedHeaderInfo(module_name, header, include_path, file_id, classes, enums, structs)
