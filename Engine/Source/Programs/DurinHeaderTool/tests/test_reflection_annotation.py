import re

import pytest

from durin_header_tool import config as configs
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.writers.reflection_header_writer import generate_header_content
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content
from reflection_test_support import (
    assert_rejected_by_both, export_and_reflect, parse_annotations, parse_header, probe_header, read_exports,
)


@pytest.mark.parametrize("source, diagnostic", [
    ("DPROPERTY(LegacyNames = OldName)", "LegacyNames requires a quoted"),
    ('DPROPERTY(LegacyNames = "Owner::OldName")', "unqualified C++ identifiers"),
    ('DPROPERTY(LegacyNames = "Old;Old")', "duplicate LegacyNames entry 'Old'"),
    ('DPROPERTY(LegacyNames = "Old", LegacyNames = "Older")', "duplicate LegacyNames metadata"),
    ('DENUM(PersistentName = "Legacy::E")', "unsupported metadata key 'PersistentName'"),
    ("DENUM(DisplayName = Bare)", "DisplayName requires a quoted string"),
    ('DENUM(DisplayName = "Broken)', "missing closing ')'"),
    ('DENUM(DisplayName = "Missing"', "missing closing ')'"),
    ('DMETA(DisplayName = "First", DisplayName = "Second")', "duplicate DisplayName metadata"),
    ("DCLASS(Abstract, Abstract)", "duplicate Abstract class specifier"),
    ("DCLASS(Transient)", "unsupported class specifier 'Transient'"),
    ('DCLASS(Abstract = "true")', "unsupported class metadata key 'Abstract'"),
    ("DFUNCTION(RPC)", "unsupported function specifier 'RPC'"),
    ("DFUNCTION(CallInEditor, CallInEditor)", "duplicate CallInEditor"),
    ("DFUNCTION(Category=1)", "Category requires a quoted string"),
])
def test_invalid_annotation(source, diagnostic):
    with pytest.raises(ValueError, match=re.escape(diagnostic)):
        parse_annotations(source)


def test_annotation_names_in_comments_and_strings_are_ignored():
    source = '// DENUM(Unknown)\nconst char* Text = "DMETA(Unknown)";\n/* DMETA(DisplayName = Bare) */'
    assert not parse_annotations(source).metadata


def test_multiline_property_annotations_preserve_later_source_lines(tmp_path):
    source = """DSTRUCT() struct FFirst {
    GENERATED_BODY()
    DPROPERTY(
        Edit,
        DisplayName="First"
    )
    int32 Value;
};
DSTRUCT() struct FSecond {
    GENERATED_BODY()
};"""
    first, second = parse_header(tmp_path, source).structs
    assert first.properties[0].typed_metadata.display_name == "First"
    assert second.generated_body_line == 10


def test_ordinary_include_content_is_not_a_semantic_input(tmp_path):
    source = """#include "Ordinary.h"
    DCLASS() class AHermetic {
        GENERATED_BODY()
        DPROPERTY() float Value;
    };"""
    with probe_header(tmp_path, source) as header:
        included = (tmp_path / header).with_name("Ordinary.h")

        def outputs():
            info = parse_reflection_header("Fixture", header)
            return read_exports("Fixture", header), generate_header_content(info), generate_cpp_content(info, {})

        included.write_text("using IncludedMeaning = int;", encoding="utf-8")
        expected = outputs()
        included.write_text("this is deliberately invalid C++", encoding="utf-8")
        assert outputs() == expected
        included.unlink()
        assert outputs() == expected


def test_missing_include_alias_is_rejected(tmp_path):
    source = """#include "Alias.h"
    DSTRUCT() struct FItem { GENERATED_BODY() DPROPERTY() IncludedAlias Value; };"""
    with pytest.raises(ValueError, match="unsupported non-hermetic type spelling 'IncludedAlias'"):
        parse_header(tmp_path, source)


@pytest.mark.parametrize("condition, marker, macro", [
    ("#if INCLUDED_FEATURE", "DCLASS()", "INCLUDED_FEATURE"),
    ("#if defined(__APPLE__) && !defined(_WIN32)", "DPROPERTY()", "__APPLE__"),
    ("#ifdef _WIN32", "DFUNCTION()", "_WIN32"),
    ("#ifdef _WIN32", "GENERATED_BODY()", "_WIN32"),
    ("#ifdef _WIN32", "DMETA()", "_WIN32"),
])
def test_external_conditions_rejected_in_both_phases(tmp_path, condition, marker, macro):
    source = f"{condition}\n#else\n{marker}\n#endif"
    error = f"line 1: .*{macro}.*controls {marker.split('(')[0]} at line 3"
    assert_rejected_by_both(tmp_path, source, error)


def test_commented_conditions_do_not_block_later_reflected_declarations(tmp_path):
    source = """/*
#if DOCUMENTATION_FEATURE
#define DOCUMENTATION_FEATURE 1
#endif
*/
const char* Example = R"example(
#ifndef STRING_FEATURE
#endif
)example";
#if NDEBUG // This comment is not a macro dependency.
DCLASS()
class FConditional {
    GENERATED_BODY()
    DPROPERTY()
    int32 Value;
    DFUNCTION()
    void Run();
};
#endif
"""
    with probe_header(tmp_path, source) as header:
        symbols = read_exports("Fixture", header)
        assert [f["Name"] for f in symbols["FConditional"].Functions] == ["Run"]
        owner, = parse_reflection_header("Fixture", header).classes
    assert [p.name for p in owner.properties] == ["Value"]
    assert [f.name for f in owner.functions] == ["Run"]


@pytest.mark.parametrize("arch, variant, expected", [
    ("Win64", "DurinGame", ["RuntimeValue"]),
    ("Win64", "DurinEditor", ["RuntimeValue", "SourceValue", "EditorValue"]),
    ("MacOS", "DataOnly", ["RuntimeValue", "SourceValue"]),
    ("Linux", "DurinEditor", ["RuntimeValue", "SourceValue", "EditorValue"]),
])
def test_variant_controls_reflected_layout(tmp_path, monkeypatch, arch, variant, expected):
    monkeypatch.setattr(configs, "ARCH", arch)
    if variant == "DataOnly":
        config = configs.DurinRuntimeVariantConfig(variant, False, True, "Engine")
        monkeypatch.setattr(configs, "get_runtime_variant_config", lambda *_: config)
    else:
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", variant)
    source = """
#if defined(__linux__)
struct LinuxOnly {};
#elif defined(__APPLE__)
struct MacOnly {};
#endif
#if DURIN_WITH_EDITOR
DSTRUCT() struct Editor {};
#else
DSTRUCT() struct Game {};
#endif
        DCLASS() class AEditorData {
            GENERATED_BODY()
            DPROPERTY() float RuntimeValue;
#if DURIN_WITH_EDITORONLY_DATA
            DPROPERTY(EditorOnly) float SourceValue;
#endif
#if DURIN_WITH_EDITOR
            DPROPERTY() float EditorValue;
#endif
        };
    """
    symbols, info = export_and_reflect(tmp_path, source)
    active = "Editor" if variant == "DurinEditor" else "Game"
    assert set(symbols) == {"AEditorData", active}
    assert [item.qualified_name for item in info.structs] == [active]
    assert [p.name for p in info.classes[0].properties] == expected


def test_similar_header_paths_have_distinct_file_ids(tmp_path):
    source = "DSTRUCT() struct FItem { GENERATED_BODY() };"
    with probe_header(tmp_path, source, "Public/A_B.h") as flat:
        first = parse_reflection_header("Fixture", flat)
    with probe_header(tmp_path, source, "Public/A/B.h") as nested:
        second = parse_reflection_header("Fixture", nested)
    with probe_header(tmp_path, source, r"Public\A\B.h") as alternate:
        assert second.file_id == parse_reflection_header("Fixture", alternate).file_id
    assert first.file_id != second.file_id


def test_dmeta_usage_is_matched_by_source_occurrence(tmp_path):
    source = """DENUM() enum EReflected { Accepted DMETA(DisplayName = "Same") };
enum EPlain { Rejected DMETA(DisplayName = "Same") };"""
    with pytest.raises(ValueError, match="DMETA at line 2, column 24: .*reflected enum"):
        parse_header(tmp_path, source)
