"""Observable field ordering and diagnostic boundaries across DHT phases."""

import pytest

from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from reflection_test_support import (
    assert_rejected_by_both, export_and_reflect, parse_header, probe_header, read_exports,
)


def assert_deferred_error(tmp_path, source, error):
    with probe_header(tmp_path, source) as header:
        symbols = read_exports("Fixture", header)
        with pytest.raises(ValueError, match=error):
            parse_reflection_header("Fixture", header, symbols)


@pytest.mark.parametrize("source, error", [
    ("DCLASS(BadFlag) class A {};", "BadFlag"),
    ("DSTRUCT(Bad) struct S {};", "DSTRUCT at line"),
    ("DENUM(Bad) enum class E { One };", "DENUM at line"),
    ("DENUM() enum class E { One DMETA(Bad) };", "DMETA at line"),
    ("DMETA() int Bad;", "enumerator"),
    ("DCLASS() class A { DFUNCTION(ScriptName=123) void Run(); };", "quoted identifier"),
    ("DCLASS() class A { DFUNCTION(Bad) void Run(); };", "unsupported function specifier"),
    ("DCLASS(ExportOnly, Abstract) class A {};", "unsupported class specifier"),
    ("#define LOCAL_PREFIX() static\nDCLASS() class A {\nLOCAL_PREFIX()\nDFUNCTION() void Run(); };", "unsupported native"),
])
def test_export_defers_annotation_errors(tmp_path, source, error):
    assert_deferred_error(tmp_path, source, error)


@pytest.mark.parametrize("record", [
    "DCLASS()\nclass ARecord", "DSTRUCT()\nstruct FRecord",
    "DCLASS() class ARecord", "DSTRUCT() struct FRecord",
    "DCLASS() class alignas(64) ARecord",
])
def test_source_field_order(tmp_path, record):
    source = record + """
{
    GENERATED_BODY()
    DPROPERTY()
    int32 First;
    DPROPERTY()
    float Missing[3];
    DPROPERTY()
    bool Last;
};
"""
    _, info = export_and_reflect(tmp_path, source)
    owner, = info.classes + info.structs
    assert owner.generated_body_line == 3 + record.count("\n")
    assert [(p.name, p.kind, p.array_dim) for p in owner.properties] == [
        ("First", "Int32", 1), ("Missing", "Float", 3), ("Last", "Bool", 1),
    ]


def test_strict_export_reports_missing_base_after_header_extraction(tmp_path):
    source = "DCLASS() class AChild : public AMissing { GENERATED_BODY() };"
    with probe_header(tmp_path, source) as name:
        raw = read_exports("Fixture", name)
        with pytest.raises(ValueError) as error:
            resolve_module_export_info("Fixture", {name: raw}, {})
        assert all(part in str(error.value) for part in (name, "AChild", "unresolved", "AMissing"))


@pytest.mark.parametrize("separator, line", [("\n", 5), (" ", 4)])
def test_unknown_property_type_fails_in_reflection_after_export(tmp_path, separator, line):
    source = "DSTRUCT()" + separator + """struct FRecord {
    GENERATED_BODY()
    DPROPERTY()
    IncludedAlias Value;
};
"""
    with probe_header(tmp_path, source) as name:
        raw = read_exports("Fixture", name)
        exports = resolve_module_export_info("Fixture", {name: raw}, {})
        with pytest.raises(ValueError) as error:
            parse_reflection_header("Fixture", name, exported_symbols=exports.Symbols)
        assert all(part in str(error.value) for part in (f"line {line}", "unsupported", "IncludedAlias"))


@pytest.mark.parametrize(("payload", "diagnostic"), [
    ("InvalidFlag", ("DHT-PROP001", "Value", "line 4", "InvalidFlag")),
    ("Edit, Edit", ("DHT-PROP002", "Value", "line 4", "Edit")),
    ('ToolTip="X", ToolTip="Y"', ("DHT-META004", "Value", "line 4", "ToolTip")),
    ('LegacyNames="Old", LegacyNames="Older"', ("line 3", "column 5", "duplicate", "LegacyNames")),
])
def test_invalid_property_metadata_reports_source_location(tmp_path, payload, diagnostic):
    source = f"""DSTRUCT() struct FRecord {{
    GENERATED_BODY()
    DPROPERTY({payload})
    float Value;
}};
"""
    with pytest.raises(ValueError) as error:
        parse_header(tmp_path, source)
    assert all(part in str(error.value) for part in diagnostic)


def test_same_line_records_keep_separate_field_annotations(tmp_path):
    source = (
        'DSTRUCT() struct FOne { GENERATED_BODY() DPROPERTY(Edit, DisplayName="Source") int32 Value; }; '
        "DSTRUCT() struct FTwo { GENERATED_BODY() DPROPERTY() float Value[2]; };"
    )
    symbols, info = export_and_reflect(tmp_path, source)
    assert set(symbols) == {"FOne", "FTwo"}
    first, second = [record.properties[0] for record in info.structs]
    assert first.kind == "Int32" and first.has_flag("Edit")
    assert first.typed_metadata.display_name == "Source"
    assert second.kind == "Float" and second.array_dim == 2 and not second.has_flag("Edit")

def test_enum_names_and_metadata_do_not_require_constant_evaluation(tmp_path):
    source = """namespace Outer {
        DENUM() enum class EFlags : int {
            First = -1, Next, // ignored, comment
            Text DMETA(DisplayName="A, B", ScriptName="Shown") = ',',
            Combined = (First | Next), External = UnknownFunction(1, 2),
        };
    }"""
    info = parse_header(tmp_path, source)
    values = info.enums[0].values
    assert [v.name for v in values] == ["First", "Next", "Text", "Combined", "External"]
    assert values[2].display_name == "A, B"
    assert "Shown" in values[2].script.values()


@pytest.mark.parametrize(("body", "error"), [
    ("A = , B", "empty enum initializer"),
    ("A,, B", "expected enumerator"),
    ("A B", "expected ',' after A"),
    ('A = 1 DMETA(DisplayName="Bad")', "only valid on an enumerator"),
])
def test_invalid_enum_declaration(tmp_path, body, error):
    source = "DENUM() enum class EMode : int { " + body + " };"
    with pytest.raises(ValueError, match=error):
        parse_header(tmp_path, source)


def test_non_decimal_and_expression_extents_are_not_scalars(tmp_path):
    source = """DSTRUCT() struct FRecord {
        GENERATED_BODY()
        static constexpr int Count = 2;
        DPROPERTY() float Named[Count];
        DPROPERTY() float Values[Count + 1];
        DPROPERTY() float Octal[010];
    };"""
    info = parse_header(tmp_path, source)
    assert [p.array_dim for p in info.structs[0].properties] == [None, None, None]


def test_source_fields_stay_in_direct_record_scope(tmp_path):
    source = """DSTRUCT() struct FRecord {
    GENERATED_BODY()
    struct FNested { DPROPERTY() int32 Nested; };
    void Method() { DPROPERTY() float Local; }
    DPROPERTY() /* comment */ float Value;
};
"""
    info = parse_header(tmp_path, source)
    assert [prop.name for prop in info.structs[0].properties] == ["Value"]


def test_same_short_name_on_one_line_uses_own_source(tmp_path):
    source = (
        "namespace A { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() int32 Value; }; } "
        "namespace B { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() float Value; }; }"
    )
    info = parse_header(tmp_path, source)
    assert [(record.namespace, record.properties[0].kind) for record in info.structs] == [
        ("A", "Int32"), ("B", "Float"),
    ]


@pytest.mark.parametrize(("fields", "error"), [
    ('DPROPERTY(Step="0", ToolTip="") float Value;', "DHT-META006.*ToolTip"),
    ('DPROPERTY(Edit, Category=Bad, DisplayName="") float Value;', "DHT-META006.*DisplayName"),
    ('DPROPERTY(Edit, Precision=20, Units="bad") float Value;', "DHT-META007"),
    ('DPROPERTY(Edit, ClampMin="5", UIMin="4") float Value;', "DHT-META012.*below ClampMin"),
    ('DPROPERTY(Edit, UIMax="6", ClampMax="5") float Value;', "DHT-META012.*exceeds ClampMax"),
    ('DPROPERTY(Edit, UIMax="2", UIMin="3") float Value;', "DHT-META012.*UIMin exceeds UIMax"),
    ('DPROPERTY(Edit, Step="1.5") int32 Value;', "DHT-META009"),
    ('DPROPERTY(Edit, ClampMin="-1") uint32 Value;', "DHT-META010"),
    ('DPROPERTY(Edit, Step="1e-500") double Value;', "DHT-META010"),
    ('DPROPERTY(Edit, Step="1") bool Value;', "DHT-META005.*not applicable"),
    ('DPROPERTY(DisplayName="A", MetaData="Step=2") float Value;', "DHT-META004.*Step"),
    ("DPROPERTY(Deprecated) int32 Value;", "DHT-DEPR003"),
    ("DPROPERTY(ScriptReadWrite) float Value;", "requires Edit"),
    ("DPROPERTY() std::vector<Durin::TSoftObjectPtr<const Durin::DObject>> Value;", "DHT-SOFT003.*const Durin::DObject"),
    ("DPROPERTY(Transient) std::unordered_map<int32, std::vector<const Durin::TWeakObjectPtr<Durin::DObject>>> Value;", "DHT-WEAK003"),
    ("DPROPERTY() std::vector <bool> Value;", "DHT-CONT002"),
])
def test_export_defers_field_diagnostics(tmp_path, fields, error):
    source = (
        "namespace Durin { DCLASS() class DObject {}; }\n"
        "DCLASS() class AOwner { GENERATED_BODY() " + fields + " };"
    )
    assert_deferred_error(tmp_path, source, error)


def test_template_whitespace_preserves_container_shape(tmp_path):
    source = """DSTRUCT() struct FData {
        GENERATED_BODY()
        DPROPERTY() std::vector <float> Values;
        DPROPERTY() std::unordered_map /* gap */ <int32, std::vector
            <float>> Groups;
    };"""
    values, groups = parse_header(tmp_path, source).structs[0].properties
    assert values.value_type.arguments[0].kind == "Float"
    assert groups.value_type.arguments[0].kind == "Int32"
    assert groups.value_type.arguments[1].arguments[0].kind == "Float"


def test_aliases_respect_scope_lexical_order_and_inactive_text(tmp_path):
    source = """
namespace A {
    using Values = std::vector<float>;
    DSTRUCT() struct Owner {
        void Method() { using Values = bool; }
        DPROPERTY() Values Outer;
        typedef int32 Count;
        DPROPERTY() std::vector<Count> Numbers;
    };
}
namespace B {
    using Values = bool;
    // using Values = float;
    const char* Noise = "using Values = double;";
#if 0
    using Values = double;
#endif
    DSTRUCT() struct Owner { DPROPERTY() Values Flag; };
}
"""
    a, b = parse_header(tmp_path, source).structs
    assert [p.value_type.arguments[0].kind for p in a.properties] == ["Float", "Int32"]
    assert b.properties[0].kind == "Bool"


@pytest.mark.parametrize("field, error", [
    ("DPROPERTY() Unknown X; DPROPERTY() float Missing", "missing field terminator"),
    ("DPROPERTY() int32 Missing DPROPERTY() bool Next;", "missing field terminator"),
    ("DPROPERTY() int32 Value; DPROPERTY() bool Value;", "duplicate reflected field"),
    ("DPROPERTY() int32 Values[];", "single named field"),
    ("DPROPERTY() float Values[65536];", "positive array extent"),
    ("DPROPERTY() float Values[0];", "positive array extent"),
    ("DPROPERTY() float A = 1, B = 2;", "single named field"),
    ("DPROPERTY() Late Value; using Late = float;", "Late"),
    ("DPROPERTY() int32 Values[2][3];", "single named field"),
])
def test_invalid_source_field_cannot_disappear(tmp_path, field, error):
    source = "DSTRUCT() struct Owner { GENERATED_BODY() " + field + " };"
    assert_deferred_error(tmp_path, source, error)


def test_qualified_alias_binds_in_its_defining_namespace(tmp_path):
    source = """
namespace A {
    DSTRUCT() struct Item {};
    using Items = std::vector</* element */ Item>;
}
namespace B {
    DSTRUCT() struct Item {};
    DSTRUCT() struct Owner {
        using Local = A::Items;
        DPROPERTY() Local Values;
    };
}
"""
    _, info = export_and_reflect(tmp_path, source)
    prop, = info.structs[-1].properties
    assert prop.value_type.arguments[0].target == "A::Item"


def test_initializer_and_escaped_metadata_keep_the_next_field(tmp_path):
    source = r'''DSTRUCT() struct FExample {
        GENERATED_BODY()
        DPROPERTY(Edit, DisplayName="Say \"Hi\"") int32 Count = [] { return 3; }();
        DPROPERTY() float Next;
    };'''
    first, second = parse_header(tmp_path, source).structs[0].properties
    assert first.typed_metadata.display_name == 'Say "Hi"'
    assert second.name == "Next"


def test_unbalanced_declaration_takes_priority_over_invalid_annotation(tmp_path):
    source = "DCLASS(Unsupported) class Owner {"
    assert_rejected_by_both(tmp_path, source, "unbalanced declaration")


def test_global_base_is_not_shadowed_by_class_in_local_namespace(tmp_path):
    source = """
DCLASS() class Base {};
namespace N {
    DCLASS() class Base { public: DFUNCTION() void Run(); };
    DCLASS() class Child : public ::Base { GENERATED_BODY() public: void Run(); };
}
"""
    symbols, info = export_and_reflect(tmp_path, source)
    assert symbols["N::Child"].BaseQualifiedName == info.classes[-1].base_qualified_name == "Base"


def test_duplicate_qualified_name_reports_both_headers(tmp_path):
    exports = {}
    for path in ("Public/A.h", "Public/B.h"):
        with probe_header(tmp_path, "namespace N { DCLASS() class Same {}; }", path) as name:
            exports[name] = read_exports("Fixture", name)
    with pytest.raises(ValueError) as error:
        resolve_module_export_info("Fixture", exports, {})
    assert all(part in str(error.value) for part in ("N::Same", "A.h", "B.h"))


@pytest.mark.parametrize("spelling", ["Missing*", "TObjectPtr<Missing>", "std::vector<TWeakObjectPtr<Missing>>"])
def test_empty_symbol_table_rejects_unknown_object_targets(tmp_path, spelling):
    source = "DSTRUCT() struct Owner { DPROPERTY() " + spelling + " Value; };"
    with pytest.raises(ValueError, match="Missing"):
        parse_header(tmp_path, source, symbols={})


def test_wrong_kind_exported_base_is_rejected_before_generation(tmp_path):
    source = "DSTRUCT() struct Base {}; DCLASS() class Child : public Base {};"
    with probe_header(tmp_path, source) as name:
        symbols = read_exports("Fixture", name)
        with pytest.raises(ValueError) as error:
            parse_reflection_header("Fixture", name, symbols)
    assert all(part in str(error.value) for part in (name, "Child", "Base", "exported class"))
