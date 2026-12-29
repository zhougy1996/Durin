"""Export grammar and consistency with full Reflection."""

import pytest

from durin_header_tool import config
from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from reflection_test_support import export_and_reflect, probe_header, read_exports


def export(tmp_path, source):
    with probe_header(tmp_path, source) as header:
        return read_exports("Fixture", header)


def test_direct_declarations(tmp_path):
    result = export(tmp_path, r'''
#pragma once
#include "Missing.h"
namespace Durin {
inline namespace V1 {
DCLASS(Abstract, ScriptType) class FIXTURE_API AChild final : public External::ABase {
    GENERATED_BODY()
    DPROPERTY(Edit, Category="Size") float Size;
    void F() { if (true) { int value[2] = {}; } }
};
DSTRUCT(DisplayName = "Data") struct FIXTURE_API FData { GENERATED_BODY() };
DENUM() enum class EMode : uint8 { A, B };
DENUM() enum EPlain : int { C };
}
}
namespace Nested::Types { DENUM() enum class EOther { D }; }
DCLASS() struct Global { GENERATED_BODY() };
''')
    assert len(result) == 6
    child = result["Durin::V1::AChild"]
    assert child.BaseQualifiedName == "External::ABase"
    assert child.NamespacePath[-1].is_inline
    assert result["Durin::V1::EMode"].UnderlyingType == "uint8"


def test_empty_projection(tmp_path):
    assert export(tmp_path, r'''
// DFUNCTION() }
const char* text = "DSTRUCT() struct False {};";
const char* raw = R"xyz(DENUM() enum class E { Bad }; })xyz";
/* DCLASS() class Ghost { }; */
''') == {}


@pytest.mark.parametrize("tail, error", [
    ("DCLASS() class B : public TBase<Foo> {};", "line 2"),
    ("struct Wrapper { DSTRUCT() struct Nested {}; };", "line 2"),
    ("DENUM() enum Unknown : ExternalType { Zero };", "line 2"),
    ("#define LOCAL 1\n#if LOCAL\nDSTRUCT() struct Item {};\n#endif", "line 3"),
    ("DCLASS() class B { DFUNCTION() void B(); };", "requires a supported method"),
    ("DCLASS() class B { DFUNCTION() void Run(unsigned int); };", "unsupported native"),
    ("UNKNOWN_MACRO(EFlags", "line 2"),
    ("UNKNOWN_MACRO([value})", "line 2"),
    ("UNKNOWN_MACRO(DSTRUCT() struct Hidden {});", "line 2"),
    ("UNKNOWN_MACRO(Outer(DCLASS() class Hidden {}));", "line 2"),
    ("DECLARE_MULTICAST_DELEGATE(DFUNCTION());", "unexpected DFUNCTION"),
    ("DCLASS() class B { SOME_MACRO();\nstatic DFUNCTION() void Run(); };", "unsupported native"),
    ("DCLASS(ExportOnly) class B { int Field; };", "empty mirror body"),
])
def test_invalid_tail_prevents_partial_export(tmp_path, tail, error):
    with probe_header(tmp_path, "DSTRUCT() struct First {};\n" + tail) as header:
        with pytest.raises(ValueError, match=error) as caught:
            read_exports("Fixture", header)
        assert header in str(caught.value)


def test_direct_method_signatures(tmp_path):
    result = export(tmp_path, '''
namespace Durin {
DCLASS() class A : public ABase {
    GENERATED_BODY()
public:
    DFUNCTION(ScriptCallable)
    FIXTURE_API auto Get(const std::string& Key, int32 Count =
        MakeCount(1, 2)) const -> DObject*;
    DFUNCTION() virtual void Run(int32& Output) override final;
};
}
''')
    get, run = result["Durin::A"].Functions
    assert get["Signature"].is_const and get["Line"] == 7
    assert run["Virtual"] and run["Final"]


def test_changed_dependency_checks_reannotation(tmp_path):
    derived = export(tmp_path, "DCLASS() class Child : public Base { DFUNCTION() void Run() override; };")
    base = export(tmp_path, "DCLASS() class Base {};")
    resolve_module_export_info("Consumer", {"Child.h": derived}, base)
    changed = export(tmp_path, "DCLASS() class Base { DFUNCTION() virtual void Run(); };")
    with pytest.raises(ValueError, match="Child::Run repeats DFUNCTION from Base::Run"):
        resolve_module_export_info("Consumer", {"Child.h": derived}, changed)


def test_conditional_members_and_inactive_parents(tmp_path, monkeypatch):
    variant = config.DurinRuntimeVariantConfig("DataOnly", False, True, "Engine")
    monkeypatch.setattr(config, "get_runtime_variant_config", lambda *args: variant)
    result = export(tmp_path, r"""
const char* raw = R"tag(
#if UNKNOWN
)tag";
#if DURIN_WITH_EDITOR
#if 0
#else
DSTRUCT() struct Hidden {};
#endif
#else
/* prefix */ #if /* flag */ DURIN_WITH_EDITORONLY_DATA // retained
#ifdef DURIN_WITH_EDITOR
DCLASS() class Visible {
#ifndef _DHT_PARSER
    DFUNCTION() void Hidden();
#else
    DFUNCTION() void Run();
#endif
};
#endif
#endif
#endif
""")
    assert list(result) == ["Visible"]
    assert [(f["Name"], f["Line"]) for f in result["Visible"].Functions] == [("Run", 17)]


@pytest.mark.parametrize("tail", [
    "#if 0\n#elifdef _DHT_PARSER\n#endif", "#if 0\n#elifndef _WIN32\n#endif",
    "#if 1", "#endif", "#else", "#if 1\n#else\n#else\n#endif",
    "#if 1\n#endif extra", "#undef _DHT_PARSER",
    "#if 1 \\\n && 1\n#endif", "#if 1 /* comment */ && 0\nDCLASS() class B {};\n#endif",
])
def test_unsupported_directives_discard_partial_results(tmp_path, tail):
    with pytest.raises(ValueError, match="line|continuation"):
        export(tmp_path, "DSTRUCT() struct First {};\n" + tail)


@pytest.mark.parametrize("call", [
    "ENUM_CLASS_FLAGS(EFlags);",
    "DECLARE_MULTICAST_DELEGATE_OneParam(FChanged, const Types::Value&)",
    "MY_MACRO /* gap */ (Outer((1 + 2), {3, 4}), /* ) */ [i] { return i; }); // trailing",
    'CUSTOM(R"tag(DCLASS() ))tag", "DFUNCTION()", /* GENERATED_BODY() */ 7)',
    "MULTILINE(\n    Nested(a, b),\n    Other(c))",
])
def test_standalone_macro_preserves_declarations(tmp_path, call):
    source = f"""
namespace Example {{
    DSTRUCT() struct Before {{}};
    {call}
#if 1
    // Keep the next annotation attached.
    DCLASS() class After {{
        GENERATED_BODY()
        {call}
        SECOND_MACRO()
        DFUNCTION() void Run();
    }};
#endif
}}
"""
    symbols, info = export_and_reflect(tmp_path, source)
    assert set(symbols) == {"Example::Before", "Example::After"}
    method, = symbols["Example::After"].Functions
    assert method["Line"] == source[:source.index("DFUNCTION() void")].count("\n") + 1
    assert info.classes[0].functions[0].name == "Run"


def test_opaque_calls_preserve_surrounding_symbols(tmp_path):
    raw = export(tmp_path, """
        DSTRUCT() struct Before {};
        UNKNOWN_MACRO(EFlags) + More;
        struct Outer { UNKNOWN_MACRO(EFlags); };
        int value = UNKNOWN_MACRO(EFlags);
        UNKNOWN_MACRO(EFlags); DSTRUCT() struct SameLine {};
    """)
    assert set(raw) == {"Before", "SameLine"}


@pytest.mark.parametrize("primary", ["Types::Base", "::Types::Base"])
def test_only_first_base_contributes_reflection(tmp_path, primary):
    from durin_header_tool.model.export_info import visible_functions

    symbols, parsed = export_and_reflect(tmp_path, f"""
namespace Types {{
    DCLASS() class Base {{ GENERATED_BODY() DFUNCTION() virtual void Run(); }};
    DCLASS() class Other {{ GENERATED_BODY() DFUNCTION() void Extra(); }};
}}
namespace Child {{
    DCLASS()
    // Marker ownership survives intervening comments.
    class FIXTURE_API Derived final :
        public {primary},
        protected Types::Other,
        private Native::Interface<int>,
        public virtual Third {{
        GENERATED_BODY()
        DFUNCTION() void Local();
    }};
}}
""")
    derived = symbols["Child::Derived"]
    assert derived.BaseQualifiedName == "Types::Base"
    assert set(visible_functions(derived, symbols)) == {"Run", "Local"}
    assert parsed.classes[-1].base_qualified_name == "Types::Base"


@pytest.mark.parametrize("primary", ["Missing", "Alias", "virtual Missing", "/* { */ Missing"])
def test_missing_primary_never_promotes_secondary(tmp_path, primary):
    source = f"""
DCLASS() class Other {{ GENERATED_BODY() }};
using Alias = Other;
DCLASS() class Derived : public {primary}, public Other {{ GENERATED_BODY() }};
"""
    expected = "Alias" if primary == "Alias" else "Missing"
    with probe_header(tmp_path, source) as header:
        raw = read_exports("Fixture", header)
        assert raw["Derived"].BaseQualifiedName == expected
        with pytest.raises(ValueError, match=expected):
            resolve_module_export_info("Fixture", {header: raw}, {})
        with pytest.raises(ValueError, match=expected):
            parse_reflection_header("Fixture", header, exported_symbols=raw)


def test_native_struct_base_and_inline_method(tmp_path):
    raw = export(tmp_path, """
DSTRUCT() struct Tick final : public NativeTick { GENERATED_BODY() };
DCLASS() class Mesh : public Object, public Collision {
    GENERATED_BODY()
    DFUNCTION() auto Size() const -> float { if (Ready) { return SizeValue; } return 0; }
    void Reset(int);
    void Helper() { SOME_CALL(x); Reset(1); }
    DFUNCTION() void Reset() noexcept;
};
""")
    assert not raw["Tick"].BaseQualifiedName
    assert raw["Mesh"].BaseQualifiedName == "Object"
    assert [f["Name"] for f in raw["Mesh"].Functions] == ["Size", "Reset"]


def test_primary_base_alone_controls_reannotation(tmp_path):
    for first, second in [("Base", "Other"), ("Other", "Base")]:
        raw = export(tmp_path, f"""
DCLASS() class Base {{ DFUNCTION() virtual void Run(); }};
DCLASS() class Other {{}};
DCLASS() class Derived : public {first}, public {second} {{ DFUNCTION() void Run() override; }};
""")
        if first == "Base":
            with pytest.raises(ValueError, match="Derived::Run repeats DFUNCTION from Base::Run"):
                resolve_module_export_info("Fixture", {"Types.h": raw}, {})
        else:
            resolve_module_export_info("Fixture", {"Types.h": raw}, {})


def test_mirror_declarations_exist_only_in_export(tmp_path):
    path = config.DURIN_ENGINE_PROJECT_DIR / "Source/Runtime/CoreDObject/Public/DObject/MirrorExportTypes.h"
    with probe_header(tmp_path, path.read_text(encoding="utf-8")) as header:
        raw = read_exports("Fixture", header)
        info = parse_reflection_header("Fixture", header)
    assert {name: symbol.BaseQualifiedName for name, symbol in raw.items()} == {
        "Durin::DObject": "",
        "Durin::DType": "DObject",
        "Durin::DStructBase": "DType",
        "Durin::DClass": "DStructBase",
        "Durin::DStruct": "DStructBase",
        "Durin::DFunction": "DStructBase",
        "Durin::DEnum": "DType",
    }
    assert all(symbol.Kind == "class" for symbol in raw.values())
    assert not (info.classes or info.enums or info.structs)


def test_same_line_owners_share_active_scopes_and_marker_positions(tmp_path):
    symbols, info = export_and_reflect(tmp_path, """
namespace Root { inline namespace V1 {
DSTRUCT() struct First {}; DSTRUCT() struct Second { GENERATED_BODY()
#if 0
    DPROPERTY(BadFlag) int Hidden;
#endif
    NATIVE_MACRO(Noise)
    DPROPERTY() int32 Value;
};
} }
""")
    assert set(symbols) == {item.qualified_name for item in info.structs}
    first, second = info.structs
    assert first.generated_body_line == 0 and second.generated_body_line == 3
    assert second.namespace_path == symbols["Root::V1::Second"].NamespacePath
    assert second.namespace_path[-1].is_inline
    assert [p.name for p in second.properties] == ["Value"]


def test_mirror_and_regular_declaration_share_active_source(tmp_path):
    source = """#ifdef _DHT_PARSER
#define LOCAL_FEATURE 1
DCLASS(ExportOnly) class ABase {};
DCLASS() class AChild : public ABase {
    GENERATED_BODY()
};
#endif
"""
    symbols, info = export_and_reflect(tmp_path, source)
    assert set(symbols) == {"ABase", "AChild"}
    child, = info.classes
    assert child.base_qualified_name == "ABase"
    assert child.generated_body_line == 5
