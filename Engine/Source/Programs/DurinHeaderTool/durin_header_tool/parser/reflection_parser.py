from durin_header_tool.parser.property_parser import _annotation_entries
from durin_header_tool.parser.script_exposure import script_exposure
from dataclasses import dataclass
from pathlib import Path
import re
from typing import TypeAlias

import clang.cindex

from durin_header_tool import config as configs
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedEnumInfo,
    ReflectedEnumValueInfo,
    ReflectedHeaderInfo,
    PropertyDeclaration,
    ReflectedPropertyInfo,
    ReflectedStructInfo,
)
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.source_context import HeaderSourceContext
from durin_header_tool.parser.function_parser import parse_functions, validate_function_inheritance
from durin_header_tool.resolver.reflection_resolver import (
    resolve_symbol,
    resolve_symbol_name,
    symbol_resolution_diagnostic,
)

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]

from durin_header_tool.parser.annotation_rewriter import (
    _DMetaUse,
    _class_specifiers_from_payload,
    _dmeta_use_id,
    _make_dht_parse_source,
    _replace_macro_calls,
    make_dht_parse_source,
)
from durin_header_tool.parser.reflection_ast_helpers import (
    _base_qualified_name,
    _cursor_source_line_range,
    _get_annotation,
    _is_default_constructor,
    _is_object_initializer_constructor,
    _qualified_name,
    _scan_generated_body_line,
    _semantic_namespace,
    _semantic_namespace_path,
    _source_base_name,
)
from durin_header_tool.parser.property_parser import (
    HeaderPropertyContext,
    _record_properties,
    _normalize_type_spelling,
    _string_metadata_from_annotation,
    _string_list_metadata_from_annotation,
)
from durin_header_tool.parser.clang_context import (
    PARSER_CONTEXT_VERSION,
    _file_id_for_header,
    _include_path_for_header,
    _parse_translation_unit,
    _validate_preprocessor_context,
    _skipped_source_lines,
)








def _is_scoped_enum(enum_cursor: clang.cindex.Cursor) -> bool:
    return bool(enum_cursor.is_scoped_enum())




def _make_enum(
    enum_cursor: clang.cindex.Cursor,
    module_config,
    header: str,
    annotation: str,
    consumed_dmeta_uses: set[int],
    *, export_mode: bool,
) -> ReflectedEnumInfo:
    qualified_name = _qualified_name(enum_cursor)
    namespace_path = _semantic_namespace_path(enum_cursor)
    underlying_type = _normalize_type_spelling(enum_cursor.enum_type.spelling)
    values: list[ReflectedEnumValueInfo] = []
    for child in enum_cursor.get_children():
        if child.kind == clang.cindex.CursorKind.ENUM_CONSTANT_DECL:
            value_annotation = _get_annotation(child)
            dmeta_use_id = _dmeta_use_id(value_annotation)
            script = {}
            if dmeta_use_id is not None:
                consumed_dmeta_uses.add(dmeta_use_id)
                script = script_exposure(_annotation_entries(value_annotation), {"ScriptName", "ScriptNoExport"}, header)
            if not export_mode:
                values.append(ReflectedEnumValueInfo(
                    name=child.spelling, value=int(child.enum_value), script=script,
                    display_name=_string_metadata_from_annotation(value_annotation, "DisplayName"),
                ))
    return ReflectedEnumInfo(
        short_name=enum_cursor.spelling,
        script=script_exposure(_annotation_entries(annotation), {"ScriptType", "ScriptName", "ScriptNoExport"}, header),
        namespace=_semantic_namespace(enum_cursor),
        qualified_name=qualified_name,
        header=header,
        api=module_config.api_macro,
        namespace_path=namespace_path,
        is_scoped=_is_scoped_enum(enum_cursor),
        underlying_type=underlying_type,
        display_name=_string_metadata_from_annotation(annotation, "DisplayName"),
        legacy_names=_string_list_metadata_from_annotation(annotation, "LegacyNames"),
        values=values,
    )






def _validate_property_legacy_names(
    owner_name: str, properties: list[PropertyDeclaration]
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


def _validate_property_deprecations(owner_name: str, properties: list[PropertyDeclaration]) -> None:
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


def _collect_class_special_member(record: ReflectedClassInfo, member: clang.cindex.Cursor) -> None:
    if _is_default_constructor(member):
        record.has_default_constructor = True
    elif _is_object_initializer_constructor(member):
        record.has_object_initializer_constructor = True
    elif member.kind == clang.cindex.CursorKind.DESTRUCTOR:
        record.has_destructor = True


def _collect_record_members(
    record: ReflectedClassInfo | ReflectedStructInfo,
    cursor: clang.cindex.Cursor,
    context: HeaderPropertyContext,
    symbols: ExportedSymbols | None,
    export_mode: bool,
    start: tuple[int, int],
) -> None:
    if not export_mode:
        record.generated_body_line = _scan_generated_body_line(
            context.source, cursor, context=context.source_context, start=start,
        )
    fields = []
    for member in cursor.get_children():
        if member.kind == clang.cindex.CursorKind.FIELD_DECL:
            fields.append(member)
        elif not export_mode and isinstance(record, ReflectedClassInfo):
            _collect_class_special_member(record, member)

    declarations = list(_record_properties(
        cursor, fields, context, context.source_context.scope_bounds(*start),
        symbols, record.namespace, export_mode=export_mode,
    ))
    _validate_property_legacy_names(record.qualified_name, declarations)
    _validate_property_deprecations(record.qualified_name, declarations)
    for prop in declarations:
        if isinstance(record, ReflectedClassInfo) and prop.has_flag("ScriptReadWrite") and not prop.has_flag("Edit"):
            raise ValueError(f"{record.header}: ScriptReadWrite object property requires Edit")
        if isinstance(prop, ReflectedPropertyInfo):
            record.properties.append(prop)


def parse_reflection_header(
    module_name: str,
    header: str,
    exported_symbols: ExportedSymbols | None = None,
    export_mode: bool = False,
) -> ReflectedHeaderInfo:
    module_config = configs.get_module_config(module_name)
    header_path = (module_config.module_dir / header).resolve()
    source = header_path.read_text(encoding="utf-8")
    source_context = HeaderSourceContext(source)
    _validate_preprocessor_context(source, context=source_context)
    tu, dmeta_uses = _parse_translation_unit(
        module_name,
        header,
        header_path,
        source,
        export_mode,
        exported_symbols,
        context=source_context,
    )
    skipped_lines = _skipped_source_lines(tu, header_path)
    if skipped_lines:
        source = "".join(
            "".join("\n" if char == "\n" else " " for char in line)
            if number in skipped_lines else line
            for number, line in enumerate(source.splitlines(keepends=True), start=1)
        )
    dmeta_uses = {key: use for key, use in dmeta_uses.items() if use.line not in skipped_lines}
    if source != source_context.source:
        source_context = HeaderSourceContext(source)
    # Masking may produce an equal copy; keep subsequent checks identity-only.
    source = source_context.source
    property_context = HeaderPropertyContext.from_source(source, source_context=source_context)

    classes: list[ReflectedClassInfo] = []
    enums: list[ReflectedEnumInfo] = []
    structs: list[ReflectedStructInfo] = []
    consumed_dmeta_uses: set[int] = set()

    # Macro expansion changes columns. Locate each reflected record in source
    # order, including repeated short names in different namespaces on one line.
    next_record = 0

    def record_start(cursor: clang.cindex.Cursor) -> tuple[int, int]:
        nonlocal next_record
        scanner = source_context.scanner
        line = cursor.location.line
        start = scanner.position_from_line_column(line, 1)
        end = scanner.position_from_line_column(line + 1, 1) if line < scanner.line_count else len(source)
        pattern = re.compile(rf"\b{re.escape(cursor.spelling)}\b")
        for match in pattern.finditer(source, max(start, next_record), end):
            if scanner.is_code_position(match.start()):
                position = scanner.line_column(match.start())
                bounds = source_context.scope_bounds(*position)
                if bounds:
                    next_record = bounds[1] + 1
                return position
        return cursor.extent.start.line, cursor.extent.start.column

    def visit(parent: clang.cindex.Cursor) -> None:
        children = list(parent.get_children())
        pending_dclass_annotation = ""
        pending_dstruct_annotation = ""
        pending_denum_annotation = ""
        for child in children:
            if child.location.file is None or Path(str(child.location.file)) != header_path:
                continue

            if child.kind == clang.cindex.CursorKind.FUNCTION_DECL and child.spelling.startswith("DHT_CLASS_"):
                annotation = _get_annotation(child)
                pending_dclass_annotation = annotation if annotation.startswith("DCLASS") else ""
                continue
            if child.kind == clang.cindex.CursorKind.FUNCTION_DECL and child.spelling.startswith("DHT_STRUCT_"):
                annotation = _get_annotation(child)
                pending_dstruct_annotation = annotation if annotation.startswith("DSTRUCT") else ""
                continue
            if child.kind == clang.cindex.CursorKind.FUNCTION_DECL and child.spelling.startswith("DHT_ENUM_"):
                annotation = _get_annotation(child)
                pending_denum_annotation = annotation if annotation.startswith("DENUM") else ""
                continue

            if pending_dstruct_annotation and child.kind == clang.cindex.CursorKind.STRUCT_DECL and child.spelling:
                qualified_name = _qualified_name(child)
                declaring_namespace = _semantic_namespace(child)
                namespace_path = _semantic_namespace_path(child)
                reflected_struct = ReflectedStructInfo(
                    script=script_exposure(_annotation_entries(pending_dstruct_annotation), {"ScriptType", "ScriptName", "ScriptNoExport"}, header),
                    short_name=child.spelling,
                    namespace=declaring_namespace,
                    qualified_name=qualified_name,
                    header=header,
                    api=module_config.api_macro,
                    namespace_path=namespace_path,
                    legacy_names=_string_list_metadata_from_annotation(
                        pending_dstruct_annotation, "LegacyNames"
                    ),
                )
                if parse_functions(child, header):
                    raise ValueError(f"{header}: DFUNCTION is not supported on DSTRUCT")
                _collect_record_members(
                    reflected_struct, child, property_context, exported_symbols, export_mode, record_start(child),
                )
                structs.append(reflected_struct)
                pending_dstruct_annotation = ""
                continue

            if pending_dclass_annotation and child.kind in (clang.cindex.CursorKind.CLASS_DECL, clang.cindex.CursorKind.STRUCT_DECL) and child.spelling:
                qualified_name = _qualified_name(child)
                declaring_namespace = _semantic_namespace(child)
                namespace_path = _semantic_namespace_path(child)
                class_payload = pending_dclass_annotation.split(",", 1)[1] if "," in pending_dclass_annotation else ""
                class_specifiers = _class_specifiers_from_payload(
                    class_payload, child.location.line, child.location.column
                )
                source_base_name = _source_base_name(source, child, context=source_context)
                ast_base_name = _base_qualified_name(child)
                base_qualified_name = source_base_name or ast_base_name
                if exported_symbols and base_qualified_name:
                    source_base_identity = resolve_symbol_name(
                        base_qualified_name, exported_symbols,
                        declaring_namespace=declaring_namespace, kinds=("class",),
                    )
                    ast_base_identity = resolve_symbol_name(
                        ast_base_name, exported_symbols,
                        declaring_namespace=declaring_namespace, kinds=("class",),
                    ) if ast_base_name and ast_base_name != base_qualified_name else None
                    if (
                        source_base_identity and ast_base_identity
                        and source_base_identity != ast_base_identity
                    ):
                        raise ValueError(
                            f"{header}: reflected class '{qualified_name}' base AST/source "
                            f"identity disagreement: source={source_base_identity}, "
                            f"AST={ast_base_identity}"
                        )
                    base_qualified_name = ast_base_identity or source_base_identity or base_qualified_name
                reflected_class = ReflectedClassInfo(
                    script=script_exposure(_annotation_entries(pending_dclass_annotation), {"ScriptType", "ScriptName", "ScriptNoExport"}, header),
                    short_name=child.spelling,
                    namespace=declaring_namespace,
                    qualified_name=qualified_name,
                    header=header,
                    api=module_config.api_macro,
                    namespace_path=namespace_path,
                    base_qualified_name=base_qualified_name,
                    is_abstract=class_specifiers.is_abstract,
                    no_class_default_object=class_specifiers.no_class_default_object,
                    display_name=class_specifiers.display_name,
                    default_object_name=class_specifiers.default_object_name,
                    legacy_names=list(class_specifiers.legacy_names),
                )
                _collect_record_members(
                    reflected_class, child, property_context, exported_symbols, export_mode, record_start(child),
                )
                function_symbols = dict(exported_symbols or {})
                for local in [*structs, *enums, *classes, reflected_class]:
                    function_symbols[local.qualified_name] = ExportedSymbolInfo(
                        Kind=local.generated_symbol.kind,
                        ShortName=local.short_name, Namespace=local.namespace, QualifiedName=local.qualified_name,
                        Header=local.header, API=local.api, IsScoped=getattr(local, "is_scoped", False))
                reflected_class.functions = parse_functions(child, header, function_symbols,
                                                            declaring_namespace, export_mode=export_mode)
                if exported_symbols and not export_mode:
                    validate_function_inheritance(child, reflected_class, header, exported_symbols)
                classes.append(reflected_class)
                pending_dclass_annotation = ""
                continue

            if pending_denum_annotation and child.kind == clang.cindex.CursorKind.ENUM_DECL and child.spelling:
                enums.append(
                    _make_enum(
                        child,
                        module_config,
                        header,
                        pending_denum_annotation,
                        consumed_dmeta_uses, export_mode=export_mode,
                    )
                )
                pending_denum_annotation = ""
                continue

            if child.kind in (clang.cindex.CursorKind.NAMESPACE, clang.cindex.CursorKind.TRANSLATION_UNIT):
                visit(child)

    visit(tu.cursor)

    function_markers = []
    def count_function_marker(payload, line, column):
        function_markers.append((line, column))
        return ""
    _replace_macro_calls(source, "DFUNCTION", count_function_marker, context=source_context)
    if len(function_markers) != sum(len(c.functions) for c in classes):
        raise ValueError(f"{header}: DFUNCTION requires a supported method in a reflected DCLASS; "
                         "templates and unattached annotations are unsupported")

    unconsumed_dmeta_uses = dmeta_uses.keys() - consumed_dmeta_uses
    if unconsumed_dmeta_uses:
        use = dmeta_uses[min(unconsumed_dmeta_uses)]
        raise ValueError(
            f"DMETA at line {use.line}, column {use.column}: "
            "annotation is only valid on an enumerator in a reflected enum"
        )

    rel = Path(header)
    include_path = _include_path_for_header(header)
    file_id = _file_id_for_header(module_name, header)
    return ReflectedHeaderInfo(module_name, header, include_path, file_id, classes, enums, structs)
