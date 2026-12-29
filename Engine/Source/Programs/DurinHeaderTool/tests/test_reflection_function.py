import pytest

from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.value_type import ValueType
from durin_header_tool.model.function_signature import FunctionSignature, decode_type, encode_type
from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
from reflection_test_support import (
    assert_rejected_by_both, declaration, export_and_reflect, parse_header as parse, probe_header, read_exports,
)


def checked_function(tmp_path, source):
    symbols, info = export_and_reflect(tmp_path, source)
    function, = info.classes[0].functions
    summary, = symbols["AActions"].Functions
    assert function.signature == summary["Signature"]
    return function


def test_digit_separators_do_not_hide_later_reflection_markers(tmp_path):
    info = parse(tmp_path, declaration("""
        int Plain = 1'000;
        void Helper() { int Local = 1'000; }
        DFUNCTION() int Run(int Value = 1'000);
        DFUNCTION() void Next();
        DPROPERTY() int32 Later;
    """) + " DENUM() enum class EAfter : int { Ready = 1 };")
    owner, = info.classes
    assert [f.name for f in owner.functions] == ["Run", "Next"]
    assert owner.functions[0].parameters[0].default_value == "1000LL"
    assert [p.name for p in owner.properties] == ["Later"]
    assert [e.short_name for e in info.enums] == ["EAfter"]


def test_private_virtual_noexcept_function_metadata(tmp_path):
    info = parse(tmp_path, declaration('private: DFUNCTION(CallInEditor, DisplayName="Do, It") virtual void Run() noexcept;'))
    function = info.classes[0].functions[0]
    assert function.is_virtual and function.call_in_editor
    assert function.display_name == "Do, It"


@pytest.mark.parametrize("method", [
    "static void Run();", "void Run() &;", "virtual void Run() = 0;",
    "void Run(...);", "template<class T> void Run();", "int Value;",
    "void operator()();", "void Run() volatile;", "void Run() = delete;",
    "consteval void Run() {}", "void Run(int);", "void Run(int = 0);",
    "void Run(int* Value);", "int& Run();", "void Run(std::string&& Value);",
    "void Run(int Values[2]);", "Mystery Run();",
])
def test_unsupported_function_declaration(tmp_path, method):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, declaration("DFUNCTION() " + method))


@pytest.mark.parametrize("other", ["void Run(int Value);", "void Run() const;"])
def test_only_one_overload_can_be_reflected(tmp_path, other):
    with pytest.raises(ValueError, match="overloads"):
        parse(tmp_path, declaration("DFUNCTION() void Run(); DFUNCTION() " + other))


def void_signature():
    return FunctionSignature(False, ValueType("Void"))


@pytest.mark.parametrize("overload", ["void Run(int);", "void Run() const;", "template<class T> void Run(T);"])
def test_one_reflected_entry_can_have_ordinary_overloads(tmp_path, overload):
    function = checked_function(tmp_path, declaration("DFUNCTION() void Run(); " + overload))
    assert function.signature == void_signature()


def test_top_level_const_return(tmp_path):
    info = parse(tmp_path, declaration("DFUNCTION() const int Run(int Value = 0);"))
    assert info.classes[0].functions[0].return_const


def test_const_reference_and_nested_default_declarations(tmp_path):
    info = parse(tmp_path, declaration(
        'DFUNCTION() auto Run(const std::string& Text = "a,b={}", int Count = Unknown(1, 2)) const -> int;'))
    assert [p.passing for p in info.classes[0].functions[0].parameters] == ["ConstReference", "Value"]


def base_symbol(virtual=True):
    return ExportedSymbolInfo(Kind="class", ShortName="ABase", Namespace="",
        QualifiedName="ABase", Header="Public/Base.h", API="FIXTURE_API",
        Functions=[{"Name": "Run", "Virtual": virtual, "Final": False, "Signature": void_signature(), "Line": 7}])


@pytest.mark.parametrize("virtual, method, diagnostic", [
    (True, "DFUNCTION() void Run() override;", "Remove DFUNCTION"),
    (False, "void Run();", "hides reflected ancestor"),
    (False, "DFUNCTION() void Run();", "hides reflected ancestor"),
])
def test_inherited_conflict_reports_both_locations(tmp_path, virtual, method, diagnostic):
    source = "DCLASS() class AActions : public ABase { GENERATED_BODY() " + method + " };"
    with pytest.raises(ValueError, match=r"AActions::Run.*ABase::Run.*Base.h:7") as error:
        parse(tmp_path, source, {"ABase": base_symbol(virtual)})
    assert diagnostic in str(error.value)


def test_export_parse_recognizes_override_without_base_semantics(tmp_path):
    info = parse(tmp_path,
        "DCLASS() class AActions : public AUnknownBase { GENERATED_BODY() DFUNCTION() void Run() override; };")
    assert info.classes[0].functions[0].is_virtual


@pytest.mark.parametrize("parameter", ["int", "int Value = Missing()"])
def test_override_ignores_parameter_name_and_default(tmp_path, parameter):
    base = base_symbol()
    base.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("Int32"), "Value"),))
    source = "DCLASS() class AActions : public ABase { GENERATED_BODY() " + f"void Run({parameter}) override; " + "};"
    assert not parse(tmp_path, source, {"ABase": base}).classes[0].functions


def test_export_chain_stops_at_missing_or_cyclic_bases():
    from durin_header_tool.model.export_info import class_chain, visible_functions

    base = base_symbol()
    base.BaseQualifiedName = "AMissing"
    assert list(class_chain(base, {})) == [base]
    child = ExportedSymbolInfo(Kind="class", ShortName="AChild", Namespace="", QualifiedName="AChild",
                               Header="Public/Child.h", API="FIXTURE_API", BaseQualifiedName="ABase")
    base.BaseQualifiedName = "AChild"
    symbols = {"ABase": base, "AChild": child}
    assert list(class_chain(child, symbols)) == [child, base]
    assert visible_functions(child, symbols) == {"Run": (base, base.Functions[0])}


def test_transitive_override_rechecks_virtual_ancestor(tmp_path):
    middle = ExportedSymbolInfo(Kind="class", ShortName="AMiddle", Namespace="",
        QualifiedName="AMiddle", Header="Public/Middle.h", API="FIXTURE_API", BaseQualifiedName="ABase")
    symbols = {"ABase": base_symbol(), "AMiddle": middle}
    source = "DCLASS() class AActions : public AMiddle { GENERATED_BODY() void Run() override; };"
    assert not parse(tmp_path, source, symbols).classes[0].functions
    symbols["ABase"].Functions[0]["Virtual"] = False
    with pytest.raises(ValueError, match="hides reflected ancestor"):
        parse(tmp_path, source, symbols)


@pytest.mark.parametrize("source", [
    "DFUNCTION() void Free();",
    "DSTRUCT() struct FActions { GENERATED_BODY() DFUNCTION() void Run(); };",
    declaration("template<class T> DFUNCTION() void Run();"),
    "class AUnreflected { DFUNCTION() void Run(); };",
])
def test_unattached_and_struct_functions_rejected(tmp_path, source):
    assert_rejected_by_both(tmp_path, source, "DFUNCTION")


def test_export_rejects_transitive_reannotation_across_modules():
    child = ExportedSymbolInfo(Kind="class", ShortName="AChild", Namespace="",
        QualifiedName="AChild", Header="Public/Child.h", API="FIXTURE_API", BaseQualifiedName="AMiddle",
        Functions=[{"Name": "Run", "Virtual": False, "Final": False, "Signature": void_signature(), "Line": 5}])
    middle = ExportedSymbolInfo(Kind="class", ShortName="AMiddle", Namespace="",
        QualifiedName="AMiddle", Header="Public/Middle.h", API="FIXTURE_API", BaseQualifiedName="ABase")
    with pytest.raises(ValueError, match=r"Child.h:5.*AChild::Run.*ABase::Run.*Base.h:7.*Remove DFUNCTION"):
        resolve_module_export_info("Fixture", {"Child": {"AChild": child}}, {"ABase": base_symbol(), "AMiddle": middle})


@pytest.mark.parametrize("method", [
    "void Run(...) override;", "void Run() volatile override;",
    "void Run() const override;", "void Run() & override;",
    "void Run() override = delete;", "template<class T> void Run();",
])
def test_unannotated_incompatible_override_uses_the_same_signature_contract(tmp_path, method):
    with pytest.raises(ValueError, match="hides reflected ancestor"):
        parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() " + method + " };",
              {"ABase": base_symbol()})


@pytest.mark.parametrize("annotation", ["", "DFUNCTION() "])
def test_cross_header_final_override_is_rejected(tmp_path, annotation):
    symbol = base_symbol()
    symbol.Functions[0]["Final"] = True
    with pytest.raises(ValueError, match=r"final reflected ancestor ABase::Run.*Base.h:7"):
        parse(tmp_path,
              "DCLASS() class AActions : public ABase { GENERATED_BODY() "
              + annotation + "void Run() override; };", {"ABase": symbol})


def test_final_function_export(tmp_path):
    with probe_header(tmp_path, declaration("DFUNCTION() virtual void Run() final;")) as header:
        summary, = read_exports("Fixture", header)["AActions"].Functions
    assert summary["Virtual"] and summary["Final"]
    assert summary["Signature"] == void_signature()


@pytest.mark.parametrize("key,value", [("Signature", "Other"), ("Final", 1), ("Virtual", 1), ("Defaults", ["7"])])
def test_export_rejects_invalid_function_fields(key, value):
    data = base_symbol().to_json()
    data["Functions"][0][key] = value
    with pytest.raises(ValueError, match="function"):
        ExportedSymbolInfo.from_json(data)


@pytest.mark.parametrize("cpp,kind", [
    ("signed int", "Int32"), ("unsigned int", "UInt32"), ("short", "Int16"),
    ("unsigned short", "UInt16"), ("signed char", "Int8"), ("unsigned char", "UInt8"),
    ("bool", "Bool"), ("Durin::int8", "Int8"), ("Durin::int16", "Int16"),
    ("Durin::int32", "Int32"), ("Durin::int64", "Int64"),
    ("Durin::uint8", "UInt8"), ("Durin::uint16", "UInt16"),
    ("Durin::uint32", "UInt32"), ("Durin::uint64", "UInt64"),
    ("float", "Float"), ("double", "Double"), ("std::string", "String"),
    ("Durin::FName", "Name"), ("Durin::FGuid", "Guid"),
])
def test_supported_value_parameter_and_return(tmp_path, cpp, kind):
    function = checked_function(tmp_path, declaration(f"DFUNCTION() {cpp} Echo({cpp} Value);"))
    value = ValueType(kind)
    assert function.signature == FunctionSignature(False, value, ((value, "Value"),))


def test_const_input_output_and_string_return(tmp_path):
    info = parse(tmp_path, declaration(
        "DFUNCTION() auto Combine(int Value, const std::string& Prefix, std::string& Output) const -> std::string;"))
    function = info.classes[0].functions[0]
    assert function.is_const and function.return_type.kind == "String"
    assert [p.passing for p in function.parameters] == ["Value", "ConstReference", "Reference"]


def test_parameterized_override_uses_exported_signature(tmp_path):
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(True, ValueType("String"), ((ValueType("Int32"), "Reference"),))
    info = parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() "
                 "std::string Run(int& Renamed) const override; };", {"ABase": symbol})
    assert not info.classes[0].functions
    with pytest.raises(ValueError, match="hides reflected ancestor"):
        parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() "
              "std::string Run(int Renamed) const override; };", {"ABase": symbol})


def test_override_cannot_drop_const_on_reference(tmp_path):
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("String"), "ConstReference"),))
    source = "DCLASS() class AActions : public ABase { GENERATED_BODY() void Run(std::string& Value) override; };"
    with pytest.raises(ValueError, match="hides reflected ancestor"):
        parse(tmp_path, source, {"ABase": symbol})


@pytest.mark.parametrize("cpp, expected", [
    ("AActions*", ValueType("Object", "AActions")),
    ("Durin::TObjectPtr<AActions>", ValueType("ObjectPtr", "AActions")),
    ("FPayload", ValueType("Struct", "FPayload")),
    ("std::vector<AActions*>", ValueType("Array", arguments=(ValueType("Object", "AActions"),))),
    ("std::vector<TObjectPtr<AActions>>", ValueType("Array", arguments=(ValueType("ObjectPtr", "AActions"),))),
    ("std::unordered_map<std::string, std::vector<FPayload>>", ValueType("Map", arguments=(
        ValueType("String"), ValueType("Array", arguments=(ValueType("Struct", "FPayload"),)),
    ))),
    ("EMode", ValueType("Enum", "EMode")),
    ("Durin::TSoftObjectPtr<AActions>", ValueType("SoftObject", "AActions")),
    ("Durin::TWeakObjectPtr<AActions>", ValueType("WeakObject", "AActions")),
])
def test_composite_parameter_and_return_types(tmp_path, cpp, expected):
    types = "DSTRUCT() struct FPayload { GENERATED_BODY() }; DENUM() enum class EMode : unsigned char { Zero }; "
    method = f"DFUNCTION() {cpp} Echo({cpp} const& Input, {cpp}& Output);"
    function = checked_function(tmp_path, types + declaration(method))
    assert function.signature == FunctionSignature(False, expected, (
        (expected, "ConstReference"), (expected, "Reference"),
    ))


@pytest.mark.parametrize("value", [
    "std::unordered_map<std::string, int, Hash>", "const AActions*", "AActions**",
    "Durin::FSoftObjectPtr", "Durin::FWeakObjectPtr",
    "Durin::TSoftObjectPtr<const AActions>", "Durin::TWeakObjectPtr<AActions*>",
    "Durin::TSoftObjectPtr<int>", "Durin::TWeakObjectPtr<FPayload>",
    "std::unordered_map<Durin::TSoftObjectPtr<AActions>, int>",
    "std::unordered_map<Durin::TWeakObjectPtr<AActions>, int>",
    "std::unordered_map<FPayload, int>",
])
def test_unsupported_function_parameter_type(tmp_path, value):
    source = "DSTRUCT() struct FPayload { GENERATED_BODY() }; "
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, source + declaration(f"DFUNCTION() void Run({value} Value);"))


@pytest.mark.parametrize("value", [
    "std::vector<bool>", "std::vector<int, Allocator>", "std::unordered_map<AActions*, int>",
    "std::vector<int,>", "std::unordered_map<int, std::vector<int, >>", "std::vector<const AActions*>",
    "std::vector<std::vector<std::vector<std::vector<std::vector<int>>>>>",
])
def test_invalid_function_templates_fail_in_both_phases(tmp_path, value):
    source = declaration(f"DFUNCTION() void Run({value} Value);")
    assert_rejected_by_both(tmp_path, source, "unsupported native")


@pytest.mark.parametrize("plain", ["struct FPlain {};", "enum class FPlain : int { One = 1 };"])
def test_function_requires_reflected_type(tmp_path, plain):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, plain + declaration("DFUNCTION() FPlain Run(FPlain Value);"))


def test_four_container_levels_allow_object_wrapper_leaf(tmp_path):
    value = "Durin::TObjectPtr<AActions>"
    for _ in range(4):
        value = f"std::vector<{value}>"
    function = checked_function(tmp_path, declaration(f"DFUNCTION() auto Run() const -> {value};"))
    leaf = function.return_type
    for _ in range(4):
        assert leaf.kind == "Array"
        leaf, = leaf.arguments
    assert leaf == ValueType("ObjectPtr", "AActions")


@pytest.mark.parametrize("result, argument", [
    ("std::vector<FPayload>", "FPayload"),
    ("EMode", "EMode"),
    ("Durin::TSoftObjectPtr<AActions>", "Durin::TSoftObjectPtr<AActions>"),
    ("Durin::TWeakObjectPtr<AActions>", "Durin::TWeakObjectPtr<AActions>"),
])
def test_cross_header_override_uses_resolved_signature(tmp_path, result, argument):
    payload = ExportedSymbolInfo("struct", "FPayload", "Sample", "Sample::FPayload", "Payload.h", "FIXTURE_API")
    mode = ExportedSymbolInfo("enum", "EMode", "Sample", "Sample::EMode", "Mode.h", "FIXTURE_API",
                              IsScoped=True, UnderlyingType="unsigned char")
    symbols = {s.QualifiedName: s for s in (payload, mode)}
    method = f"{result} Run(const {argument}& Input)"
    source = "namespace Sample { " + declaration(f"DFUNCTION() virtual {method};") + " }"
    with probe_header(tmp_path, source, "Public/Base.h") as header:
        raw = {header: read_exports("Fixture", header)}
    exported = resolve_module_export_info("Fixture", raw, symbols)
    base = exported.Symbols["Sample::AActions"]
    symbols[base.QualifiedName] = ExportedSymbolInfo.from_json(base.to_json())
    derived = "namespace Sample { DCLASS() class ADerived : public AActions { GENERATED_BODY() "
    info = parse(tmp_path, derived + method + " override; }; }", symbols)
    assert not info.classes[0].functions
    if argument in ("FPayload", "EMode"):
        with pytest.raises(ValueError, match="DFUNCTION"):
            resolve_module_export_info("Fixture", raw, {})


@pytest.mark.parametrize("value", [
    {"Kind": "Array", "Inner": "Void"}, {"Kind": "Object", "Name": "Bad*"},
    {"Kind": "Map", "Key": {"Kind": "Object", "Name": "A"}, "Value": "Int32"},
    {"Kind": "Struct", "Name": "Payload", "Extra": True},
])
def test_export_rejects_invalid_recursive_function_schema(value):
    data = base_symbol().to_json()
    data["Functions"][0]["Signature"]["Return"] = value
    with pytest.raises(ValueError, match="function"):
        ExportedSymbolInfo.from_json(data)


@pytest.mark.parametrize("wrapper, kind", [("TSoftObjectPtr", "SoftObject"), ("TWeakObjectPtr", "WeakObject")])
def test_nonowning_references_nested_under_enum_map_key(tmp_path, wrapper, kind):
    source = "DENUM() enum class EMode : int { Negative = -2 }; "
    cpp = f"std::unordered_map<EMode, std::vector<Durin::{wrapper}<AActions>>>"
    function = checked_function(tmp_path, source + declaration(f"DFUNCTION() {cpp} Run(const {cpp}& Input);"))
    key, values = function.return_type.arguments
    assert key == ValueType("Enum", "EMode")
    assert values.arguments == (ValueType(kind, "AActions"),)


@pytest.mark.parametrize("cpp, expression, expected", [
    ("bool", "false", "false"), ("int8", "-128", "-128LL"),
    ("int8", "128", None), ("uint8", "-1", None), ("int32", "-1U", None),
    ("int64", "-0xffffffff", None), ("int64", "-0xffffffffL", None),
    ("int64", "-0xffffffffLL", "-4294967295LL"),
    ("int64", "-9223372036854775807LL", "-9223372036854775807LL"),
    ("uint64", "18446744073709551615ULL", "18446744073709551615ULL"),
    ("uint64", "18446744073709551616ULL", None), ("int", "0xff", "255LL"),
    ("float", "1.25f", "1.25f"), ("double", "-2.5", "-2.5"),
    ("float", "1e100", None), ("double", "1e999", None),
    ("std::string", '"a\\n" "b"', '"a\\n" "b"'),
    ("std::string", 'MakeString("x")', None),
    ("std::vector<int>", "{1, 2}", None), ("Durin::FName", 'Durin::FName("x")', None),
    ("int", "([] { return 3; })()", None), ("int", "int{4}", None),
    ("int", "FromStrippedInclude", None), ("int", "Factory<int, int>(1, 2)", None),
    ("int&", "NativeGlobal", None), ("AActions*", "nullptr", "nullptr"),
    ("AActions*", "GetObject()", None),
])
def test_reflected_default_literal_subset(tmp_path, cpp, expression, expected):
    info = parse(tmp_path, declaration(f"DFUNCTION() void Run({cpp} Value = {expression});"))
    parameter = info.classes[0].functions[0].parameters[0]
    assert parameter.default_expression is not None
    assert parameter.default_value == expected


def test_enum_default_uses_exact_reflected_type(tmp_path):
    source = "DENUM() enum class EMode : uint8 { Ready = 7 }; "
    info = parse(tmp_path, source + declaration("DFUNCTION() void Run(EMode Value = EMode::Ready);"))
    assert info.classes[0].functions[0].parameters[0].default_value == "::EMode::Ready"


def test_external_enum_default_resolves_qualified_name(tmp_path):
    source = """
        namespace Sample {
        enum class EMode : uint8;
        DCLASS() class AActions { GENERATED_BODY()
            DFUNCTION() void Run(const std::string& Tag = "a,b", EMode Mode = EMode::Ready);
        };
        }
    """
    mode = ExportedSymbolInfo("enum", "EMode", "Sample", "Sample::EMode", "Mode.h", "FIXTURE_API",
                              IsScoped=True, UnderlyingType="uint8")
    info = parse(tmp_path, source, {mode.QualifiedName: mode})
    params = info.classes[0].functions[0].parameters
    assert [p.default_value for p in params] == ['"a,b"', "::Sample::EMode::Ready"]


def test_unresolved_named_types_cannot_escape_export_resolution():
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(False, decode_type({
        "Kind": "Map", "Key": {"Kind": "Named", "Name": "EMode"}, "Value": "Int32"}))
    with pytest.raises(ValueError, match="function"):
        ExportedSymbolInfo.from_json(symbol.to_json())
    with pytest.raises(ValueError, match="Unresolved"):
        symbol.Functions[0]["Signature"].result.cpp()


@pytest.mark.parametrize("kind", ["struct", "enum"])
def test_export_resolves_named_map_keys_before_validation(kind):
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(False, decode_type({
        "Kind": "Map", "Key": {"Kind": "Named", "Name": "KeyType"}, "Value": "Int32"}))
    key = ExportedSymbolInfo(Kind=kind, ShortName="KeyType", Namespace="", QualifiedName="KeyType", Header="Public/Key.h", API="FIXTURE_API")
    if kind == "struct":
        with pytest.raises(ValueError, match="DFUNCTION"):
            resolve_module_export_info("Fixture", {"Public/Base.h": {symbol.QualifiedName: symbol}}, {"KeyType": key})
    else:
        exported = resolve_module_export_info("Fixture", {"Public/Base.h": {symbol.QualifiedName: symbol}}, {"KeyType": key})
        result = encode_type(exported.Symbols[symbol.QualifiedName].Functions[0]["Signature"].result)
        assert result["Key"] == {"Kind": "Enum", "Name": "KeyType"}


@pytest.mark.parametrize("cpp", [
    "int32", "std::string", "FData", "AActions*", "Durin::TObjectPtr<AActions>",
    "std::unordered_map<std::string, std::vector<FData>>",
    "std::vector<Durin::TSoftObjectPtr<AActions>>", "std::vector<::AActions*>",
])
def test_field_and_function_share_value_identity(tmp_path, cpp):
    symbols = {}
    for kind, name in (("class", "AActions"), ("class", "Sample::AActions"), ("struct", "Sample::FData")):
        namespace, _, short = name.rpartition("::")
        symbols[name] = ExportedSymbolInfo(Kind=kind, ShortName=short, Namespace=namespace,
            QualifiedName=name, Header="Public/Types.h", API="FIXTURE_API")
    info = parse(tmp_path, "namespace Sample { DCLASS() class AOwner { GENERATED_BODY() "
                 f"DPROPERTY() {cpp} Value; DFUNCTION() {cpp} Echo({cpp} Input); " + "}; }", symbols)
    function = info.classes[0].functions[0]
    field = info.classes[0].properties[0].value_type
    assert field == function.return_type == function.parameters[0].value_type
    if cpp == "std::vector<::AActions*>":
        assert field.arguments[0].target == "AActions"


@pytest.mark.parametrize(("members", "expected"), [
    ("", (False, False, False)),
    ("DEdMode() = default; virtual ~DEdMode() = default;", (True, False, True)),
    ("explicit DEdMode(const Durin::FObjectInitializer&);", (False, True, False)),
    ("FIXTURE_API explicit DEdMode(const FObjectInitializer& Init = FObjectInitializer::Get());",
     (False, True, False)),
    ("DEdMode(const FObjectInitializer& Init, FEditorModeInfo Info) : Super(Init) {}",
     (False, False, False)),
    ("DEdMode(const FObjectInitializer& Init, int Flags = 0);", (False, False, False)),
    ("DEdMode(const FObjectInitializerExtra& Init);", (False, False, False)),
    ("void Test() { DEdMode(); } struct Nested { ~Nested(); };", (False, False, False)),
])
def test_direct_special_member_decisions(tmp_path, members, expected):
    info = parse(tmp_path, "DCLASS() class DEdMode { GENERATED_BODY() public: " + members + " };")
    owner, = info.classes
    assert (owner.has_default_constructor, owner.has_object_initializer_constructor,
            owner.has_destructor) == expected


def test_abstract_class_and_method_qualifiers(tmp_path):
    info = parse(tmp_path, """
        DCLASS(Abstract) class AActions {
            GENERATED_BODY()
            DFUNCTION(ScriptCallable, ScriptName="Read")
            virtual auto Run(int Count = -2) const noexcept -> int final;
        };
    """)
    owner, = info.classes
    assert owner.is_abstract
    method, = owner.functions
    assert method.is_virtual and method.is_const and method.is_final
    assert method.script == {"ScriptCallable": True, "ScriptName": "Read"}
    assert method.parameters[0].default_value == "-2LL"


@pytest.mark.parametrize("method", [
    "void Run();", "void Run() final;", "void Run() override;", "void Run() { Other(); }",
    "void Unrelated() { Run(42); }", "int Count = Run(3);", "struct Inner { int Run; };",
])
def test_implicit_and_explicit_overrides_share_the_inherited_slot(tmp_path, method):
    source = "DCLASS() class AActions : public ABase { GENERATED_BODY() " + method + " };"
    assert not parse(tmp_path, source, {"ABase": base_symbol()}).classes[0].functions


@pytest.mark.parametrize("member", ["int Run;", "static void Run();", "void Run(int);", "int Run();"])
def test_same_header_hiding_is_diagnosed_without_external_exports(tmp_path, member):
    source = """namespace Test {
        DCLASS() class ABase { GENERATED_BODY() DFUNCTION() virtual void Run(); };
        DCLASS() class AActions : public ABase { GENERATED_BODY() """ + member + " }; }"
    with pytest.raises(ValueError, match=r"AActions::Run hides reflected ancestor Test::ABase::Run"):
        parse(tmp_path, source)


def test_multiline_function_preserves_source_line_and_defaults(tmp_path):
    info = parse(tmp_path, """DCLASS() class AActions {
        GENERATED_BODY()
        DFUNCTION() /* first
          second */ int Run(int Count = -1, double Scale = 1e-2, std::string Label = "a,b");
    };""")
    method, = info.classes[0].functions
    assert method.source_line == 4
    assert [p.default_value for p in method.parameters] == ["-1LL", "1e-2", '"a,b"']
