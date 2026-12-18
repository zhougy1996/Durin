import sys
import gc
import weakref
from collections import Counter
from pathlib import Path
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.parser import property_parser
from durin_header_tool.parser.annotation_parser import validate_annotations
from durin_header_tool.parser import reflection_parser
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.declaration_reader import read_declarations
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content, generate_header_content


def parse(tmp_path, source):
    (tmp_path / "Public").mkdir(exist_ok=True)
    (tmp_path / "Public/Contexts.h").write_text(source, encoding="utf-8")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=["Public/Contexts.h"])
    with (mock.patch.object(configs, "get_module_config", return_value=config),
          mock.patch.object(configs, "collect_all_dependent_modules", return_value=set())):
        return parse_reflection_header("Fixture", "Public/Contexts.h")


def test_type_ranges_and_body_markers_share_one_lexical_snapshot():
    source = '''/* GENERATED_BODY() { } */
const char* Text = R"raw({ GENERATED_BODY() })raw";
DCLASS() class FFirst
{
    // GENERATED_BODY()
    GENERATED_BODY()
    void Helper() { int Value = 1'000; const char* Brace = "}"; }
};
DCLASS() class FSecond
{
    GENERATED_BODY()
};
'''
    context = HeaderSourceContext(source)
    with mock.patch.object(context.scanner, "find_matching_brace", wraps=context.scanner.find_matching_brace) as match:
        first, second = read_declarations(context, "FIXTURE_API", "Test.h").values()
        assert tuple(context.scanner.line_number(i) for i in first.bounds) == (4, 8)
        assert first.generated_body_line == 6
        assert second.generated_body_line == 11
        assert match.call_count == 2


def test_changed_source_cannot_reuse_an_old_snapshot():
    context = HeaderSourceContext("class FOld { GENERATED_BODY() };")
    assert source_context_for(context.source, context) is context
    changed = "class FNew { GENERATED_BODY() };"
    with pytest.raises(ValueError, match="different source snapshot"):
        source_context_for(changed, context)
    with pytest.raises(ValueError, match="different source snapshot"):
        property_parser.HeaderPropertyContext.from_source(changed, annotations={}, source_context=context)


def test_line_table_is_built_only_on_first_access():
    context = HeaderSourceContext("class FType {\nGENERATED_BODY()\n};\n")
    assert "lines" not in vars(context)
    assert context.lines == ("class FType {", "GENERATED_BODY()", "};")
    assert context.lines is context.lines
    assert vars(context)["lines"] is context.lines


def test_identical_source_needs_no_content_comparison():
    class IdentityOnlySource(str):
        def __ne__(self, other):
            raise AssertionError("identical source must not compare its contents")

    source = IdentityOnlySource("class FType { GENERATED_BODY() };")
    context = HeaderSourceContext(source)
    assert source_context_for(source, context) is context


@pytest.mark.parametrize("include", ["", '#include "Unused.h"\n'])
def test_validation_reuses_input_context_even_with_includes(include):
    body = "// DCLASS(Comment) GENERATED_BODY()\nint Value;\n"
    source = include + body
    context = HeaderSourceContext(source)
    original = CppSourceScanner.__init__
    scans = []

    def counted(self, text):
        scans.append(text)
        original(self, text)

    with mock.patch.object(CppSourceScanner, "__init__", counted):
        uses = validate_annotations(context)
    assert not uses.metadata and not uses.functions
    assert not scans
    assert "lines" not in vars(context)


@pytest.mark.parametrize("mask", ["none", "inactive"])
def test_parse_preserves_snapshot_identity_at_all_context_checks(tmp_path, mask):
    source = """\nDCLASS()
class FType {
    GENERATED_BODY()
    DPROPERTY()
    int32 Value;
};
"""
    if mask == "inactive":
        source += "#if 0\nDCLASS()\nclass FInactive { GENERATED_BODY() };\n#endif\n"

    def checked(text, context=None):
        if context is not None:
            assert text is context.source
        return source_context_for(text, context)

    with mock.patch.object(property_parser, "source_context_for", checked):
        result = parse(tmp_path, source)
    assert [item.short_name for item in result.classes] == ["FType"]
    assert result.classes[0].generated_body_line == 4
    assert [item.name for item in result.classes[0].properties] == ["Value"]


def test_whole_header_scans_do_not_grow_with_reflected_type_count(tmp_path):
    original = CppSourceScanner.__init__
    totals = []
    for count in (1, 24):
        source = "\n".join(f"""DCLASS()
class FType{index} {{
    GENERATED_BODY()
    DPROPERTY()
    int32 Value;
    DFUNCTION() void Run();
}};""" for index in range(count))
        scanned = Counter()

        def counted(self, text):
            scanned[text] += 1
            original(self, text)

        with mock.patch.object(CppSourceScanner, "__init__", counted):
            info = parse(tmp_path, source)
        assert len(info.classes) == count
        assert all([p.name for p in item.properties] == ["Value"] for item in info.classes)
        assert all([f.name for f in item.functions] == ["Run"] for item in info.classes)
        totals.append(sum(calls for text, calls in scanned.items() if len(text) >= len(source)))
    assert totals[0] == totals[1]
    assert totals[1] == 1


def test_cached_and_fresh_contexts_generate_identical_outputs(tmp_path):
    source = '''#if DURIN_WITH_EDITORONLY_DATA
DCLASS()
class FEditorType {
    GENERATED_BODY()
    DPROPERTY()
    int32 EditorValue;
};
#else
DCLASS()
class FGameType {
    GENERATED_BODY()
    DFUNCTION() void GameAction();
};
#endif
DCLASS()
class FCommon {
    GENERATED_BODY()
    DFUNCTION() int Read(int Value = 1'000);
};
'''
    for variant, expected in (("DurinEditor", "FEditorType"), ("DurinGame", "FGameType")):
        with mock.patch.object(configs, "RUNTIME_VARIANT", variant):
            shared = parse(tmp_path, source)
            with mock.patch.object(property_parser, "source_context_for",
                                   side_effect=lambda text, context=None: HeaderSourceContext(text)):
                fresh = parse(tmp_path, source)
        assert [item.short_name for item in shared.classes] == [expected, "FCommon"]
        assert shared == fresh
        assert generate_header_content(shared) == generate_header_content(fresh)
        assert generate_cpp_content(shared, {}) == generate_cpp_content(fresh, {})


def test_repeated_parses_of_the_same_path_have_no_shared_state(tmp_path):
    first = parse(tmp_path, "DCLASS()\nclass FOld { GENERATED_BODY() DFUNCTION() void Before(); };")
    second = parse(tmp_path, "\n\nDCLASS()\nclass FNew { GENERATED_BODY() DFUNCTION() void After(); };")
    assert first.classes[0].short_name == "FOld"
    assert second.classes[0].short_name == "FNew"
    assert first.classes[0].functions[0].name == "Before"
    assert second.classes[0].functions[0].name == "After"
    assert second.classes[0].generated_body_line == first.classes[0].generated_body_line + 2


def test_one_scan_preserves_original_coordinates():
    source = ('#include "A.h"\r\n'
              'DCLASS() DSTRUCT() DENUM() DMETA() DMETA()\r\n'
              'DFUNCTION(\r\nScriptCallable) DPROPERTY() GENERATED_BODY()\r\n')
    uses = validate_annotations(HeaderSourceContext(source))
    assert [(u.line, u.column) for u in uses.metadata.values()] == [(2, 28), (2, 36)]
    assert uses.functions == {source.index("DFUNCTION"): {"ScriptCallable": True}}
    assert list(uses.classes) == [source.index("DCLASS")]


def test_one_scan_ignores_non_code_and_directive_payloads():
    source = ('#define SAMPLE DFUNCTION(Bad)\n/*\n#include "Comment.h"\n*/\n'
              'const char* text = R"tag(\n#include "Raw.h"\nDCLASS(Bad))tag";\n')
    assert not validate_annotations(HeaderSourceContext(source)).functions


def test_marker_diagnostic_priority_and_original_columns():
    with pytest.raises(ValueError, match="DMETA at line 1, column 22"):
        validate_annotations(HeaderSourceContext("DCLASS(Bad) DENUM()  DMETA(Bad)"))
    with pytest.raises(ValueError, match="DSTRUCT at line 1, column 10: missing closing"):
        validate_annotations(HeaderSourceContext("DCLASS() DSTRUCT("))


def test_inactive_function_markers_are_filtered_before_validation(tmp_path):
    info = parse(tmp_path, "DCLASS() class A {\n#if 0\nDFUNCTION(BadFlag) void Hidden();\n#endif\n"
                 "DFUNCTION() void Visible();\n};")
    assert [f.name for f in info.classes[0].functions] == ["Visible"]


def test_header_context_does_not_survive_its_parse(tmp_path):
    contexts = []

    def record(source):
        context = HeaderSourceContext(source)
        contexts.append(weakref.ref(context))
        return context

    with mock.patch.object(reflection_parser, "HeaderSourceContext", side_effect=record):
        parse(tmp_path, "DCLASS()\nclass FTemporary { GENERATED_BODY() DFUNCTION() void Run(); };")
    gc.collect()
    assert contexts and all(context() is None for context in contexts)


def test_macro_definitions_inside_records_do_not_supply_members(tmp_path):
    source = """DCLASS() class A {
        GENERATED_BODY()
        #define HIDDEN() DFUNCTION(BadFlag) void Hidden();
        #define FIELD() DPROPERTY() int32 Hidden;
        DFUNCTION() void Visible();
    };"""
    owner, = parse(tmp_path, source).classes
    assert [method.name for method in owner.functions] == ["Visible"]
    assert not owner.properties


def test_validation_and_model_construction_share_annotation_fields(tmp_path):
    payload = 'Edit, DisplayName="Reused, payload"'
    source = f"""DSTRUCT() struct FSample {{
        GENERATED_BODY()
        DPROPERTY( {payload} ) int32 First;
        DPROPERTY({payload}) int32 Second;
    }};"""
    scans = Counter()
    original = CppSourceScanner.__init__

    def counted(self, text):
        scans[text.strip()] += 1
        original(self, text)

    with mock.patch.object(CppSourceScanner, "__init__", counted):
        record, = parse(tmp_path, source).structs
    assert scans[payload] == 1
    assert [prop.typed_metadata.display_name for prop in record.properties] == ["Reused, payload"] * 2
