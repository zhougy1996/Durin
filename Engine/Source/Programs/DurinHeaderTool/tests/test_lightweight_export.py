"""Export grammar and consistency with full Reflection."""
from pathlib import Path
import sys

import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from durin_header_tool import config
from durin_header_tool.extractors.export_symbol_extractor import extract_header_export_symbols
from durin_header_tool.parser.reflection_parser import parse_reflection_header


@pytest.fixture
def compare(tmp_path, monkeypatch):
    header = "Public/Types.h"
    module = config.DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=[header])
    monkeypatch.setattr(config, "get_module_config", lambda name: module)
    monkeypatch.setattr(config, "collect_all_dependent_modules", lambda name: set())
    path = tmp_path / header
    path.parent.mkdir()

    def check(source, *, error=None, reflection_error=None):
        path.write_text(source, encoding="utf-8")
        if error:
            with pytest.raises(ValueError, match=error) as caught:
                extract_header_export_symbols("Fixture", header)
            assert header in str(caught.value)
            return
        actual = extract_header_export_symbols("Fixture", header)
        if reflection_error:
            with pytest.raises(ValueError, match=reflection_error):
                parse_reflection_header("Fixture", header, exported_symbols=actual)
        return actual

    return check


def test_direct_declarations(compare):
    result = compare(r'''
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


def test_empty_projection(compare):
    assert compare(r'''
// DFUNCTION() }
const char* text = "DSTRUCT() struct False {};";
const char* raw = R"xyz(DENUM() enum class E { Bad }; })xyz";
/* DCLASS() class Ghost { }; */
''') == {}


@pytest.mark.parametrize("tail", [
    "#define EXTRA 1",
    "DCLASS() class B : public C, virtual public D {};",
    "namespace X {DCLASS() class A : public B {};} namespace Y {DCLASS() class A : public C {};}",
    "DCLASS() class B { DFUNCTION() void Run() noexcept; };",
    "using namespace Foo;",
])
def test_unrelated_declarations_preserve_symbols(compare, tail):
    result = compare("DSTRUCT() struct First {};\n" + tail)
    assert "First" in result


@pytest.mark.parametrize("tail", [
    "DCLASS() class B : public TBase<Foo> {};",
    "struct Wrapper { DSTRUCT() struct Nested {}; };",
    "DENUM() enum Unknown : ExternalType { Zero };",
    "DCLASS() class B {",
])
def test_invalid_marker_stops_export(compare, tail):
    compare("DSTRUCT() struct First {};\n" + tail, error="line 2")


@pytest.mark.parametrize("source, error", [
    ("#if NO_SUCH_MACRO\nDCLASS() class A {};\n#endif", "NO_SUCH_MACRO"),
    ("namespace { DSTRUCT() struct Hidden {}; }", "anonymous namespace"),
    ("DCLASS() class A { template<class T> DFUNCTION() void Run(T Value); };", "unsupported native"),
    ("DCLASS() class A { static DFUNCTION() void Run(); };", "unsupported native"),
    ("DCLASS() class A { DFUNCTION() void A(); };", "requires a supported method"),
    ("DCLASS() class A { DFUNCTION() void Run(unsigned int); };", "unsupported native"),
])
def test_error_phase_and_location(compare, source, error):
    compare(source, error=error)


def test_direct_method_signatures(compare):
    result = compare('''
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
    assert "MakeCount" not in str(get)


def test_changed_dependency_checks_reannotation(compare):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info

    derived = compare("DCLASS() class Child : public Base { DFUNCTION() void Run() override; };")
    base = compare("DCLASS() class Base {};")
    resolve_module_export_info("Consumer", {"Child.h": derived}, base)
    changed = compare("DCLASS() class Base { DFUNCTION() virtual void Run(); };")
    with pytest.raises(ValueError, match="Child::Run repeats DFUNCTION from Base::Run"):
        resolve_module_export_info("Consumer", {"Child.h": derived}, changed)


def test_method_contract(compare):
    compare("DCLASS() class A { DFUNCTION() void Run(); void Run(int); };")
    compare("DSTRUCT() struct S { DFUNCTION() void Bad(); };", error="not supported on DSTRUCT")
    compare("DCLASS() class A { DFUNCTION() static void Run(); };", error="unsupported native")


@pytest.mark.parametrize("target", ["Win64", "MacOS", "Linux"])
@pytest.mark.parametrize("variant,expected", [("DurinEditor", "Editor"), ("DurinGame", "Game")])
def test_platform_independent_reflection(compare, monkeypatch, target, variant, expected):
    monkeypatch.setattr(config, "ARCH", target)
    monkeypatch.setattr(config, "RUNTIME_VARIANT", variant)
    result = compare("""
#if defined(__linux__)
struct LinuxOnly {};
#elif defined(__APPLE__)
struct MacOnly {};
#else
struct Other {};
#endif
#if DURIN_WITH_EDITOR
DSTRUCT() struct Editor {};
#else
DSTRUCT() struct Game {};
#endif
""")
    info = parse_reflection_header("Fixture", "Public/Types.h")
    assert [item.qualified_name for item in info.structs] == [expected]
    assert list(result) == [expected]


@pytest.mark.parametrize("source, error", [
    ("DCLASS(BadFlag) class A {};", "BadFlag"),
    ("DSTRUCT(Bad) struct S {};", "DSTRUCT at line"),
    ("DENUM(Bad) enum class E { One };", "DENUM at line"),
    ("DENUM() enum class E { One DMETA(Bad) };", "DMETA at line"),
    ("DMETA() int Bad;", "enumerator"),
    ("DCLASS() class A { DFUNCTION(Bad) void Run(); };", "unsupported function specifier"),
    ("DCLASS() class A { DFUNCTION(ScriptName=123) void Run(); };", "quoted identifier"),
    ("DSTRUCT() struct S { DPROPERTY(BadFlag) int32 X; };", "BadFlag"),
    ("DCLASS() class A { DPROPERTY(ScriptReadWrite) int32 X; };", "requires Edit"),
    ("DCLASS() class A { DPROPERTY(Deprecated) int32 X; };", "DHT-DEPR003"),
    ("DSTRUCT() struct S { DPROPERTY() std::vector<bool> Bits; };", "DHT-CONT002"),
])
@pytest.mark.parametrize("conditional", [False, True])
def test_metadata_is_checked_only_in_reflection(compare, source, error, conditional):
    if conditional:
        source = f"#if DURIN_WITH_EDITOR\n{source}\n#endif\n"
    compare(source, reflection_error=error)


def test_complex_metadata_and_fields_do_not_require_clang(compare):
    result = compare("""
    DENUM() enum class EMode { Active DMETA(DisplayName="Active") };
    DCLASS(Abstract) class A {
        GENERATED_BODY()
        DPROPERTY(Edit, ClampMin="0", ClampMax="100") float Speed;
        DPROPERTY(Transient) std::vector<TWeakObjectPtr<A>> Children;
        DFUNCTION(ScriptCallable, DisplayName="Run")
        void Run();
    };
    """)
    assert result["A"].Functions[0]["Name"] == "Run"
    assert result["A"].Functions[0]["Line"] == 8


def test_conditional_members_and_inactive_parents(compare, monkeypatch):
    variant = config.DurinRuntimeVariantConfig("DataOnly", False, True, "Engine")
    monkeypatch.setattr(config, "get_runtime_variant_config", lambda *args: variant)
    result = compare(r"""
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
    assert compare("#if 0\nDSTRUCT() struct Hidden {};\n#endif") == {}
    assert compare("#if 0\n#if UNKNOWN\nDCLASS() class Hidden {};\n#endif\n#endif") == {}


@pytest.mark.parametrize("tail", [
    "#if 0\n#elifdef _DHT_PARSER\n#endif", "#if 0\n#elifndef _WIN32\n#endif",
    "#if 1", "#endif", "#else", "#if 1\n#else\n#else\n#endif",
    "#if 1\n#endif extra", "#undef _DHT_PARSER",
    "#if 1 \\\n && 1\n#endif", "#if 1 /* comment */ && 0\nDCLASS() class B {};\n#endif",
])
def test_unsupported_directives_discard_partial_results(compare, tail):
    compare("DSTRUCT() struct First {};\n" + tail, error="line|continuation")


@pytest.mark.parametrize("variant", ["DurinEditor", "DurinGame"])
@pytest.mark.parametrize("relative", [
    "Engine/Public/Asset/AssetImportData.h",
    "Engine/Public/Asset/SceneAssetImportData.h",
    "Engine/Public/StaticMesh/StaticMeshSource.h",
    "Engine/Public/Texture/TextureSource.h",
    "Engine/Public/Texture/VolumeTextureData.h",
    "CoreDObject/Public/DObject/MirrorExportTypes.h",
    "Engine/Public/Components/LightComponent.h",
])
def test_workspace_conditionals(compare, monkeypatch, variant, relative):
    monkeypatch.setattr(config, "RUNTIME_VARIANT", variant)
    path = config.DURIN_ENGINE_PROJECT_DIR / "Source/Runtime" / relative
    source = path.read_text(encoding="utf-8")
    compare(source.replace("ENGINE_API", "FIXTURE_API").replace("COREDOBJECT_API", "FIXTURE_API"))


@pytest.mark.parametrize("call", [
    "ENUM_CLASS_FLAGS(EFlags);",
    "DECLARE_MULTICAST_DELEGATE(FChanged)",
    "DECLARE_MULTICAST_DELEGATE_OneParam(FChanged, const Types::Value&)",
    "UNKNOWN_MACRO()",
    "MY_MACRO /* gap */ (Outer((1 + 2), {3, 4}), /* ) */ [i] { return i; }); // trailing",
    'CUSTOM(R"tag(DCLASS() ))tag", "DFUNCTION()", /* GENERATED_BODY() */ 7)',
    "MULTILINE(\n    Nested(a, b),\n    Other(c))",
])
def test_standalone_macro_preserves_declarations(compare, call):
    source = f"""
namespace Example {{
    DSTRUCT() struct Before {{}};
    {call}
    // Keep the next annotation attached.
    DCLASS() class After {{
        GENERATED_BODY()
        {call}
        DFUNCTION() void Run();
    }};
}}
"""
    raw = compare(source)
    assert set(raw) == {"Example::Before", "Example::After"}
    assert raw["Example::After"].Functions[0]["Line"] == source[:source.index("DFUNCTION() void")].count("\n") + 1
    parsed = parse_reflection_header("Fixture", "Public/Types.h", exported_symbols=raw)
    assert parsed.classes[0].functions[0].name == "Run"


@pytest.mark.parametrize("call", [
    "UNKNOWN_MACRO(EFlags); DSTRUCT() struct SameLine {};",
    "UNKNOWN_MACRO(EFlags) + More;",
    "struct Outer { UNKNOWN_MACRO(EFlags); };",
    "int value = UNKNOWN_MACRO(EFlags);",
])
def test_unknown_calls_are_opaque(compare, call):
    result = compare("DSTRUCT() struct Before {};\n" + call)
    assert "Before" in result
    assert ("SameLine" in result) == ("SameLine" in call)


@pytest.mark.parametrize("call", [
    "UNKNOWN_MACRO(EFlags",
    "UNKNOWN_MACRO([value})",
    "UNKNOWN_MACRO(DSTRUCT() struct Hidden {});",
    "UNKNOWN_MACRO(Outer(DCLASS() class Hidden {}));",
])
def test_invalid_macro_boundaries(compare, call):
    compare("DSTRUCT() struct Before {};\n" + call, error="line 2")


def test_macro_before_conditional_marker(compare):
    raw = compare("""
SOME_UNKNOWN_MACRO(Foo, Bar)
#if 1
DCLASS() class After {
    GENERATED_BODY()
    FIRST_MACRO()
    SECOND_MACRO()
    DFUNCTION() void Run();
};
#endif
""")
    assert raw["After"].Functions[0]["Name"] == "Run"


def test_local_macro_prefix_is_checked_in_reflection(compare):
    compare("""
#define LOCAL_PREFIX() static
DCLASS() class Owner {
    LOCAL_PREFIX()
    DFUNCTION() void Run();
};
""", reflection_error="unsupported native")


def test_member_macro_does_not_swallow_static_prefix(compare):
    compare("""
DCLASS() class Owner {
    SOME_MACRO();
    static DFUNCTION() void Run();
};
""", error="unsupported native")


def test_macro_cannot_hide_function_marker(compare):
    compare("DECLARE_MULTICAST_DELEGATE(DFUNCTION());", error="unexpected DFUNCTION")


@pytest.mark.parametrize("primary", ["Types::Base", "::Types::Base"])
def test_only_first_base_contributes_reflection(compare, primary):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
    from durin_header_tool.model.export_info import visible_functions

    raw = compare(f"""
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
        private Native::Interface,
        public Third,
        public Fourth,
        public Fifth,
        public Sixth {{
        GENERATED_BODY()
        DFUNCTION() void Local();
    }};
}}
""")
    assert raw["Child::Derived"].BaseQualifiedName == primary
    symbols = resolve_module_export_info("Fixture", {"Types.h": raw}, {}).Symbols
    derived = symbols["Child::Derived"]
    assert derived.BaseQualifiedName == "Types::Base"
    assert set(visible_functions(derived, symbols)) == {"Run", "Local"}
    parsed = parse_reflection_header("Fixture", "Public/Types.h", exported_symbols=symbols)
    assert parsed.classes[-1].base_qualified_name == "Types::Base"


@pytest.mark.parametrize("primary", ["Missing", "Alias", "virtual Missing", "/* { */ Missing"])
def test_missing_primary_never_promotes_secondary(compare, primary):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
    from durin_header_tool.resolver.reflection_resolver import resolve_header_symbols

    raw = compare(f"""
DCLASS() class Other {{ GENERATED_BODY() }};
using Alias = Other;
DCLASS() class Derived : public {primary}, public Other {{ GENERATED_BODY() }};
""")
    expected = "Alias" if primary == "Alias" else "Missing"
    assert raw["Derived"].BaseQualifiedName == expected
    with pytest.raises(ValueError, match=expected):
        resolve_module_export_info("Fixture", {"Types.h": raw}, {})
    parsed = parse_reflection_header("Fixture", "Public/Types.h", exported_symbols=raw)
    with pytest.raises(ValueError, match=expected):
        resolve_header_symbols(parsed, raw)


@pytest.mark.parametrize("declaration", [
    "class Derived : public Base, public Template<int> {};",
    "class Derived : public Base, public virtual Interface {};",
    "class Derived : public Base, public Interface { DFUNCTION() void Run() noexcept; };",
])
def test_complex_secondary_or_method_keeps_primary(compare, declaration):
    raw = compare("DCLASS() " + declaration)
    assert raw["Derived"].BaseQualifiedName == "Base"


def test_native_struct_base_and_inline_method(compare):
    raw = compare("""
DSTRUCT() struct Tick final : public NativeTick { GENERATED_BODY() };
DCLASS() class Mesh : public Object, public Collision {
    GENERATED_BODY()
    DFUNCTION() auto Size() const -> float { if (Ready) { return SizeValue; } return 0; }
    DFUNCTION() void Reset();
};
""")
    assert not raw["Tick"].BaseQualifiedName
    assert raw["Mesh"].BaseQualifiedName == "Object"
    assert [f["Name"] for f in raw["Mesh"].Functions] == ["Size", "Reset"]


def test_primary_base_alone_controls_reannotation(compare):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info

    for first, second in [("Base", "Other"), ("Other", "Base")]:
        raw = compare(f"""
DCLASS() class Base {{ DFUNCTION() virtual void Run(); }};
DCLASS() class Other {{}};
DCLASS() class Derived : public {first}, public {second} {{ DFUNCTION() void Run() override; }};
""")
        if first == "Base":
            with pytest.raises(ValueError, match="Derived::Run repeats DFUNCTION from Base::Run"):
                resolve_module_export_info("Fixture", {"Types.h": raw}, {})
        else:
            resolve_module_export_info("Fixture", {"Types.h": raw}, {})


def test_editor_actor_subsystem_all_methods_are_direct(compare):
    path = config.DURIN_ENGINE_PROJECT_DIR / "Source/Editor/DurinEd/Public/Actors/EditorActorSubsystem.h"
    raw = compare(path.read_text(encoding="utf-8").replace("DURINED_API", "FIXTURE_API"))
    methods = {f["Name"]: f["Signature"] for f in raw["Durin::DEditorActorSubsystem"].Functions}
    actors = methods["ScriptGetAllLevelActors"].result
    assert actors.kind == "Array" and actors.arguments[0].kind == "ObjectPtr"
    assert actors.arguments[0].target == "AActor"
    assert methods["ScriptDuplicateActors"].result == actors
    assert methods["ScriptDestroyActors"].parameters[1] == (actors, "ConstReference")


@pytest.mark.parametrize("cpp", [
    "std::vector<TObjectPtr<Actor>>",
    "std::unordered_map<std::string, std::vector<Durin::TWeakObjectPtr<Actor>>>",
    "std::vector<std::unordered_map<int, TSoftObjectPtr<Actor> > >",
    "std::vector<std::vector<std::vector<std::vector<TObjectPtr<Actor>>>>>",
])
def test_composite_function_types_share_export_and_reflection_schema(compare, cpp):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info

    raw = compare(f"""
namespace Durin {{
DCLASS() class Actor {{ GENERATED_BODY() }};
DCLASS() class Owner {{
    GENERATED_BODY()
    DFUNCTION() {cpp} Echo(const {cpp}& Input, {cpp}& Output, int Count = 1);
    DFUNCTION() auto Read() const -> {cpp};
}};
}}
""")
    symbols = resolve_module_export_info("Fixture", {"Public/Types.h": raw}, {}).Symbols
    echo, read = [f["Signature"] for f in symbols["Durin::Owner"].Functions]
    assert echo.result == read.result
    assert echo.parameters[:2] == ((echo.result, "ConstReference"), (echo.result, "Reference"))
    parsed = parse_reflection_header("Fixture", "Public/Types.h", exported_symbols=symbols)
    assert [f.signature for f in parsed.classes[-1].functions] == [echo, read]


@pytest.mark.parametrize("cpp", [
    "std::vector<bool>", "std::vector<int, Allocator>", "std::unordered_map<int*, int>",
    "std::vector<int,>", "std::unordered_map<int, std::vector<int, >>",
    "std::vector<const Actor*>", "std::vector<std::vector<std::vector<std::vector<std::vector<int>>>>>",
])
def test_invalid_function_templates_preserve_diagnostic(compare, cpp):
    compare(f"DCLASS() class Owner {{ DFUNCTION() void Run({cpp} Value); }};", error="unsupported native")


def test_template_default_is_skipped(compare):
    compare("DCLASS() class Owner { DFUNCTION() void Run(int Value = Factory<int, int>(1, 2)); };")


def test_local_conditions_are_never_guessed(compare):
    compare("#define LOCAL 1\n#if LOCAL\nDSTRUCT() struct Item {};\n#endif", error="line 2")


def test_skip_unmarked_members_and_overloads(compare):
    raw = compare("""
DCLASS() class Owner {
    void Run(int);
    void Helper() { using namespace Example; SOME_CALL(x); Run(1); }
    DFUNCTION() void Run() noexcept;
};
""")
    assert [f["Name"] for f in raw["Owner"].Functions] == ["Run"]


def test_mirror_declarations_exist_only_in_export(compare):
    path = config.DURIN_ENGINE_PROJECT_DIR / "Source/Runtime/CoreDObject/Public/DObject/MirrorExportTypes.h"
    raw = compare(path.read_text(encoding="utf-8"))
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
    info = parse_reflection_header("Fixture", "Public/Types.h")
    assert not (info.classes or info.enums or info.structs)


def test_same_line_owners_share_active_scopes_and_marker_positions(compare):
    raw = compare("""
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
    info = parse_reflection_header("Fixture", "Public/Types.h")
    assert list(raw) == [item.qualified_name for item in info.structs]
    first, second = info.structs
    assert first.generated_body_line == 0 and second.generated_body_line == 3
    assert second.namespace_path == raw["Root::V1::Second"].NamespacePath
    assert second.namespace_path[-1].is_inline
    assert [p.name for p in second.properties] == ["Value"]


@pytest.mark.parametrize("marker", ["DCLASS()", "DPROPERTY()", "DFUNCTION()", "GENERATED_BODY()", "DMETA()"])
def test_platform_condition_has_same_diagnostic_in_both_phases(compare, marker):
    source = f"#ifdef _WIN32\n#else\n{marker}\n#endif"
    compare(source, error="line 1: #ifdef _WIN32.*at line 3")
    with pytest.raises(ValueError, match="line 1: #ifdef _WIN32.*at line 3"):
        parse_reflection_header("Fixture", "Public/Types.h")


def test_named_intrinsic_spellings_share_the_reflection_signature(compare):
    raw = compare("DCLASS() class Owner { DFUNCTION() unsigned int Read(signed char Input); };")
    signature = raw["Owner"].Functions[0]["Signature"]
    assert signature.result.kind == "UInt32"
    assert signature.parameters[0][0].kind == "Int8"


def test_mirror_and_regular_declaration_share_active_source(compare):
    source = """#ifdef _DHT_PARSER
#define LOCAL_FEATURE 1
DCLASS(ExportOnly) class ABase {};
DCLASS() class AChild : public ABase {
    GENERATED_BODY()
};
#endif
"""
    assert set(compare(source)) == {"ABase", "AChild"}
    child, = parse_reflection_header("Fixture", "Public/Types.h").classes
    assert child.generated_body_line == 5
    compare("DCLASS(ExportOnly) class A { int Field; };", error="empty mirror body")
    compare("DCLASS(ExportOnly, Abstract) class A {};", reflection_error="unsupported class specifier")
