from durin_header_tool.writers.reflection_script_writer import script_record
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedEnumInfo,
    ReflectedHeaderInfo,
    ReflectedStructInfo,
)
from durin_header_tool.writers.reflection_function_writer import function_declarations, function_record
from durin_header_tool.writers.reflection_header_writer import generate_header_content
from durin_header_tool.writers.reflection_property_writer import _property_decls, _property_definitions
from durin_header_tool.writers.reflection_writer_common import (
    _base_name_for_macro, _bool_literal, _constructor_mode, _cpp_string_literal, _line, _wrap_in_namespace,
)


ExportedSymbols = dict[str, ExportedSymbolInfo]


def generate_cpp_content(header: ReflectedHeaderInfo, symbols: ExportedSymbols) -> str:
    builder: list[str] = [
        "// Generated code exported from DurinHeaderTool.\n\n",
        '#include "DObject/GeneratedCppIncludes.h"\n',
        f'#include "{header.include_path}"\n\n',
    ]
    # All reflected types in a module share its compiled-in C++ package.
    package_path = f"/Cpp/{header.module_name}"

    builder.append(_referenced_declarations(header, symbols))
    for enum_info in header.enums:
        builder.append(_wrap_in_namespace(
            _enum_definitions(enum_info, package_path), enum_info.namespace_path
        ))

    for struct_info in header.structs:
        builder.append(_wrap_in_namespace(
            _struct_definitions(struct_info, symbols, package_path), struct_info.namespace_path
        ))

    for class_info in header.classes:
        builder.append(_wrap_in_namespace(
            _class_definitions(class_info, symbols, package_path), class_info.namespace_path
        ))

    builder.append(_compiled_in_registration(header))
    return "".join(builder)


def _append_line(builder: list[str], content: str = "", indent: int = 0) -> None:
    builder.append(_line(content, indent))


def _append_lines(builder: list[str], *lines: tuple[str, int]) -> None:
    for content, indent in lines:
        _append_line(builder, content, indent)


def _referenced_declarations(header: ReflectedHeaderInfo, symbols: ExportedSymbols) -> str:
    # Namespace and helper name determine both uniqueness and output order.
    declarations: dict[tuple, dict[str, str]] = {}
    return_types = {"class": "DClass", "enum": "DEnum", "struct": "DStruct"}

    def reference(qualified_name: str) -> None:
        symbol = symbols.get(qualified_name)
        if symbol:
            helper = symbol.generated_symbol
            declarations.setdefault(symbol.NamespacePath, {})[helper.helper_reference] = (
                f"{symbol.API} Durin::{return_types[symbol.Kind]}* {helper.local_helper_name}();\n"
            )

    for cls in header.classes:
        if cls.base_qualified_name and cls.base_qualified_name != cls.qualified_name:
            reference(cls.base_qualified_name)
    for record in (*header.classes, *header.structs):
        for prop in record.properties:
            for node in prop.value_type.walk():
                if node.target:
                    reference(node.target)

    builder = []
    for path, group in sorted(declarations.items()):
        builder.append(_wrap_in_namespace("".join(group[key] for key in sorted(group)), path))
    return "".join(builder) + "\n" if builder else ""


def _legacy_names(builder: list[str], info: ReflectedClassInfo | ReflectedStructInfo | ReflectedEnumInfo) -> str:
    if not info.legacy_names:
        return "nullptr"
    table = f"{info.generated_statics_name}::LegacyNames"
    builder.append(f"const char* const {table}[] = {{\n")
    for name in info.legacy_names:
        _append_line(builder, f"{_cpp_string_literal(name)},", 1)
    builder.append("};\n\n")
    return table


def _property_declarations(builder: list[str], record: ReflectedClassInfo | ReflectedStructInfo) -> None:
    for prop in record.properties:
        if prop.array_dim is None:
            member = f"::{record.qualified_name}::{prop.name}"
            _append_line(builder, f"static constexpr ::uint16 ArrayDim_{prop.name}{{std::extent_v<decltype({member})>}};", 1)
            _append_line(builder, f"static_assert(ArrayDim_{prop.name} > 0);", 1)
        builder.extend(_property_decls(prop))
    if record.properties:
        _append_line(builder, "static const Durin::DurinCodeGen::FPropertyParamsBase* const PropertyParams[];", 1)


def _property_table(
    builder: list[str], record: ReflectedClassInfo | ReflectedStructInfo, symbols: ExportedSymbols,
) -> str:
    if not record.properties:
        return "nullptr"
    statics = record.generated_statics_name
    for prop in record.properties:
        builder.append(_property_definitions(record, prop, symbols))
    builder.append(f"const Durin::DurinCodeGen::FPropertyParamsBase* const {statics}::PropertyParams[] = {{\n")
    for prop in record.properties:
        _append_line(builder, f"&{statics}::NewProp_{prop.name},", 1)
    builder.append("};\n\n")
    return f"{statics}::PropertyParams"


def _enum_definitions(enum_info: ReflectedEnumInfo, package_path: str) -> str:
    builder: list[str] = []
    generated_statics_name = enum_info.generated_statics_name
    values_name = "EnumValues"
    values_ref = f"{generated_statics_name}::{values_name}" if enum_info.values else "nullptr"
    builder.append(f"Durin::FEnumRegistrationInfo {enum_info.registration_info_name};\n\n")
    builder.append(f"struct {generated_statics_name}\n")
    builder.append("{\n")
    if enum_info.values:
        _append_line(builder, f"static const Durin::DurinCodeGen::FEnumValueParams {values_name}[];", 1)
    if enum_info.legacy_names:
        _append_line(builder, "static const char* const LegacyNames[];", 1)
    _append_line(builder, "static const Durin::DurinCodeGen::FEnumParams EnumParams;", 1)
    builder.append("};\n\n")

    if enum_info.values:
        builder.append(f"const Durin::DurinCodeGen::FEnumValueParams {generated_statics_name}::{values_name}[] = {{\n")
        for value_info in enum_info.values:
            display_name = _cpp_string_literal(value_info.display_name) if value_info.display_name else "nullptr"
            _append_line(
                builder,
                f"{{ {_cpp_string_literal(value_info.name)}, static_cast<::uint64>(::{enum_info.qualified_name}::{value_info.name}), {display_name}" + (f", {script_record(value_info)}" if value_info.script else "") + " },",
                1,
            )
        builder.append("};\n\n")

    legacy_names = _legacy_names(builder, enum_info)

    _append_lines(
        builder,
        (f"const Durin::DurinCodeGen::FEnumParams {generated_statics_name}::EnumParams = {{", 0),
        (f"{enum_info.generated_helper_no_register_name},", 1),
        (f"\"{enum_info.qualified_name}\",", 1),
        (f"\"{enum_info.short_name}\",", 1),
        (f"{_cpp_string_literal(enum_info.display_name) if enum_info.display_name else 'nullptr'},", 1),
        (f"{_bool_literal(enum_info.is_scoped)},", 1),
        (f"Durin::DurinCodeGen::NativeEnumUnderlyingType<{enum_info.qualified_name}>(),", 1),
        (f"static_cast<::uint16>(sizeof({enum_info.qualified_name})),", 1),
        (f"{values_ref},", 1),
        (f"{len(enum_info.values)},", 1),
        (f"{legacy_names},", 1),
        (str(len(enum_info.legacy_names)) + ",", 1),
        (script_record(enum_info, package_path.removeprefix("/Cpp/")), 1),
        ("};", 0),
        ("", 0),
    )

    _append_lines(
        builder,
        (f"Durin::DEnum* {enum_info.generated_helper_no_register_name}()", 0),
        ("{", 0),
        (f"Durin::DEnum*& Singleton = {enum_info.registration_info_name}.InnerSingleton;", 1),
        ("if (!Singleton)", 1),
        ("{", 1),
        ("std::vector<Durin::FEnumValue> Values;", 2),
        (f"Values.reserve({generated_statics_name}::EnumParams.NumValues);", 2),
        (f"for (size_t Index = 0; Index < {generated_statics_name}::EnumParams.NumValues; ++Index)", 2),
        ("{", 2),
        (f"const Durin::DurinCodeGen::FEnumValueParams& ValueParams = {generated_statics_name}::EnumParams.Values[Index];", 3),
        ("Values.push_back({ Durin::FName(ValueParams.NameUTF8), ValueParams.Value, ValueParams.DisplayName ? ValueParams.DisplayName : \"\", ValueParams.ScriptExposure });", 3),
        ("}", 2),
        ("Singleton = new Durin::DEnum(", 2),
        ("Durin::EC_StaticConstructor,", 3),
        (f"Durin::FName(\"{enum_info.short_name}\"),", 3),
        (f"Durin::FName(\"{enum_info.qualified_name}\"),", 3),
        (f"Durin::FName(\"{enum_info.short_name}\"),", 3),
        (f"{generated_statics_name}::EnumParams.DisplayName ? {generated_statics_name}::EnumParams.DisplayName : \"\",", 3),
        (f"{generated_statics_name}::EnumParams.bIsScoped,", 3),
        (f"{generated_statics_name}::EnumParams.UnderlyingType,", 3),
        (f"{generated_statics_name}::EnumParams.UnderlyingSize,", 3),
        ("std::move(Values),", 3),
        ("Durin::EObjectFlags::NoFlags", 3),
        (");", 2),
        (f"Singleton->Register(Durin::DEnum::StaticClass, \"{package_path}\", \"{enum_info.qualified_name}\");", 2),
        ("}", 1),
        ("return Singleton;", 1),
        ("}", 0),
        ("", 0),
        (f"Durin::DEnum* {enum_info.generated_helper_name}()", 0),
        ("{", 0),
        (f"Durin::DEnum*& Singleton = {enum_info.registration_info_name}.OuterSingleton;", 1),
        ("if (!Singleton)", 1),
        ("{", 1),
        (f"Singleton = Durin::DurinCodeGen::ConstructDEnum({generated_statics_name}::EnumParams);", 2),
        ("}", 1),
        ("return Singleton;", 1),
        ("}", 0),
        ("", 0),
    )
    builder.append(f"static Durin::DurinCodeGen::FNativeEnumRegistration NativeEnum_{generated_statics_name}("
                   f"typeid({enum_info.qualified_name}), &{enum_info.generated_helper_name});\n\n")
    return "".join(builder)


def _struct_definitions(struct_info: ReflectedStructInfo, symbols: ExportedSymbols, package_path: str) -> str:
    builder: list[str] = []
    statics = struct_info.generated_statics_name
    builder.append(f"struct {statics}\n{{\n")
    builder.append("\tstatic const Durin::DurinCodeGen::FStructParams StructParams;\n")
    if struct_info.legacy_names:
        builder.append("\tstatic const char* const LegacyNames[];\n")
    _property_declarations(builder, struct_info)
    builder.append("};\n\n")
    prop_ref = _property_table(builder, struct_info, symbols)
    legacy_names = _legacy_names(builder, struct_info)
    builder.append(
        f"const Durin::DurinCodeGen::FStructParams {statics}::StructParams = {{ "
        f"{struct_info.generated_helper_no_register_name}, \"{struct_info.qualified_name}\", \"{struct_info.short_name}\", "
        f"sizeof({struct_info.qualified_name}), alignof({struct_info.qualified_name}), {prop_ref}, {len(struct_info.properties)}, "
        f"&Durin::GetDStructOps<{struct_info.qualified_name}>(), {legacy_names}, {len(struct_info.legacy_names)}, {script_record(struct_info, package_path.removeprefix('/Cpp/'))} }};\n\n"
    )
    builder.append(
        f"Durin::DStruct* {struct_info.generated_helper_no_register_name}()\n{{\n"
        f"\tstatic Durin::DStruct* Singleton = nullptr;\n"
        f"\tif (!Singleton)\n\t{{\n"
        f"\t\tSingleton = new Durin::DStruct(Durin::EC_StaticConstructor, Durin::FName(\"{struct_info.qualified_name}\"), Durin::FName(\"{struct_info.short_name}\"), sizeof({struct_info.qualified_name}), alignof({struct_info.qualified_name}), Durin::EObjectFlags::Intrinsic);\n"
        f"\t\tSingleton->Register(Durin::DStruct::StaticClass, \"{package_path}\", \"{struct_info.qualified_name}\");\n"
        f"\t}}\n\treturn Singleton;\n}}\n\n"
        f"Durin::DStruct* {struct_info.generated_helper_name}()\n{{\n"
        f"\tstatic Durin::DStruct* Singleton = nullptr;\n"
        f"\tif (!Singleton) Singleton = Durin::DurinCodeGen::ConstructDStruct({statics}::StructParams);\n"
        f"\treturn Singleton;\n}}\n\n"
    )
    return "".join(builder)


def _class_definitions(class_info: ReflectedClassInfo, symbols: ExportedSymbols, package_path: str) -> str:
    builder: list[str] = []
    generated_statics_name = class_info.generated_statics_name
    constructor_mode = _constructor_mode(class_info)
    class_flags = []
    if class_info.is_abstract:
        class_flags.append("Durin::EClassFlags::Abstract")
    if class_info.no_class_default_object:
        class_flags.append("Durin::EClassFlags::NoClassDefaultObject")
    class_flags_expression = " | ".join(class_flags) if class_flags else "Durin::EClassFlags::None"
    builder.append(f"Durin::FClassRegistrationInfo {class_info.registration_info_name};\n\n")

    _append_lines(
        builder,
        (f"Durin::DClass* {class_info.short_name}::GetPrivateStaticClass()", 0),
        ("{", 0),
        (f"if (!{class_info.registration_info_name}.InnerSingleton)", 1),
        ("{", 1),
        ("Durin::GetPrivateStaticClassBody(", 2),
        (f"\"{package_path}\",", 3),
        (f"\"{class_info.qualified_name}\",", 3),
        (f"{class_info.registration_info_name}.InnerSingleton,", 3),
        ("nullptr,", 3),
        (f"sizeof({class_info.qualified_name}),", 3),
        (f"alignof({class_info.qualified_name}),", 3),
        (f"{class_flags_expression},", 3),
        (
            "nullptr," if class_info.is_abstract
            else f"(Durin::DClass::ClassConstructorType)Durin::InternalConstructor<{class_info.qualified_name}>,",
            3,
        ),
        (f"&{_base_name_for_macro(class_info)}::StaticClass", 3),
        (");", 2),
        ("}", 1),
        (f"return {class_info.registration_info_name}.InnerSingleton;", 1),
        ("}", 0),
        ("", 0),
    )

    _append_lines(
        builder,
        (f"Durin::DClass* {class_info.generated_helper_no_register_name}()", 0),
        ("{", 0),
        (f"return {class_info.short_name}::GetPrivateStaticClass();", 1),
        ("}", 0),
        ("", 0),
    )

    builder.append(f"struct {generated_statics_name}\n")
    builder.append("{\n")
    _append_line(builder, "static const Durin::DurinCodeGen::FClassParams ClassParams;", 1)
    if class_info.legacy_names:
        _append_line(builder, "static const char* const LegacyNames[];", 1)
    if class_info.functions:
        _append_line(builder, "static const Durin::DurinCodeGen::FFunctionParams Functions[];", 1)
        for function in class_info.functions:
            builder.append(function_declarations(function, class_info.qualified_name))
    _property_declarations(builder, class_info)
    builder.append("};\n\n")
    property_params = _property_table(builder, class_info, symbols)

    if class_info.functions:
        builder.append(f"const Durin::DurinCodeGen::FFunctionParams {generated_statics_name}::Functions[] = {{\n")
        for function in class_info.functions:
            _append_line(builder, function_record(function, generated_statics_name), 1)
        builder.append("};\n\n")
    property_count = len(class_info.properties)
    display_name = _cpp_string_literal(class_info.display_name) if class_info.display_name else "nullptr"
    default_object_name = _cpp_string_literal(class_info.default_object_name) if class_info.default_object_name else "nullptr"
    legacy_names = _legacy_names(builder, class_info)
    _append_lines(
        builder,
        (f"const Durin::DurinCodeGen::FClassParams {generated_statics_name}::ClassParams = {{", 0),
        (f"{class_info.generated_helper_no_register_name},", 1),
        (f"\"{class_info.qualified_name}\",", 1),
        (f"\"{class_info.short_name}\",", 1),
        (f"{property_params},", 1),
        (f"{property_count},", 1),
        (f"{display_name},", 1),
        (f"{default_object_name},", 1),
        (f"{legacy_names},", 1),
        (f"{len(class_info.legacy_names)},", 1),
        (f"{generated_statics_name}::Functions," if class_info.functions else "nullptr,", 1),
        (str(len(class_info.functions)) + ",", 1),
        (f"&{class_info.qualified_name}::AppendToClassSchema,", 1),
        (script_record(class_info, package_path.removeprefix("/Cpp/")), 1),
        ("};", 0),
        ("", 0),
    )

    _append_lines(
        builder,
        (f"Durin::DClass* {class_info.generated_helper_name}()", 0),
        ("{", 0),
        (f"Durin::DClass*& Singleton = {class_info.registration_info_name}.OuterSingleton;", 1),
        ("if (!Singleton)", 1),
        ("{", 1),
        (f"Singleton = Durin::DurinCodeGen::ConstructDClass({generated_statics_name}::ClassParams);", 2),
        ("}", 1),
        ("return Singleton;", 1),
        ("}", 0),
        ("", 0),
    )

    if not class_info.is_abstract and constructor_mode == "object_initializer" and not class_info.has_object_initializer_constructor:
        builder.append(f"{class_info.short_name}::{class_info.short_name}(const Durin::FObjectInitializer& ObjectInitializer) : Super(ObjectInitializer) {{}}\n\n")
    return "".join(builder)


def _compiled_in_registration(header: ReflectedHeaderInfo) -> str:
    if not header.classes and not header.enums:
        return ""
    builder: list[str] = []
    builder.append("namespace\n{\n")
    defer_statics = f"Z_CompiledInDeferFile_{header.file_id}_Statics"
    _append_lines(
        builder,
        (f"struct {defer_statics}", 0),
        ("{", 0),
    )
    if header.classes:
        _append_line(builder, "static constexpr Durin::FClassRegisterCompiledInInfo ClassInfo[] = {", 1)
        for class_info in header.classes:
            _append_line(
                builder,
                f"{{ {class_info.generated_helper_reference}, {class_info.qualified_name}::StaticClass, "
                f"\"{class_info.qualified_name}\", &{class_info.registration_info_reference} }},",
                2,
            )
        _append_line(builder, "};", 1)
    if header.enums:
        _append_line(builder, "static constexpr Durin::FEnumRegisterCompiledInInfo EnumInfo[] = {", 1)
        for enum_info in header.enums:
            _append_line(
                builder,
                f"{{ {enum_info.generated_helper_reference}, {enum_info.generated_helper_no_register_reference}, "
                f"\"{enum_info.qualified_name}\", &{enum_info.registration_info_reference} }},",
                2,
            )
        _append_line(builder, "};", 1)
    _append_lines(
        builder,
        ("};", 0),
        ("", 0),
    )
    for kind, suffix, count in (("Class", "Classes", len(header.classes)), ("Enum", "Enums", len(header.enums))):
        if count:
            _append_lines(
                builder,
                (f"static Durin::FRegisterCompiledInInfo Z_CompiledInDeferFile_{header.file_id}_{suffix}(", 0),
                (f"{defer_statics}::{kind}Info,", 1),
                (str(count), 1),
                (");", 0),
            )
    builder.append("}\n")
    return "".join(builder)
