import hashlib
from pathlib import Path
import re
from typing import TypeAlias

from durin_header_tool import config as configs
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedEnumInfo,
    ReflectedEnumValueInfo,
    ReflectedHeaderInfo,
    ReflectedPropertyInfo,
    ReflectedStructInfo,
)
from durin_header_tool.parser.source_context import HeaderSourceContext
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.declaration_reader import Declaration, read_declarations, read_enumerators
from durin_header_tool.parser.preprocessor import active_source
from durin_header_tool.parser.function_parser import collect_class_methods, function_export, parse_functions
from durin_header_tool.resolver.reflection_resolver import resolve_symbol_name
from durin_header_tool.parser.annotation_parser import AnnotationEntries, AnnotationUses, annotation_entries, validate_annotations
from durin_header_tool.parser.property_parser import (
    HeaderPropertyContext,
    _record_properties,
    _string_metadata,
)

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]
PARSER_CONTEXT_VERSION = "source-reflection-v32"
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
    context: HeaderSourceContext, declaration: Declaration, uses: AnnotationUses,
) -> ReflectedEnumInfo:
    symbol = declaration.symbol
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

    for name, marker in read_enumerators(context, declaration):
        value = ReflectedEnumValueInfo(name=name)
        if marker:
            uses.metadata.pop(marker.token.start())
            opening = context.source.index("(", marker.token.end())
            metadata = "DMETA," + context.source[opening + 1:marker.end - 1].strip()
            entries = annotation_entries(metadata)
            value.script = script_exposure(entries, {"ScriptName", "ScriptNoExport"}, header)
            value.display_name = _string_metadata(entries, "DisplayName")
        result.values.append(value)
    entries = annotation_entries(declaration.annotation)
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
    declarations = list(_record_properties(context, declaration, symbols))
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
    module_config = configs.get_module_config(module_name)
    header_path = (module_config.module_dir / header).resolve()
    source = header_path.read_text(encoding="utf-8")
    try:
        source_context, local_macros = active_source(HeaderSourceContext(source), for_export=False)
    except ValueError as error:
        raise ValueError(f"{header}: {error}") from error
    source = source_context.source
    uses = validate_annotations(source_context)
    property_context = HeaderPropertyContext.from_source(
        source, source_context=source_context, annotations=uses.properties,
    )
    declarations = read_declarations(source_context, module_config.api_macro, header,
                                     on_alias=property_context.record_alias, local_macros=local_macros)

    function_symbols = {key: decl.symbol for key, decl in declarations.items()}
    function_symbols.update(exported_symbols or {})
    classes: list[ReflectedClassInfo] = []
    enums: list[ReflectedEnumInfo] = []
    structs: list[ReflectedStructInfo] = []
    for qualified_name, declaration in declarations.items():
        symbol = declaration.symbol
        if symbol.Kind == "enum":
            enums.append(_make_enum(source_context, declaration, uses))
            continue

        entries = annotation_entries(declaration.annotation)
        identity = dict(short_name=symbol.ShortName, namespace=symbol.Namespace, qualified_name=qualified_name,
                        header=header, api=symbol.API, namespace_path=symbol.NamespacePath)
        if symbol.Kind == "struct":
            parse_functions(source_context, declaration)
            record = ReflectedStructInfo(**identity)
            record.legacy_names = _type_legacy_names(entries)
            structs.append(record)
        else:
            base = symbol.BaseQualifiedName
            if exported_symbols and base:
                base = resolve_symbol_name(base, exported_symbols, declaring_namespace=symbol.Namespace,
                                           kinds=("class",)) or base
            specifiers = uses.classes[declaration.marker_offset]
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
            collect_class_methods(source_context, declaration, record, function_symbols, uses.functions)
            symbol.Functions = [function_export(f) for f in record.functions]

    if uses.functions:
        line = source_context.scanner.line_number(min(uses.functions))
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
