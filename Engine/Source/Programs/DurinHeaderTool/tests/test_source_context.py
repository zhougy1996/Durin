import sys
import json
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
from durin_header_tool.parser.annotation_parser import validate_annotations
from durin_header_tool.model.source import SourceHeader
from durin_header_tool.parser import declaration_reader
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.declaration_reader import read_declarations
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.parser.source_context import HeaderSourceContext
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
        first, second = read_declarations(context, "FIXTURE_API", "Test.h").declarations
        assert tuple(context.scanner.line_number(i) for i in (first.opening, first.closing)) == (4, 8)
        assert first.generated_body_line == 6
        assert second.generated_body_line == 11
        assert match.call_count == 2


def test_context_owns_the_exact_source_snapshot():
    context = HeaderSourceContext("class FOld { GENERATED_BODY() };")
    assert context.scanner.source is context.source
    changed = HeaderSourceContext(context.source.replace("Old", "New"))
    assert changed.scanner.source != context.scanner.source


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


@pytest.mark.parametrize("mask", ["none", "inactive"])
def test_property_offsets_survive_inactive_text(tmp_path, mask):
    source = """\nDCLASS()
class FType {
    GENERATED_BODY()
    DPROPERTY()
    int32 Value;
};
"""
    if mask == "inactive":
        source += "#if 0\nDCLASS()\nclass FInactive { GENERATED_BODY() };\n#endif\n"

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


def test_independent_parses_generate_identical_outputs(tmp_path):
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


def test_marker_source_order_and_original_columns():
    with pytest.raises(ValueError, match="DCLASS at line 1, column 1"):
        validate_annotations(HeaderSourceContext("DCLASS(Bad) DENUM()  DMETA(Bad)"))
    with pytest.raises(ValueError, match="DMETA at line 1, column 22"):
        validate_annotations(HeaderSourceContext("DCLASS() DENUM()     DMETA(Bad)"))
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

    with mock.patch.object(declaration_reader, "HeaderSourceContext", side_effect=record):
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


def test_source_records_round_trip_without_resolving_names():
    source = """namespace N { inline namespace V1 {
using Item = Missing;
DCLASS() class Child : public Unknown {
    GENERATED_BODY()
    DPROPERTY(Edit) Item Value;
    DFUNCTION() Unknown Read(Item Value = 42);
};
DENUM() enum class E { A, B DMETA(DisplayName="Second") };
} }
"""
    raw = read_declarations(HeaderSourceContext(source), "FIXTURE_API", "Test.h")
    data = json.loads(json.dumps(raw.to_json()))
    assert SourceHeader.from_json(data) == raw
    assert SourceHeader.from_json(raw.to_json()) == raw
    child, enum = raw.declarations
    assert child.path[-1].is_inline and child.base == "Unknown"
    assert raw.aliases[0].key == "N::V1::Item" and raw.aliases[0].target == "Missing"
    assert child.function_markers[-1].line == 6
    method = child.member_heads[-1].method
    assert method.result == ("Unknown",) and method.parameters[0].default == "42"
    assert raw.to_json()["Source"] is raw
    with pytest.raises(AttributeError):
        method.parameters[0].default = "0"
    assert child.fields[0].spelling == "Item" and child.fields[0].extent == "1"
    assert [v.name for v in enum.enumerators] == ["A", "B"]
    assert raw.annotations[-1].offset == source.index("DMETA")
    with pytest.raises(AttributeError):
        child.base = "Changed"
    for invalid in ({}, dict(data, Version=0), dict(data, Source=[]), dict(data, Source=[False, *data["Source"][1:]])):
        with pytest.raises(ValueError):
            SourceHeader.from_json(invalid)


@pytest.mark.parametrize("damage", ["namespace", "bool", "offset", "tokens", "method", "marker", "duplicate"])
def test_invalid_nested_source_values_are_rejected(damage):
    raw = read_declarations(HeaderSourceContext(
        "namespace N { DCLASS() class Owner { DFUNCTION() void Run(int Count); }; }"
    ), "FIXTURE_API", "Test.h")
    decl, = raw.declarations
    head, = decl.member_heads
    method = head.method
    if damage == "namespace":
        decl = decl._replace(path=(decl.path[0]._replace(name=""),))
    elif damage == "bool":
        decl = decl._replace(scoped=0)
    elif damage == "offset":
        decl = decl._replace(opening=-1)
    elif damage == "marker":
        decl = decl._replace(marker_offset=decl.function_markers[0].offset)
    elif damage == "tokens":
        param = method.parameters[0]._replace(tokens=(False,))
        decl = decl._replace(member_heads=(head._replace(method=method._replace(parameters=(param,))),))
    elif damage == "method":
        decl = decl._replace(member_heads=(head._replace(method=method[:-1]),))
    declarations = (decl, decl) if damage == "duplicate" else (decl,)
    encoded = json.dumps(raw._replace(declarations=declarations).to_json())
    with pytest.raises(ValueError):
        SourceHeader.from_json(json.loads(encoded))
