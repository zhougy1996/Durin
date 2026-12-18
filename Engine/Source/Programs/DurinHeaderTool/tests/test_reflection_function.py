from pathlib import Path
from unittest import mock
import sys

import pytest

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT))
from durin_header_tool import config as configs
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.value_type import ValueType
from durin_header_tool.model.function_signature import FunctionSignature, decode_type, encode_type
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.writers.reflection_header_writer import generate_header_content
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content
from reflection_snapshots import resolved_symbol_dependencies_for_header


def parse(tmp_path, body, symbols=None):
    header = tmp_path / "Public/Functions.h"
    header.parent.mkdir(exist_ok=True)
    header.write_text(body, encoding="utf-8")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path,
                               reflect_headers=["Public/Functions.h"])
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        return parse_reflection_header("Fixture", "Public/Functions.h", symbols)


def declaration(method):
    return "DCLASS() class AActions { GENERATED_BODY() " + method + " };"


@pytest.mark.parametrize("numeric_declaration", [
    "int Plain = 1'000;",
    "void Helper() { int Local = 1'000; }",
    "DFUNCTION() int Run(int Value = 1'000);",
])
def test_digit_separators_do_not_hide_later_reflection_markers(tmp_path, numeric_declaration):
    source = '''
    DCLASS()
    class AActions {
        GENERATED_BODY()
        ''' + numeric_declaration + '''
        DFUNCTION() void Next();
        DPROPERTY()
        int32 Later;
    };
    DENUM() enum class EAfter : int { Ready DMETA(DisplayName = "Ready") = 1 };
    DSTRUCT()
    struct FAfter {
        GENERATED_BODY()
        DPROPERTY()
        int32 Value;
    };
    DCLASS()
    class AAfter {
        GENERATED_BODY()
        DFUNCTION() void Last();
    };
    '''
    info = parse(tmp_path, source)
    assert [c.short_name for c in info.classes] == ["AActions", "AAfter"]
    first = info.classes[0]
    assert [f.name for f in first.functions] == (["Run", "Next"] if "DFUNCTION" in numeric_declaration else ["Next"])
    assert [p.name for p in first.properties] == ["Later"]
    assert [f.name for f in info.classes[1].functions] == ["Last"]
    assert info.classes[1].generated_body_line > 0
    assert [e.short_name for e in info.enums] == ["EAfter"]
    assert [s.short_name for s in info.structs] == ["FAfter"]
    assert [p.name for p in info.structs[0].properties] == ["Value"]
    generated = generate_cpp_content(info, {})
    assert "Invoke_Next" in generated and "Invoke_Last" in generated
    if "DFUNCTION" in numeric_declaration:
        assert first.functions[0].parameters[0].default_value == "1000LL"
        assert "static_cast<::int32>(1000LL)" in generated


def test_private_virtual_noexcept_function_generation(tmp_path):
    info = parse(tmp_path, declaration('private: DFUNCTION(CallInEditor, DisplayName="Do, It") virtual void Run() noexcept;'))
    function = info.classes[0].functions[0]
    assert function.is_virtual and function.call_in_editor
    assert function.display_name == "Do, It"
    cpp = generate_cpp_content(info, {})
    assert "(static_cast<AActions&>(Target).*Method_Run)();" in cpp
    assert ").AActions::Run(" not in cpp  # Preserve native virtual dispatch.
    assert "FFunctionParams" in cpp
    assert "static void Invoke_Run(Durin::DObject& Target, Durin::FFunctionFrame&, void*)" in cpp


@pytest.mark.parametrize("method", [
    "DFUNCTION() void Run(const int);", "DFUNCTION() void Run(int const);",
    "DFUNCTION() void Run(int = 0);", "DFUNCTION() static void Run();",
    "DFUNCTION() void Run() &;", "DFUNCTION() virtual void Run() = 0;",
    "DFUNCTION() void Run(...);", "DFUNCTION() template<class T> void Run();",
    "DFUNCTION() void Run(); DFUNCTION() void Run(int Value);", "DFUNCTION() int Value;",
    "DFUNCTION(RPC) void Run();", "DFUNCTION(CallInEditor, CallInEditor) void Run();",
    "DFUNCTION(Category=1) void Run();",
    "DFUNCTION() void operator()();", "DFUNCTION() void Run() volatile;",
    "DFUNCTION() void Run() = delete;", "DFUNCTION() consteval void Run() {}",
])
def test_unsupported_function_rejected(tmp_path, method):
    with pytest.raises(ValueError, match="DFUNCTION|function|overload"):
        parse(tmp_path, declaration(method))


def void_signature():
    return FunctionSignature(False, ValueType("Void"))


@pytest.mark.parametrize("expression", ["17", "MissingFromInclude", "Factory<int, int>(1, 2)",
                                        "([] { return 3; })()", "int{4}"])
def test_default_expression_does_not_change_signature(tmp_path, expression):
    info = parse(tmp_path, declaration(f"DFUNCTION() int Run(int Value = {expression});"))
    function = info.classes[0].functions[0]
    assert function.parameters[0].name == "Value"
    assert function.parameters[0].value_type.kind == "Int32"
    assert function.signature.to_json() == {"Const": False, "Return": "Int32",
                                  "Parameters": [{"Type": "Int32", "Passing": "Value"}]}


@pytest.mark.parametrize("overload", ["void Run(int);", "void Run(int*);", "void Run() const;",
                                       "template<class T> void Run(T);", "void Run(int Value = 3);"])
def test_one_reflected_entry_can_have_ordinary_overloads(tmp_path, overload):
    info = parse(tmp_path, declaration("DFUNCTION() void Run(); " + overload))
    assert len(info.classes[0].functions) == 1
    cpp = generate_cpp_content(info, {})
    assert "static_cast<void (AActions::*)()>(&AActions::Run)" in cpp
    assert ".*Method_Run" in cpp


def test_const_only_reflected_overloads_remain_rejected(tmp_path):
    with pytest.raises(ValueError, match="overloads"):
        parse(tmp_path, declaration("DFUNCTION() int Run(); DFUNCTION() int Run() const;"))


def test_method_pointer_preserves_top_level_const_return(tmp_path):
    info = parse(tmp_path, declaration("DFUNCTION() const int Run(int Value = 0);"))
    assert "static_cast<::int32 const (AActions::*)(::int32)>" in generate_cpp_content(info, {})


def test_const_reference_and_nested_default_declarations(tmp_path):
    info = parse(tmp_path, declaration(
        'DFUNCTION() auto Run(const std::string& Text = "a,b={}", int Count = Unknown(1, 2)) const -> int;'))
    assert [p.passing for p in info.classes[0].functions[0].parameters] == ["ConstReference", "Value"]


def base_symbol(virtual=True):
    return ExportedSymbolInfo(Kind="class", ShortName="ABase", Namespace="",
        QualifiedName="ABase", Header="Public/Base.h", API="FIXTURE_API",
        Functions=[{"Name": "Run", "Virtual": virtual, "Final": False, "Signature": void_signature(), "Line": 7}])


def test_repeated_annotation_reports_both_locations(tmp_path):
    with pytest.raises(ValueError, match=r"AActions::Run.*ABase::Run.*Base.h:7.*Remove DFUNCTION"):
        parse(tmp_path,
              "DCLASS() class AActions : public ABase { GENERATED_BODY() DFUNCTION() void Run() override; };",
              {"ABase": base_symbol()})


@pytest.mark.parametrize("method", ["void Run();", "void Run(int);", "DFUNCTION() void Run();"])
def test_nonvirtual_hiding_reports_both_locations(tmp_path, method):
    with pytest.raises(ValueError, match=r"AActions::Run.*ABase::Run.*Base.h:7"):
        parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() " + method + " };",
              {"ABase": base_symbol(False)})


def test_function_export_roundtrip_and_validation():
    symbol = base_symbol()
    assert ExportedSymbolInfo.from_json(symbol.to_json()) == symbol
    data = symbol.to_json()
    data["Functions"][0]["Virtual"] = 1
    with pytest.raises(ValueError, match="function"):
        ExportedSymbolInfo.from_json(data)


def test_export_parse_recognizes_override_without_base_semantics(tmp_path):
    info = parse(tmp_path,
        "DCLASS() class AActions : public AUnknownBase { GENERATED_BODY() DFUNCTION() void Run() override; };")
    assert info.classes[0].functions[0].is_virtual


def test_unannotated_virtual_override_preserves_inherited_slot(tmp_path):
    info = parse(tmp_path,
        "DCLASS() class AActions : public ABase { GENERATED_BODY() void Run() override; };",
        {"ABase": base_symbol()})
    assert not info.classes[0].functions


def test_unannotated_override_default_is_not_signature_identity(tmp_path):
    base = base_symbol()
    base.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("Int32"), "Value"),))
    info = parse(tmp_path,
        "DCLASS() class AActions : public ABase { GENERATED_BODY() void Run(int Value = Missing()) override; };",
        {"ABase": base})
    assert not info.classes[0].functions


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


def test_dependency_snapshot_tracks_transitive_function_changes(tmp_path):
    middle = ExportedSymbolInfo(Kind="class", ShortName="AMiddle", Namespace="",
        QualifiedName="AMiddle", Header="Public/Middle.h", API="FIXTURE_API", BaseQualifiedName="ABase")
    symbols = {"ABase": base_symbol(), "AMiddle": middle}
    info = parse(tmp_path,
        "DCLASS() class AActions : public AMiddle { GENERATED_BODY() void Run() override; };", symbols)
    before = resolved_symbol_dependencies_for_header(info, symbols)
    assert set(before) == {"ABase", "AMiddle"}
    symbols["ABase"].Functions[0]["Virtual"] = False
    assert before != resolved_symbol_dependencies_for_header(info, symbols)


@pytest.mark.parametrize("source", [
    "DFUNCTION() void Free();",
    "DSTRUCT() struct FActions { GENERATED_BODY() DFUNCTION() void Run(); };",
    declaration("template<class T> DFUNCTION() void Run();"),
    "class AUnreflected { DFUNCTION() void Run(); };",
])
def test_unattached_and_struct_functions_rejected(tmp_path, source):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, source)


def test_export_rejects_transitive_reannotation_across_modules():
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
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


def test_final_signature_and_native_flags_are_generated_and_exported(tmp_path):
    from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols
    body = declaration("DFUNCTION() virtual void Run() final;")
    info = parse(tmp_path, body)
    function = info.classes[0].functions[0]
    assert function.is_final and function.signature == void_signature()
    cpp = generate_cpp_content(info, {})
    assert "Durin::EFunctionFlags::Native" in cpp
    assert "Durin::EFunctionFlags::Final" in cpp
    assert '"Run", nullptr, Durin::EFunctionFlags::Native' in cpp
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path,
                               reflect_headers=["Public/Functions.h"])
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        exported = extract_header_export_symbols("Fixture", "Public/Functions.h")
    summary = exported["AActions"].Functions[0]
    assert summary["Final"] and summary["Signature"] == void_signature()


@pytest.mark.parametrize("key,value", [("Signature", "Other"), ("Final", 1)])
def test_export_rejects_invalid_signature_and_final_fields(key, value):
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
    info = parse(tmp_path, declaration(f"DFUNCTION() {cpp} Echo({cpp} Value);"))
    function = info.classes[0].functions[0]
    assert function.signature.to_json() == {"Const": False, "Return": kind,
                                  "Parameters": [{"Type": kind, "Passing": "Value"}]}
    generated = generate_cpp_content(info, {})
    assert "MakeFunctionLayoutParams<FParams_Echo>" in generated
    assert "ReturnValue{}" in generated
    assert "STRUCT_OFFSET(FParams_Echo, P0)" in generated


def test_const_input_output_and_string_return_generation(tmp_path):
    info = parse(tmp_path, declaration(
        "DFUNCTION() auto Combine(int Value, const std::string& Prefix, std::string& Output) const -> std::string;"))
    function = info.classes[0].functions[0]
    assert function.is_const and function.return_type.kind == "String"
    assert [p.passing for p in function.parameters] == ["Value", "ConstReference", "Reference"]
    generated = generate_cpp_content(info, {})
    assert "(static_cast<const AActions&>(Target).*Method_Combine)(" in generated
    assert "*static_cast<std::string*>(Result) =" in generated
    assert "EFunctionFlags::Const" in generated


@pytest.mark.parametrize("method", [
    "DFUNCTION() void Run(int* Value);", "DFUNCTION() int& Run();",
    "DFUNCTION() void Run(std::string&& Value);", "DFUNCTION() void Run(int Values[2]);",
    "DFUNCTION() void Run(std::vector<bool> Values);", "DFUNCTION() Mystery Run();",
    "DFUNCTION() void Run(int);",
])
def test_unsupported_parameter_ownership_or_type_is_rejected(tmp_path, method):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, declaration(method))


def test_parameterized_override_uses_exported_signature(tmp_path):
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(True, ValueType("String"), ((ValueType("Int32"), "Reference"),))
    info = parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() "
                 "std::string Run(int& Renamed) const override; };", {"ABase": symbol})
    assert not info.classes[0].functions
    with pytest.raises(ValueError, match="hides reflected ancestor"):
        parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() "
              "std::string Run(int Renamed) const override; };", {"ABase": symbol})


def test_parameterized_export_roundtrip_and_dependency_snapshot(tmp_path):
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("String"), "ConstReference"),))
    assert ExportedSymbolInfo.from_json(symbol.to_json()) == symbol
    info = parse(tmp_path,
        "DCLASS() class AActions : public ABase { GENERATED_BODY() void Run(const std::string& Value) override; };",
        {"ABase": symbol})
    before = resolved_symbol_dependencies_for_header(info, {"ABase": symbol})
    symbol.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("String"), "Reference"),))
    assert before != resolved_symbol_dependencies_for_header(info, {"ABase": symbol})


@pytest.mark.parametrize("cpp,expected", [
    ("AActions*", {"Kind": "Object", "Name": "AActions"}),
    ("Durin::TObjectPtr<AActions>", {"Kind": "ObjectPtr", "Name": "AActions"}),
    ("FPayload", {"Kind": "Struct", "Name": "FPayload"}),
    ("std::vector<AActions*>", {"Kind": "Array", "Inner": {"Kind": "Object", "Name": "AActions"}}),
    ("std::unordered_map<std::string, std::vector<FPayload>>",
     {"Kind": "Map", "Key": "String", "Value": {"Kind": "Array", "Inner": {"Kind": "Struct", "Name": "FPayload"}}}),
])
def test_composite_parameters_return_and_generated_storage(tmp_path, cpp, expected):
    source = "DSTRUCT() struct FPayload { GENERATED_BODY() DPROPERTY() std::string Text; }; "
    const_input = cpp + " const&" if cpp.endswith("*") else "const " + cpp + "&"
    info = parse(tmp_path, source + declaration(f"DFUNCTION() {cpp} Echo({const_input} Input, {cpp}& Output);"))
    function = info.classes[0].functions[0]
    assert encode_type(function.return_type) == expected
    assert [encode_type(p.value_type) for p in function.parameters] == [expected, expected]
    assert [p.passing for p in function.parameters] == ["ConstReference", "Reference"]
    cpp = generate_cpp_content(info, {})
    assert "TNativePropertyParams<" in cpp and "ReturnValue{}" in cpp


@pytest.mark.parametrize("value", [
    "std::vector<bool>", "std::vector<int, Allocator>", "std::unordered_map<AActions*, int>",
    "std::unordered_map<std::string, int, Hash>", "const AActions*", "AActions**",
    "std::vector<const AActions*>", "std::vector<std::vector<std::vector<std::vector<std::vector<int>>>>>",
    "Durin::FSoftObjectPtr", "Durin::FWeakObjectPtr",
])
def test_unsupported_composite_forms_are_rejected(tmp_path, value):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, declaration(f"DFUNCTION() void Run({value} Value);"))


def test_struct_requires_reflected_identity(tmp_path):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, "struct FPayload { int Value; }; " + declaration("DFUNCTION() FPayload Run(FPayload Value);"))


def test_four_container_levels_allow_object_wrapper_leaf(tmp_path):
    value = "Durin::TObjectPtr<AActions>"
    for _ in range(4):
        value = f"std::vector<{value}>"
    info = parse(tmp_path, declaration(f"DFUNCTION() {value} Run(const {value}& Input);"))
    schema = encode_type(info.classes[0].functions[0].return_type)
    for _ in range(4):
        assert schema["Kind"] == "Array"
        schema = schema["Inner"]
    assert schema == {"Kind": "ObjectPtr", "Name": "AActions"}


def test_composite_export_resolves_types_across_headers_and_namespaces(tmp_path):
    from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols, resolve_module_export_info
    header = tmp_path / "Public/Base.h"
    header.parent.mkdir()
    header.write_text("namespace Sample { DCLASS() class AActions { GENERATED_BODY() "
                      "DFUNCTION() virtual std::vector<FPayload> Run(const FPayload& Input); }; }", encoding="utf-8")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=["Public/Base.h"])
    payload = ExportedSymbolInfo(Kind="struct", ShortName="FPayload", Namespace="Sample", QualifiedName="Sample::FPayload",
                                 Header="Public/Payload.h", API="FIXTURE_API")
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        raw = extract_header_export_symbols("Fixture", "Public/Base.h")
    assert raw["Sample::AActions"].Functions[0]["Signature"].result.arguments[0].kind == "Named"
    exported = resolve_module_export_info("Fixture", {"Public/Base.h": raw}, {payload.QualifiedName: payload})
    base = exported.Symbols["Sample::AActions"]
    assert base.Functions[0]["Signature"].result.arguments[0].target == payload.QualifiedName
    assert ExportedSymbolInfo.from_json(base.to_json()) == base
    signature = base.Functions[0]["Signature"]
    assert signature.valid()
    info = parse(tmp_path, "namespace Sample { DCLASS() class ADerived : public AActions { GENERATED_BODY() "
                 "std::vector<FPayload> Run(const FPayload& Renamed) override; }; }",
                 {base.QualifiedName: base, payload.QualifiedName: payload})
    assert not info.classes[0].functions
    dependencies = resolved_symbol_dependencies_for_header(info, {base.QualifiedName: base, payload.QualifiedName: payload})
    assert base.QualifiedName in dependencies
    with pytest.raises(ValueError, match="DFUNCTION"):
        resolve_module_export_info("Fixture", {"Public/Base.h": raw}, {})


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


@pytest.mark.parametrize("cpp,kind", [
    ("EMode", "Enum"), ("Durin::TSoftObjectPtr<AActions>", "SoftObject"),
    ("Durin::TWeakObjectPtr<AActions>", "WeakObject"),
])
def test_enum_and_nonowning_reference_signatures(tmp_path, cpp, kind):
    source = "DENUM() enum class EMode : unsigned char { Zero = 0, High = 255 }; "
    info = parse(tmp_path, source + declaration(f"DFUNCTION() {cpp} Echo({cpp} Input, const {cpp}& Other, {cpp}& Output);"))
    function = info.classes[0].functions[0]
    expected = {"Kind": kind, "Name": "EMode" if kind == "Enum" else "AActions"}
    assert encode_type(function.return_type) == expected
    assert [encode_type(p.value_type) for p in function.parameters] == [expected] * 3
    assert [p.passing for p in function.parameters] == ["Value", "ConstReference", "Reference"]
    generated = generate_cpp_content(info, {})
    assert "TNativePropertyParams<" in generated and "ReturnValue{}" in generated
    if kind == "Enum":
        assert "FNativeEnumRegistration" in generated
        assert "NativeEnumUnderlyingType<EMode>()" in generated


@pytest.mark.parametrize("wrapper", ["TSoftObjectPtr", "TWeakObjectPtr"])
def test_nonowning_references_nested_under_enum_map_key(tmp_path, wrapper):
    source = "DENUM() enum class EMode : int { Negative = -2 }; "
    cpp = f"std::unordered_map<EMode, std::vector<Durin::{wrapper}<AActions>>>"
    info = parse(tmp_path, source + declaration(f"DFUNCTION() {cpp} Run(const {cpp}& Input);"))
    schema = encode_type(info.classes[0].functions[0].return_type)
    assert schema["Key"] == {"Kind": "Enum", "Name": "EMode"}
    assert schema["Value"]["Inner"] == {"Kind": "SoftObject" if wrapper == "TSoftObjectPtr" else "WeakObject", "Name": "AActions"}


@pytest.mark.parametrize("value", [
    "Durin::TSoftObjectPtr<const AActions>", "Durin::TWeakObjectPtr<AActions*>",
    "Durin::TSoftObjectPtr<int>", "Durin::TWeakObjectPtr<FPayload>",
    "std::unordered_map<Durin::TSoftObjectPtr<AActions>, int>",
    "std::unordered_map<Durin::TWeakObjectPtr<AActions>, int>",
    "std::unordered_map<FPayload, int>",
])
def test_reference_targets_and_map_keys_require_supported_reflected_types(tmp_path, value):
    source = "DSTRUCT() struct FPayload { GENERATED_BODY() }; "
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, source + declaration(f"DFUNCTION() {value} Run({value} Input);"))


def test_unreflected_enum_is_rejected(tmp_path):
    with pytest.raises(ValueError, match="DFUNCTION"):
        parse(tmp_path, "enum class EMode : int { One = 1 }; " + declaration("DFUNCTION() EMode Run(EMode Input);"))


@pytest.mark.parametrize("cpp", ["EMode", "Durin::TSoftObjectPtr<AActions>", "Durin::TWeakObjectPtr<AActions>"])
def test_enum_reference_export_and_cross_header_overrides(tmp_path, cpp):
    from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols, resolve_module_export_info
    header = tmp_path / "Public/Base.h"
    header.parent.mkdir()
    header.write_text("namespace Sample { DCLASS() class AActions { GENERATED_BODY() "
                      f"DFUNCTION() virtual {cpp} Run(const {cpp}& Input); " + "}; }", encoding="utf-8")
    mode = ExportedSymbolInfo(Kind="enum", ShortName="EMode", Namespace="Sample", QualifiedName="Sample::EMode",
        Header="Public/Mode.h", API="FIXTURE_API", IsScoped=True, UnderlyingType="unsigned char")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=["Public/Base.h"])
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        raw = extract_header_export_symbols("Fixture", "Public/Base.h")
    exported = resolve_module_export_info("Fixture", {"Public/Base.h": raw}, {mode.QualifiedName: mode})
    base = exported.Symbols["Sample::AActions"]
    symbols = {base.QualifiedName: base, mode.QualifiedName: mode}
    assert ExportedSymbolInfo.from_json(base.to_json()) == base
    info = parse(tmp_path, "namespace Sample { DCLASS() class ADerived : public AActions { GENERATED_BODY() "
        f"{cpp} Run(const {cpp}& Renamed) override; " + "}; }", symbols)
    assert not info.classes[0].functions
    dependencies = resolved_symbol_dependencies_for_header(info, symbols)
    assert base.QualifiedName in dependencies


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
    ("int", "FromStrippedInclude", None), ("int", "Factory<int, int>(1, 2)", None),
    ("int&", "NativeGlobal", None), ("AActions*", "nullptr", "nullptr"),
    ("AActions*", "GetObject()", None),
])
def test_reflected_default_literal_subset(tmp_path, cpp, expression, expected):
    info = parse(tmp_path, declaration(f"DFUNCTION() void Run({cpp} Value = {expression});"))
    parameter = info.classes[0].functions[0].parameters[0]
    assert parameter.default_expression is not None
    assert parameter.default_value == expected
    generated = generate_cpp_content(info, {})
    assert ("EFunctionDefaultState::NativeOnly" in generated) == (expected is None)
    assert "Defaults_Run" in generated


def test_enum_default_uses_exact_reflected_type(tmp_path):
    source = "DENUM() enum class EMode : uint8 { Ready = 7 }; "
    info = parse(tmp_path, source + declaration("DFUNCTION() void Run(EMode Value = EMode::Ready);"))
    assert info.classes[0].functions[0].parameters[0].default_value == "::EMode::Ready"


def test_export_rejects_legacy_default_expressions():
    symbol = base_symbol().to_json()
    symbol["Functions"][0]["Defaults"] = ["7"]
    with pytest.raises(ValueError, match="Invalid exported function summary"):
        ExportedSymbolInfo.from_json(symbol)


def test_external_enum_default_is_local_to_full_parse(tmp_path):
    from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols
    header = tmp_path / "Public/Functions.h"
    header.parent.mkdir()
    header.write_text('''
        namespace Sample {
        enum class EMode : uint8;
        DCLASS() class AActions { GENERATED_BODY()
            DFUNCTION() void Run(const std::string& Tag = "a,b", EMode Mode = EMode::Ready);
        };
        }
    ''', encoding="utf-8")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=["Public/Functions.h"])
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        symbol = extract_header_export_symbols("Fixture", "Public/Functions.h")["Sample::AActions"]
        mode = ExportedSymbolInfo("enum", "EMode", "Sample", "Sample::EMode", "Mode.h", "FIXTURE_API",
                                  IsScoped=True, UnderlyingType="uint8")
        info = parse_reflection_header("Fixture", "Public/Functions.h", {mode.QualifiedName: mode})
    assert "Defaults" not in symbol.Functions[0]
    params = info.classes[0].functions[0].parameters
    assert [p.default_expression for p in params] == ['"a,b"', 'EMode :: Ready']
    assert params[1].default_value == "::Sample::EMode::Ready"
    assert ExportedSymbolInfo.from_json(symbol.to_json(), allow_unresolved_functions=True) == symbol


def test_unresolved_named_types_are_private_to_export_phase_cache():
    from durin_header_tool.cache.phase_state import ExportPhaseState
    symbol = base_symbol()
    symbol.Functions[0]["Signature"] = FunctionSignature(False, decode_type({
        "Kind": "Map", "Key": {"Kind": "Named", "Name": "EMode"}, "Value": "Int32"}))
    state = ExportPhaseState(module="Fixture", tool_fingerprint="tool",
                            platform="Win64", runtime_variant="DurinEditor", context_digest="context",
                            raw_symbols_by_header={"Public/Base.h": {symbol.QualifiedName: symbol}})
    assert ExportPhaseState.from_json(state.to_json()) == state
    with pytest.raises(ValueError, match="function"):
        ExportedSymbolInfo.from_json(symbol.to_json())
    with pytest.raises(ValueError, match="Unresolved"):
        symbol.Functions[0]["Signature"].result.cpp()


@pytest.mark.parametrize("kind", ["struct", "enum"])
def test_export_resolves_named_map_keys_before_validation(kind):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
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
    from durin_header_tool.parser.property_parser import _classify_type

    symbols = {}
    for kind, name in (("class", "AActions"), ("class", "Sample::AActions"), ("struct", "Sample::FData")):
        namespace, _, short = name.rpartition("::")
        symbols[name] = ExportedSymbolInfo(Kind=kind, ShortName=short, Namespace=namespace,
            QualifiedName=name, Header="Public/Types.h", API="FIXTURE_API")
    info = parse(tmp_path, "namespace Sample { DCLASS() class AOwner { GENERATED_BODY() "
                 f"DFUNCTION() {cpp} Echo({cpp} Input); " + "}; }", symbols)
    function = info.classes[0].functions[0]
    field = _classify_type(cpp, symbols, "Sample")
    assert field == function.return_type == function.parameters[0].value_type
    assert FunctionSignature.from_json(function.signature.to_json()) == function.signature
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
    header = generate_header_content(info)
    assert ("~DEdMode() override = default;" in header) == (not expected[2])
    assert ("DEdMode(const Durin::FObjectInitializer& ObjectInitializer);" in header) == (not any(expected[:2]))


def test_abstract_implicit_members_and_method_qualifiers(tmp_path):
    info = parse(tmp_path, """
        DCLASS(Abstract) class AActions {
            GENERATED_BODY()
            DFUNCTION(ScriptCallable, ScriptName="Read")
            virtual auto Run(int Count = -2) const noexcept -> int final;
        };
    """)
    owner, = info.classes
    assert owner.is_abstract
    assert "AActions(const Durin::FObjectInitializer& ObjectInitializer);" not in generate_header_content(info)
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


def test_implicit_override_with_unnamed_parameter(tmp_path):
    base = base_symbol()
    base.Functions[0]["Signature"] = FunctionSignature(False, ValueType("Void"), ((ValueType("Int32"), "Value"),))
    info = parse(tmp_path, "DCLASS() class AActions : public ABase { GENERATED_BODY() void Run(int); };",
                 {"ABase": base})
    assert not info.classes[0].functions


def test_source_method_keeps_name_line_and_default_tokens(tmp_path):
    info = parse(tmp_path, """DCLASS() class AActions {
        GENERATED_BODY()
        DFUNCTION() /* first
          second */ int Run(int Count = -1, double Scale = 1e-2, std::string Label = "a,b");
    };""")
    method, = info.classes[0].functions
    assert method.source_line == 4
    assert [p.default_expression for p in method.parameters] == ["- 1", "1e-2", '"a,b"']
    assert [p.default_value for p in method.parameters] == ["-1LL", "1e-2", '"a,b"']
