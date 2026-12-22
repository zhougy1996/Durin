import sys
from pathlib import Path

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool.parser.preprocessor import active_source
from durin_header_tool.parser.source_context import HeaderSourceContext


def selected(source):
    return active_source(HeaderSourceContext(source))[0].source


@pytest.mark.parametrize("source", [
    "/*\n#if EXAMPLE_FLAG\n#elif OTHER_FLAG\n#endif\n*/\n",
    "// #ifdef EXAMPLE_FLAG\n",
    'const char* Text = R"sample(\n#ifndef EXAMPLE_FLAG\n#endif\n)sample";\n',
    'const char* Text = "example\\\n#if EXAMPLE_FLAG\\\n";\n',
])
def test_non_code_directives_do_not_require_macro_dependencies(source):
    assert selected(source) == source


@pytest.mark.parametrize("wrapper", [
    "/*\n{}\n*/\n",
    'const char* Text = R"sample(\n{}\n)sample";\n',
])
def test_non_code_define_cannot_whitelist_a_real_unknown_condition(wrapper):
    source = wrapper.format("#define INCLUDED_FEATURE 1") + "#if INCLUDED_FEATURE\nDCLASS() class Item {};\n#endif\n"
    with pytest.raises(ValueError, match="INCLUDED_FEATURE.*controls DCLASS"):
        selected(source)


@pytest.mark.parametrize("wrapper", [
    "/*\n{}\n*/\n",
    'const char* Text = R"sample(\n{}\n)sample";\n',
])
def test_non_code_undef_does_not_remove_a_real_local_definition(wrapper):
    source = "#define LOCAL_FEATURE 1\n" + wrapper.format("#undef LOCAL_FEATURE")
    assert active_source(HeaderSourceContext(source))[1] == {"LOCAL_FEATURE"}


@pytest.mark.parametrize("condition", [
    "#if NDEBUG /* explanatory words */",
    "#if NDEBUG // explanatory words",
    "#ifdef NDEBUG /* explanatory words */",
    "#ifndef NDEBUG // explanatory words",
    "/* leading comment */ #if NDEBUG",
    "#if 'a' == 97 // character constants are not macro names",
])
def test_real_conditions_ignore_comment_and_literal_contents(condition):
    assert selected(condition + "\n#endif\n").count("\n") == 2


def test_real_unknown_condition_keeps_original_line_diagnostic():
    source = "/*\n#if DOCUMENTATION_ONLY\n*/\n/* leading comment */ #if INCLUDED_FEATURE\nDCLASS() class Item {};\n#endif\n"
    with pytest.raises(ValueError, match="line 4: #if INCLUDED_FEATURE.*controls DCLASS at line 5"):
        selected(source)


def test_undefined_local_cannot_control_reflection():
    with pytest.raises(ValueError, match="LOCAL_FEATURE.*controls DCLASS"):
        selected("#define LOCAL_FEATURE 1\n#undef LOCAL_FEATURE\n#if LOCAL_FEATURE\nDCLASS() class A {};\n#endif\n")

@pytest.mark.parametrize("branch", ["", "#elif 1\n", "#else\n", "#if 1\n"])
def test_unknown_branch_cannot_hide_markers(branch):
    source = "#if defined(__APPLE__) && !defined(_WIN32)\n" + branch + "DPROPERTY() int Value;\n#endif\n"
    if branch.startswith("#if"):
        source += "#endif\n"
    with pytest.raises(ValueError, match="__APPLE__.*controls DPROPERTY"):
        selected(source)


def test_bare_marker_identifiers_do_not_require_known_conditions():
    assert "DCLASS" not in selected("#if NATIVE_ONLY\nint DCLASS;\n#endif")


def test_unknown_native_branches_are_skipped_together():
    source = """#ifdef _WIN32
// DCLASS() class Ignored {};
void WinOnly();
#elif defined(__APPLE__)
const char* text = "DPROPERTY()";
#else
void Other();
#endif
#if 0
void Hidden();
#elif 1
void Active();
#else
void Inactive();
#endif
"""
    text = selected(source)
    assert len(text) == len(source)
    assert [line.strip() for line in text.splitlines() if "void" in line] == ["void Active();"]
    assert "DPROPERTY" not in text
