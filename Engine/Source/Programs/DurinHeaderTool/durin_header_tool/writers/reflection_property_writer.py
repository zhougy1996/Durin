
from durin_header_tool.model.value_type import ValueType
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedPropertyInfo,
    ReflectedStructInfo,
)
from durin_header_tool.writers.reflection_writer_common import _cpp_string_literal, _line


ExportedSymbols = dict[str, ExportedSymbolInfo]


PROPERTY_PARAM_BY_KIND = {
    "Int8": "FInt8PropertyParams",
    "Int16": "FInt16PropertyParams",
    "Int32": "FInt32PropertyParams",
    "Int64": "FInt64PropertyParams",
    "UInt8": "FUInt8PropertyParams",
    "UInt16": "FUInt16PropertyParams",
    "UInt32": "FUInt32PropertyParams",
    "UInt64": "FUInt64PropertyParams",
    "Float": "FFloatPropertyParams",
    "Double": "FDoublePropertyParams",
    "Bool": "FBoolPropertyParams",
    "String": "FStringPropertyParams",
    "Name": "FNamePropertyParams",
    "Guid": "FGuidPropertyParams",
    "Byte": "FBytePropertyParams",
    "Blob": "FBlobPropertyParams",
    "BulkData": "FBulkDataPropertyParams",
    "Enum": "FEnumPropertyParams",
    "Object": "FObjectPropertyParams",
    "ObjectPtr": "FObjectPropertyParams",
    "SoftObject": "FSoftObjectPropertyParams",
    "WeakObject": "FWeakObjectPropertyParams",
    "Array": "FArrayPropertyParams",
    "Map": "FMapPropertyParams",
    "Struct": "FStructPropertyParams",
}


def _property_nodes(name: str, value: ValueType):
    """Emit nested storage before its owner. Only the root has field metadata."""
    if value.kind == "Array":
        yield from _property_nodes(name + "_Inner", value.arguments[0])
    elif value.kind == "Map":
        yield from _property_nodes(name + "_Key", value.arguments[0])
        yield from _property_nodes(name + "_Value", value.arguments[1])
    yield name, value


def _property_decls(prop: ReflectedPropertyInfo) -> list[str]:
    decls = []
    for name, value in _property_nodes(prop.name, prop.value_type):
        if name == prop.name:
            decls.extend(_metadata_decls(prop))
        param_type = PROPERTY_PARAM_BY_KIND[value.kind]
        decls.append(_line(f"static const Durin::DurinCodeGen::{param_type} NewProp_{name};", 1))
    return decls


def _metadata_decls(prop: ReflectedPropertyInfo) -> list[str]:
    decls: list[str] = []
    if prop.metadata:
        decls.append(_line(f"static const Durin::DurinCodeGen::FMetaDataPair NewProp_{prop.name}_MetaData[];", 1))
    if prop.typed_metadata:
        decls.append(_line(f"static const Durin::FPropertyMetadataParams NewProp_{prop.name}_TypedMetaData;", 1))
    if prop.legacy_names:
        decls.append(_line(f"static const char* const NewProp_{prop.name}_LegacyNames[];", 1))
    return decls


def _property_definitions(
    class_info: ReflectedClassInfo | ReflectedStructInfo,
    prop: ReflectedPropertyInfo,
    symbols: ExportedSymbols,
) -> str:
    return "".join(
        _property_definition(class_info, name, value, symbols, prop if name == prop.name else None)
        for name, value in _property_nodes(prop.name, prop.value_type)
    )


def _property_metadata(class_info, prop: ReflectedPropertyInfo) -> tuple[str, str]:
    content = ""
    if prop.typed_metadata:
        metadata_name = f"{class_info.generated_statics_name}::NewProp_{prop.name}_TypedMetaData"
        typed = prop.typed_metadata
        def string_or_null(value: str) -> str:
            return _cpp_string_literal(value) if value else "nullptr"
        def number(value: str) -> str:
            if not value:
                return "{}"
            if typed.numeric_kind == "Signed":
                literal = "(-9223372036854775807LL - 1)" if value == "-9223372036854775808" else f"{value}LL"
                return f"Durin::FPropertyMetadataNumber::FromSigned({literal})"
            if typed.numeric_kind == "Unsigned":
                return f"Durin::FPropertyMetadataNumber::FromUnsigned({value}ULL)"
            if typed.numeric_kind == "Float":
                literal = value if any(marker in value.lower() for marker in (".", "e")) else f"{value}.0"
                return f"Durin::FPropertyMetadataNumber::FromFloat({literal}f)"
            literal = value if any(marker in value.lower() for marker in (".", "e")) else f"{value}.0"
            return f"Durin::FPropertyMetadataNumber::FromDouble({literal})"
        precision = str(typed.precision) if typed.precision is not None else "-1"
        content += (
            f"const Durin::FPropertyMetadataParams {metadata_name} = {{ "
            f"{string_or_null(typed.display_name)}, {string_or_null(typed.tooltip)}, "
            f"{string_or_null(typed.category)}, Durin::EPropertyUnit::{typed.units or 'None'}, "
            f"{number(typed.step)}, {precision}, {number(typed.clamp_min)}, "
            f"{number(typed.clamp_max)}, {number(typed.ui_min)}, {number(typed.ui_max)} }};\n"
        )
    metadata_ref = "nullptr"
    metadata_count = "0"
    if prop.metadata:
        metadata_name = f"{class_info.generated_statics_name}::NewProp_{prop.name}_MetaData"
        entries = ", ".join(
            f"{{ {_cpp_string_literal(key)}, {_cpp_string_literal(value)} }}" for key, value in prop.metadata
        )
        content += f"const Durin::DurinCodeGen::FMetaDataPair {metadata_name}[] = {{ {entries} }};\n"
        metadata_ref = metadata_name
        metadata_count = str(len(prop.metadata))
    if prop.legacy_names:
        legacy_names_name = f"{class_info.generated_statics_name}::NewProp_{prop.name}_LegacyNames"
        entries = ", ".join(_cpp_string_literal(name) for name in prop.legacy_names)
        content += f"const char* const {legacy_names_name}[] = {{ {entries} }};\n"
    arguments = f", {metadata_ref}, {metadata_count}" if prop.metadata else ""
    return content, arguments


def _property_definition(class_info, name: str, value: ValueType, symbols: ExportedSymbols,
                         prop: ReflectedPropertyInfo | None) -> str:
    content, metadata_arguments = _property_metadata(class_info, prop) if prop else ("", "")
    param_type = PROPERTY_PARAM_BY_KIND[value.kind]
    flags = prop.flags if prop and prop.flags != "None" else "Durin::EPropertyFlags::None"
    offset = f"static_cast<::uint32>(STRUCT_OFFSET({class_info.qualified_name}, {name}))" if prop else "0"
    dimension = prop.array_dim if prop else 1
    if dimension is None:
        dimension = f"{class_info.generated_statics_name}::ArrayDim_{name}"
    args = f'"{name}", {flags}, {dimension}, {offset}'
    symbol = symbols.get(value.target)
    helper = symbol.generated_symbol.helper_reference if symbol else "nullptr"
    child = f"&{class_info.generated_statics_name}::NewProp_{name}_"
    cpp = (f"std::remove_extent_t<decltype((({class_info.qualified_name}*)0)->{name})>"
           if prop else value.cpp(field=True))
    factory = f"Durin::DurinCodeGen::{param_type}"
    if value.kind in ("Struct", "Enum"):
        initializer = f"{{ {args}, {helper}{metadata_arguments} }}"
    elif value.kind == "Array":
        initializer = f"{{ {args}, {child}Inner, &Durin::ResolveArrayBinding<{cpp}>{metadata_arguments} }}"
    elif value.kind == "Map":
        initializer = f"{{ {args}, {child}Key, {child}Value, &Durin::ResolveMapBinding<{cpp}>{metadata_arguments} }}"
    elif value.kind in ("SoftObject", "WeakObject"):
        initializer = f"{factory}::Create<{cpp}>({args}, {helper}{metadata_arguments})"
    elif value.kind in ("Object", "ObjectPtr"):
        method = "ObjectPtr" if value.kind == "ObjectPtr" else "Raw"
        initializer = f"{factory}::{method}<{value.cpp_target}>({args}, {helper}{metadata_arguments})"
    elif value.kind == "BulkData":
        initializer = f"{factory}::Create<{cpp}>({args}{metadata_arguments})"
    else:
        initializer = f"{{ {args}{metadata_arguments} }}"
    if prop and prop.legacy_names:
        if initializer.startswith("{"):
            initializer = f"Durin::DurinCodeGen::{param_type}{initializer}"
        legacy_names = f"{class_info.generated_statics_name}::NewProp_{prop.name}_LegacyNames"
        initializer = (
            f"Durin::DurinCodeGen::WithLegacyNames({initializer}, {legacy_names}, "
            f"{len(prop.legacy_names)})"
        )
    if prop and prop.typed_metadata:
        if initializer.startswith("{"):
            initializer = f"Durin::DurinCodeGen::{param_type}{initializer}"
        typed_metadata = f"{class_info.generated_statics_name}::NewProp_{prop.name}_TypedMetaData"
        initializer = f"Durin::DurinCodeGen::WithTypedMetadata({initializer}, &{typed_metadata})"
    return content + (
        f"const Durin::DurinCodeGen::{param_type} "
        f"{class_info.generated_statics_name}::NewProp_{name} = {initializer};\n"
    )
