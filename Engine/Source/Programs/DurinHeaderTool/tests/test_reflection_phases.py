"""Observable field ordering and diagnostic boundaries across DHT phases."""
from pathlib import Path
import sys
from unittest.mock import Mock

from clang.cindex import Cursor, CursorKind, Type
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))
from durin_header_tool import config as configs
from durin_header_tool.parser import property_parser
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.extractors.export_symbol_extractor import (
    extract_header_export_symbols,
    resolve_module_export_info,
)
from durin_header_tool.parser.reflection_parser import parse_reflection_header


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
])
def test_source_recovery_appends_missing_field_after_ast_fields(header, monkeypatch, record):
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
    # Simulate incomplete Clang recovery without depending on a particular
    # version's treatment of malformed C++ or patching the property parser.
    children = Cursor.get_children
    omitted = []

    def without_middle(cursor):
        for child in children(cursor):
            if child.kind == CursorKind.FIELD_DECL and child.spelling == "Missing":
                omitted.append(child.location.line)
                continue
            yield child

    monkeypatch.setattr(Cursor, "get_children", without_middle)
    info = parse_reflection_header("Fixture", name)
    assert omitted and set(omitted) == {7 + record.count("\n")}
    owner, = info.classes + info.structs
    assert owner.generated_body_line == 3 + record.count("\n")
    assert owner.properties[-1].array_dim == 3
    assert [(prop.name, prop.kind) for prop in owner.properties] == [
        ("First", "Int32"), ("Last", "Bool"), ("Missing", "Float"),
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


def test_type_disagreement_precedes_metadata(header, monkeypatch):
    name = header("""DSTRUCT()
struct FRecord {
    GENERATED_BODY()
    DPROPERTY(InvalidFlag)
    int32 Value;
};
""")
    # Keep real source and location information but supply contradictory AST evidence.
    original = property_parser._element_type

    def float_type(cursor):
        return Mock(wraps=original(cursor), spelling="float")

    monkeypatch.setattr(property_parser, "_element_type", float_type)
    with pytest.raises(ValueError) as error:
        parse_reflection_header("Fixture", name)
    assert str(error.value) == (
        "DPROPERTY 'Value' at line 5: AST/source reflected type disagreement: "
        "source=::int32, AST=float"
    )


def test_recovery_stays_in_direct_record_scope(header):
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


def test_source_recovery_rejects_unknown_array_extent(header, monkeypatch):
    name = header("""DSTRUCT()
struct FRecord {
    GENERATED_BODY()
    DPROPERTY()
    float Values[Count];
};
""")
    monkeypatch.setattr(property_parser, "_get_annotation", lambda _: "")
    with pytest.raises(ValueError, match="DPROPERTY 'Values' at line 5: cannot recover array extent"):
        parse_reflection_header("Fixture", name)


def test_property_parsing_never_queries_clang_layout(header, monkeypatch):
    name = header("""DSTRUCT() struct FData {
        GENERATED_BODY()
        DPROPERTY() int32 Count;
        DPROPERTY() float Values[3];
    };""")
    monkeypatch.setattr(Type, "get_size", Mock(side_effect=AssertionError("field layout")))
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
def test_both_export_paths_defer_field_diagnostics(header, fields, error):
    from durin_header_tool.extractors.export_symbol_extractor import _extract_with_clang

    name = header("namespace Durin { DCLASS() class DObject {}; }\n"
                  "DCLASS() class AOwner { GENERATED_BODY() " + fields + " };")
    symbols = extract_header_export_symbols("Fixture", name)
    assert symbols == _extract_with_clang("Fixture", name)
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
