"""Observable field ordering and diagnostic boundaries across DHT phases."""
from pathlib import Path
import sys
from unittest.mock import Mock

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from durin_header_tool import config as configs
from durin_header_tool.parser import property_parser
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.extractors.export_symbol_extractor import (
    extract_header_export_symbols,
    project_exports,
    resolve_module_export_info,
)
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content


@pytest.fixture
def header(tmp_path, monkeypatch):
    name = "Public/Phases.h"
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=[name])
    monkeypatch.setattr(configs, "get_module_config", lambda module: config)
    monkeypatch.setattr(configs, "collect_all_dependent_modules", lambda module: set())
    path = tmp_path / name
    path.parent.mkdir()

    def write(source):
        path.write_text(source, encoding="utf-8")
        return name

    return write


@pytest.mark.parametrize("record", [
    "DCLASS()\nclass ARecord", "DSTRUCT()\nstruct FRecord",
    "DCLASS() class ARecord", "DSTRUCT() struct FRecord",
    "DCLASS() class alignas(64) ARecord",
])
def test_source_field_order(header, record):
    name = header(record + """
{
    GENERATED_BODY()
    DPROPERTY()
    int32 First;
    DPROPERTY()
    float Missing[3];
    DPROPERTY()
    bool Last;
};
""")
    info = parse_reflection_header("Fixture", name)
    owner, = info.classes + info.structs
    assert owner.generated_body_line == 3 + record.count("\n")
    assert owner.properties[1].array_dim == 3
    assert [(prop.name, prop.kind) for prop in owner.properties] == [
        ("First", "Int32"), ("Missing", "Float"), ("Last", "Bool"),
    ]


def test_reflection_rejects_bad_property_specifier_at_declaration_line(header):
    name = header("""DSTRUCT()
struct FRecord {
    GENERATED_BODY()
    DPROPERTY(InvalidFlag)
    int32 Value;
};
""")
    symbols = extract_header_export_symbols("Fixture", name)
    with pytest.raises(ValueError) as error:
        parse_reflection_header("Fixture", name, exported_symbols=symbols)
    assert str(error.value) == (
        "[DHT-PROP001] DPROPERTY 'Value' at line 5: unknown property specifier 'InvalidFlag'"
    )


def test_strict_export_reports_missing_base_after_header_extraction(header):
    name = header("DCLASS() class AChild : public AMissing { GENERATED_BODY() };")
    raw = extract_header_export_symbols("Fixture", name)
    with pytest.raises(ValueError) as error:
        resolve_module_export_info("Fixture", {name: raw}, {})
    assert str(error.value).startswith(
        "Public/Phases.h: reflected class 'AChild' base has unresolved reflected type spelling 'AMissing'"
    )


@pytest.mark.parametrize("separator, line", [("\n", 5), (" ", 4)])
def test_unknown_property_type_fails_in_reflection_after_export(header, separator, line):
    name = header("DSTRUCT()" + separator + """struct FRecord {
    GENERATED_BODY()
    DPROPERTY()
    IncludedAlias Value;
};
""")
    raw = extract_header_export_symbols("Fixture", name)
    exports = resolve_module_export_info("Fixture", {name: raw}, {})
    with pytest.raises(ValueError) as error:
        parse_reflection_header("Fixture", name, exported_symbols=exports.Symbols)
    assert str(error.value) == (
        f"DPROPERTY at line {line}: unsupported non-hermetic type spelling 'IncludedAlias'"
    )


@pytest.mark.parametrize(("payload", "diagnostic"), [
    ('Edit, Edit, DisplayName="A", DisplayName="B"',
     "[DHT-PROP002] DPROPERTY 'Value' at line 4: duplicate property specifier 'Edit'"),
    ('Category="A", ToolTip="X", ToolTip="Y", Category="B"',
     "[DHT-META004] DPROPERTY 'Value' at line 4: duplicate metadata key 'ToolTip'"),
    ('InvalidFlag, LegacyNames="Old", LegacyNames="Older"',
     "DPROPERTY at line 3, column 5: duplicate LegacyNames metadata"),
])
def test_property_diagnostic_priority_and_source_locations(header, payload, diagnostic):
    name = header(f"""DSTRUCT() struct FRecord {{
    GENERATED_BODY()
    DPROPERTY({payload})
    float Value;
}};
""")
    with pytest.raises(ValueError) as error:
        parse_reflection_header("Fixture", name)
    assert str(error.value) == diagnostic


def test_same_line_records_build_and_annotate_each_field_once(header, monkeypatch):
    name = header(
        "DSTRUCT() struct FOne { GENERATED_BODY() DPROPERTY(Edit) int32 Value; }; "
        "DSTRUCT() struct FTwo { GENERATED_BODY() DPROPERTY() float Value[2]; };"
    )
    constructed = []
    annotated = []
    make = property_parser.ReflectedPropertyInfo
    apply = property_parser._apply_property_annotation

    def track_constructor(*args, **kwargs):
        prop = make(*args, **kwargs)
        constructed.append(prop)
        return prop

    def track_annotation(prop, *args, **kwargs):
        annotated.append(prop)
        return apply(prop, *args, **kwargs)

    monkeypatch.setattr(property_parser, "ReflectedPropertyInfo", track_constructor)
    monkeypatch.setattr(property_parser, "_apply_property_annotation", track_annotation)
    info = parse_reflection_header("Fixture", name)
    first, second = [record.properties[0] for record in info.structs]
    assert constructed == annotated == [first, second]
    assert first.kind == "Int32" and first.has_flag("Edit")
    assert second.kind == "Float" and second.array_dim == 2 and not second.has_flag("Edit")


def test_property_type_and_metadata_from_source(header):
    name = header("""DSTRUCT() struct FRecord {
        GENERATED_BODY()
        DPROPERTY(Edit, DisplayName="Source") int32 Value[2];
    };""")
    info = parse_reflection_header("Fixture", name)
    prop, = info.structs[0].properties
    assert (prop.kind, prop.array_dim, prop.typed_metadata.display_name) == ("Int32", 2, "Source")
    assert prop.has_flag("Edit")


def test_enum_names_and_metadata_do_not_require_constant_evaluation(header):
    name = header("""namespace Outer {
        DENUM() enum class EFlags : int {
            First = -1, Next, // ignored, comment
            Text DMETA(DisplayName="A, B", ScriptName="Shown") = ',',
            Combined = (First | Next), External = UnknownFunction(1, 2),
        };
    }""")
    info = parse_reflection_header("Fixture", name)
    values = info.enums[0].values
    assert [v.name for v in values] == ["First", "Next", "Text", "Combined", "External"]
    assert values[2].display_name == "A, B"
    assert "Shown" in values[2].script.values()
    cpp = generate_cpp_content(info, {})
    assert "static_cast<::uint64>(::Outer::EFlags::External)" in cpp
    assert "UnknownFunction" not in cpp


@pytest.mark.parametrize(("body", "error"), [
    ("A = , B", "empty enum initializer"),
    ("A,, B", "expected enumerator"),
    ("A B", "expected ',' after A"),
    ('A = 1 DMETA(DisplayName="Bad")', "only valid on an enumerator"),
])
def test_invalid_enum_declaration(header, body, error):
    name = header("DENUM() enum class EMode : int { " + body + " };")
    with pytest.raises(ValueError, match=error):
        parse_reflection_header("Fixture", name)


def test_expression_extent_uses_member_type(header):
    name = header("""DSTRUCT() struct FRecord {
        GENERATED_BODY()
        static constexpr int Count = 2;
        DPROPERTY() float Values[Count + 1];
        DPROPERTY() float Octal[010];
    };""")
    info = parse_reflection_header("Fixture", name)
    assert [p.array_dim for p in info.structs[0].properties] == [None, None]
    cpp = generate_cpp_content(info, {})
    for member in ("Values", "Octal"):
        assert f"ArrayDim_{member}{{std::extent_v<decltype(::FRecord::{member})>}}" in cpp
        assert f"static_assert(ArrayDim_{member} > 0);" in cpp


def test_source_fields_stay_in_direct_record_scope(header):
    name = header("""DSTRUCT() struct FRecord {
    GENERATED_BODY()
    struct FNested { DPROPERTY() int32 Nested; };
    void Method() { DPROPERTY() float Local; }
    DPROPERTY() /* comment */ float Value;
};
""")
    info = parse_reflection_header("Fixture", name)
    assert [prop.name for prop in info.structs[0].properties] == ["Value"]


def test_same_short_name_on_one_line_uses_own_source(header):
    name = header(
        "namespace A { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() int32 Value; }; } "
        "namespace B { DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() float Value; }; }"
    )
    info = parse_reflection_header("Fixture", name)
    assert [(record.namespace, record.properties[0].kind) for record in info.structs] == [
        ("A", "Int32"), ("B", "Float"),
    ]


def test_unknown_array_extent_cannot_become_a_scalar(header):
    name = header("""DSTRUCT()
struct FRecord {
    GENERATED_BODY()
    DPROPERTY()
    float Values[Count];
};
""")
    info = parse_reflection_header("Fixture", name)
    assert info.structs[0].properties[0].array_dim is None
    assert "std::extent_v<decltype(::FRecord::Values)>" in generate_cpp_content(info, {})


def test_exported_record_preserves_scalar_and_array_dimensions(header):
    name = header("""DSTRUCT() struct FData {
        GENERATED_BODY()
        DPROPERTY() int32 Count;
        DPROPERTY() float Values[3];
    };""")
    symbols = extract_header_export_symbols("Fixture", name)
    info = parse_reflection_header("Fixture", name, exported_symbols=symbols)
    assert [(prop.kind, prop.array_dim) for prop in info.structs[0].properties] == [
        ("Int32", 1), ("Float", 3),
    ]


def test_export_skips_property_trees_but_keeps_signatures(header, monkeypatch):
    name = header("""namespace Sample {
DENUM() enum class EMode : int { Ready DMETA(DisplayName="Ready") = 1 };
DSTRUCT() struct FData {
    GENERATED_BODY()
    DPROPERTY(Edit) std::vector<std::vector<float>> Values;
};
DCLASS() class AOwner {
    GENERATED_BODY()
    DPROPERTY() int32 Count;
    DFUNCTION() virtual void Run(int Times = 3);
};
}
""")
    with monkeypatch.context() as patches:
        patches.setattr(property_parser, "ReflectedPropertyInfo", Mock(side_effect=AssertionError("property layout")))
        symbols = extract_header_export_symbols("Fixture", name)
    assert symbols["Sample::EMode"].IsScoped
    assert symbols["Sample::EMode"].UnderlyingType == "int"
    assert symbols["Sample::FData"].Kind == "struct"
    method, = symbols["Sample::AOwner"].Functions
    assert method["Name"] == "Run" and method["Virtual"]
    assert "Defaults" not in method
    info = parse_reflection_header("Fixture", name, exported_symbols=symbols)
    assert info.structs[0].properties[0].value_type.arguments[0].arguments[0].kind == "Float"
    assert info.classes[0].properties[0].kind == "Int32"
    assert info.classes[0].functions[0].parameters[0].default_value == "3LL"
    assert info.enums[0].values[0].display_name == "Ready"


@pytest.mark.parametrize(("fields", "error"), [
    ('DPROPERTY(Step="1") float Value;', "DHT-META005"),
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
    ('DPROPERTY(Step="1", Units="bad", Units="bad", Step="2") float Value;', "DHT-META004.*Units"),
    ("DPROPERTY(Deprecated) int32 Value;", "DHT-DEPR003"),
    ('DPROPERTY(LegacyNames="Old") int32 Value; DPROPERTY() int32 Old;', "collides with a current"),
    ("DPROPERTY(ScriptReadWrite) float Value;", "requires Edit"),
    ("DPROPERTY() std::vector<Durin::TWeakObjectPtr<Durin::DObject>> Values;", "DHT-WEAK007"),
    ("DPROPERTY() std::vector<Durin::TSoftObjectPtr<const Durin::DObject>> Value;", "DHT-SOFT003.*const Durin::DObject"),
    ("DPROPERTY(Transient) std::unordered_map<int32, std::vector<const Durin::TWeakObjectPtr<Durin::DObject>>> Value;", "DHT-WEAK003"),
    ("DPROPERTY() std::vector <bool> Value;", "DHT-CONT002"),
])
def test_export_defers_field_diagnostics(header, fields, error):
    name = header("namespace Durin { DCLASS() class DObject {}; }\n"
                  "DCLASS() class AOwner { GENERATED_BODY() " + fields + " };")
    symbols = extract_header_export_symbols("Fixture", name)
    assert set(symbols) == {"Durin::DObject", "AOwner"}
    with pytest.raises(ValueError, match=error):
        parse_reflection_header("Fixture", name, exported_symbols=symbols)


def test_template_whitespace_preserves_container_shape(header):
    name = header("""DSTRUCT() struct FData {
        GENERATED_BODY()
        DPROPERTY() std::vector <float> Values;
        DPROPERTY() std::unordered_map /* gap */ <int32, std::vector
            <float>> Groups;
    };""")
    extract_header_export_symbols("Fixture", name)
    values, groups = parse_reflection_header("Fixture", name).structs[0].properties
    assert values.value_type.arguments[0].kind == "Float"
    assert groups.value_type.arguments[0].kind == "Int32"
    assert groups.value_type.arguments[1].arguments[0].kind == "Float"


def test_nested_templates_are_split_once_per_spelling(header, monkeypatch):
    name = header("""DSTRUCT() struct FData {
        GENERATED_BODY()
        DPROPERTY() std::vector<std::vector<float>> Values;
    };""")
    from durin_header_tool.parser import value_spelling
    split = Mock(wraps=value_spelling._split_template_args)
    monkeypatch.setattr(value_spelling, "_split_template_args", split)
    value_spelling._template_parts.cache_clear()
    parse_reflection_header("Fixture", name)
    arguments = [call.args[0] for call in split.call_args_list]
    assert arguments.count("std::vector<float>") == arguments.count("float") == 1


def test_aliases_respect_scope_lexical_order_and_inactive_text(header):
    name = header("""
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
""")
    a, b = parse_reflection_header("Fixture", name).structs
    assert [p.value_type.arguments[0].kind for p in a.properties] == ["Float", "Int32"]
    assert b.properties[0].kind == "Bool"


@pytest.mark.parametrize("field, error", [
    ("DPROPERTY() int32 Value", "missing field terminator"),
    ("DPROPERTY() int32 Missing DPROPERTY() bool Next;", "missing field terminator"),
    ("DPROPERTY() int32 Value; DPROPERTY() bool Value;", "duplicate reflected field"),
    ("DPROPERTY() int32 Values[];", "single named field"),
    ("DPROPERTY() float Values[65536];", "positive array extent"),
    ("DPROPERTY() float Values[0];", "positive array extent"),
    ("DPROPERTY() float A = 1, B = 2;", "single named field"),
    ("DPROPERTY() Late Value; using Late = float;", "Late"),
    ("DPROPERTY() int32 Values[2][3];", "single named field"),
])
def test_invalid_source_field_cannot_disappear(header, field, error):
    name = header("DSTRUCT() struct Owner { GENERATED_BODY() " + field + " };")
    assert "Owner" in extract_header_export_symbols("Fixture", name)
    with pytest.raises(ValueError, match=error):
        parse_reflection_header("Fixture", name)


def test_qualified_alias_binds_in_its_defining_namespace(header):
    name = header("""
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
""")
    symbols = extract_header_export_symbols("Fixture", name)
    info = parse_reflection_header("Fixture", name, exported_symbols=symbols)
    prop, = info.structs[-1].properties
    assert prop.value_type.arguments[0].target == "A::Item"


def test_initializer_and_escaped_metadata_keep_the_next_field(header):
    name = header(r'''DSTRUCT() struct FExample {
        GENERATED_BODY()
        DPROPERTY(Edit, DisplayName="Say \"Hi\"") int32 Count = [] { return 3; }();
        DPROPERTY() float Next;
    };''')
    first, second = parse_reflection_header("Fixture", name).structs[0].properties
    assert first.typed_metadata.display_name == 'Say "Hi"'
    assert second.name == "Next"


def test_invalid_field_syntax_discards_partial_fields(header):
    name = header("DSTRUCT() struct Owner { DPROPERTY() Unknown X; DPROPERTY() float Missing };")
    assert "Owner" in extract_header_export_symbols("Fixture", name)
    with pytest.raises(ValueError, match="missing field terminator"):
        parse_reflection_header("Fixture", name)


def test_recheck_ordinary_method_against_changed_ancestor(header):
    def ancestor(method):
        path = header("DCLASS() class Base { " + method + " };")
        return extract_header_export_symbols("Fixture", path)

    versions = [
        (ancestor(""), ""),
        (ancestor("DFUNCTION() virtual void Run(int Value);"), ""),
        (ancestor("DFUNCTION() virtual void Run(float Value);"), "hides reflected ancestor"),
        (ancestor("DFUNCTION() void Run(int Value);"), "hides reflected ancestor"),
        (ancestor("DFUNCTION() virtual void Run(int Value) final;"), "final reflected ancestor"),
    ]
    name = header("DCLASS() class Child : public Base { void Run(int Value); };")
    from durin_header_tool.parser.declaration_reader import read_source
    from durin_header_tool.parser.reflection_parser import bind_reflection_header

    raw = read_source("Fixture", name)
    before = raw.to_json()
    assert project_exports(raw)["Child"].BaseQualifiedName == "Base"
    for symbols, error in versions:
        if error:
            with pytest.raises(ValueError, match=error):
                bind_reflection_header("Fixture", raw, symbols)
        else:
            assert not bind_reflection_header("Fixture", raw, symbols).classes[0].functions
        assert raw.to_json() == before


def test_default_only_change_preserves_export_projection(header):
    def read(default):
        name = header(f"DCLASS() class Owner {{ DFUNCTION() void Run(int Value = {default}); }};")
        symbols = extract_header_export_symbols("Fixture", name)
        method, = parse_reflection_header("Fixture", name, symbols).classes[0].functions
        return symbols, method.parameters[0].default_value

    before, first = read(3)
    after, second = read(4)
    assert before == after and first != second


def test_structural_failure_does_not_rescan_annotations(header):
    name = header("DCLASS(Unsupported) class Owner {")
    with pytest.raises(ValueError, match="unbalanced declaration"):
        extract_header_export_symbols("Fixture", name)
    with pytest.raises(ValueError, match="unbalanced declaration"):
        parse_reflection_header("Fixture", name)


def test_one_source_resolves_unqualified_fields_against_current_symbols(header):
    from durin_header_tool.parser.declaration_reader import read_source
    from durin_header_tool.parser.reflection_parser import bind_reflection_header
    from durin_header_tool.model.export_info import ExportedSymbolInfo

    name = header("namespace Local { DSTRUCT() struct Owner { DPROPERTY() Item Value; }; }")
    raw = read_source("Fixture", name)
    before = raw.to_json()
    symbols = {}
    for namespace in ("", "Local"):
        key = "Local::Item" if namespace else "Item"
        symbols[key] = ExportedSymbolInfo("struct", "Item", namespace, key, "External.h", "")
        model = bind_reflection_header("Fixture", raw, symbols)
        assert model.structs[0].properties[0].value_type.target == key
        assert raw.to_json() == before


def test_global_base_identity_survives_method_lookup_and_final_resolution(header):
    from durin_header_tool.generators.module_reflection_files_generator import _resolve_reflection_header
    from durin_header_tool.writers.reflection_header_writer import generate_header_content
    from durin_header_tool.parser.declaration_reader import read_source

    name = header("""
DCLASS() class Base {};
namespace N {
    DCLASS() class Base { public: DFUNCTION() void Run(); };
    DCLASS() class Child : public ::Base { GENERATED_BODY() public: void Run(); };
}
""")
    raw = read_source("Fixture", name)
    symbols = resolve_module_export_info("Fixture", {name: project_exports(raw)}, {}).Symbols
    assert symbols["N::Child"].BaseQualifiedName == "Base"
    for source in (raw, None):
        model = _resolve_reflection_header("Fixture", name, symbols, source)
        assert model.classes[-1].base_qualified_name == "Base"
        assert "DECLARE_CLASS(Child, ::Base," in generate_header_content(model)
        assert "&::Base::StaticClass" in generate_cpp_content(model, symbols)


@pytest.mark.parametrize("order", [("A.h", "B.h"), ("B.h", "A.h")])
def test_duplicate_qualified_name_reports_both_headers(order):
    from durin_header_tool.parser.declaration_reader import read_declarations
    from durin_header_tool.parser.source_context import HeaderSourceContext

    def symbols(h):
        context = HeaderSourceContext("namespace N { DCLASS() class Same {}; }")
        return project_exports(read_declarations(context, "FIXTURE_API", h))
    with pytest.raises(ValueError) as error:
        resolve_module_export_info("Fixture", {h: symbols(h) for h in order}, {})
    assert all(part in str(error.value) for part in ("N::Same", "A.h", "B.h"))
