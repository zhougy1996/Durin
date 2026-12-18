"""Differential checks against the Clang extractor, including fallback counts."""
from pathlib import Path
import sys

from clang.cindex import Index
import pytest

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from durin_header_tool import config
from durin_header_tool.extractors.export_symbol_extractor import _extract_with_clang, extract_header_export_symbols
from durin_header_tool.parser.reflection_parser import parse_reflection_header


@pytest.fixture
def compare(tmp_path, monkeypatch):
    header = "Public/Types.h"
    module = config.DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=[header])
    monkeypatch.setattr(config, "get_module_config", lambda name: module)
    monkeypatch.setattr(config, "collect_all_dependent_modules", lambda name: set())
    path = tmp_path / header
    path.parent.mkdir()
    parses = []
    original = Index.parse

    def counted(*args, **kwargs):
        parses.append(1)
        return original(*args, **kwargs)

    monkeypatch.setattr(Index, "parse", counted)

    def check(source, expected_parses, *, error=None, reflection_error=None):
        path.write_text(source, encoding="utf-8")
        if error:
            with pytest.raises(ValueError, match=error) as reference:
                _extract_with_clang("Fixture", header)
            parses.clear()
            with pytest.raises(ValueError) as actual:
                extract_header_export_symbols("Fixture", header)
            assert str(actual.value) == str(reference.value)
        else:
            reference = _extract_with_clang("Fixture", header)
            parses.clear()
            actual = extract_header_export_symbols("Fixture", header)
            assert actual == reference
        assert len(parses) == expected_parses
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
''', 0)
    assert len(result) == 6
    child = result["Durin::V1::AChild"]
    assert child.BaseQualifiedName == "External::ABase"
    assert child.NamespacePath[-1].is_inline
    assert result["Durin::V1::EMode"].UnderlyingType == "uint8"


def test_empty_is_not_fallback(compare):
    assert compare(r'''
// DFUNCTION() }
const char* text = "DSTRUCT() struct False {};";
const char* raw = R"xyz(DENUM() enum class E { Bad }; })xyz";
/* DCLASS() class Ghost { }; */
''', 0) == {}


@pytest.mark.parametrize("tail", [
    "#if 0\nDCLASS() class Hidden {};\n#endif",
    "#define EXTRA 1",
    "DCLASS() class B : public C, public D {};",
    "DCLASS() class B : public TBase<Foo> {};",
    "namespace X {DCLASS() class A : public B {};} namespace Y {DCLASS() class A : public C {};}",
    "DCLASS() class B { DFUNCTION() void Run() {} };",
    "struct Wrapper { DSTRUCT() struct Nested {}; };",
    "DENUM() enum Unknown : ExternalType { Zero };",
    "DCLASS() class B {",
])
def test_last_declaration_falls_back_once(compare, tail):
    result = compare("DSTRUCT() struct First {};\n" + tail, 1)
    assert "First" in result


@pytest.mark.parametrize("source, parses, error", [
    ("#if NO_SUCH_MACRO\n#endif", 0, "NO_SUCH_MACRO"),
    ("namespace { DSTRUCT() struct Hidden {}; }", 1, "anonymous namespace"),
    ("DCLASS() class A { template<class T> DFUNCTION() void Run(T Value); };", 1, "unsupported native"),
    ("DCLASS() class A { static DFUNCTION() void Run(); };", 1, "unsupported native"),
    ("DCLASS() class A { DFUNCTION() void A(); };", 1, "requires a supported method"),
    ("DCLASS() class A { DFUNCTION() void Run(unsigned int); };", 1, "unsupported native"),
])
def test_error_phase_and_location(compare, source, parses, error):
    compare(source, parses, error=error)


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
''', 0)
    get, run = result["Durin::A"].Functions
    assert get["Signature"].is_const and get["Line"] == 7
    assert run["Virtual"] and run["Final"]
    assert "MakeCount" not in str(get)


def test_changed_dependency_checks_reannotation(compare):
    from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info

    derived = compare("DCLASS() class Child : public Base { DFUNCTION() void Run() override; };", 0)
    base = compare("DCLASS() class Base {};", 0)
    resolve_module_export_info("Consumer", {"Child.h": derived}, base)
    changed = compare("DCLASS() class Base { DFUNCTION() virtual void Run(); };", 0)
    with pytest.raises(ValueError, match="Child::Run repeats DFUNCTION from Base::Run"):
        resolve_module_export_info("Consumer", {"Child.h": derived}, changed)


def test_method_fallback(compare):
    compare("DCLASS() class A { DFUNCTION() void Run(); void Run(int); };", 1)
    compare("DSTRUCT() struct S { DFUNCTION() void Bad(); };", 1, error="not supported on DSTRUCT")
    compare("DCLASS() class A { DFUNCTION() static void Run(); };", 1, error="unsupported native")


@pytest.mark.parametrize("target,variant,expected", [
    ("Win64", "DurinEditor", "Editor"),
    ("Win64", "DurinGame", "Game"),
    ("Linux", "DurinGame", "LinuxType"),
    ("MacOS", "DurinEditor", "MacType"),
])
def test_target_conditions_always_use_clang(compare, monkeypatch, target, variant, expected):
    monkeypatch.setattr(config, "ARCH", target)
    monkeypatch.setattr(config, "RUNTIME_VARIANT", variant)
    result = compare("""
#if defined(__linux__)
DSTRUCT() struct LinuxType {};
#elif defined(__APPLE__)
DSTRUCT() struct MacType {};
#elif DURIN_WITH_EDITOR
DSTRUCT() struct Editor {};
#else
DSTRUCT() struct Game {};
#endif
""", 1)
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
    compare(source, int(conditional), reflection_error=error)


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
    """, 0)
    assert result["A"].Functions[0]["Name"] == "Run"
    assert result["A"].Functions[0]["Line"] == 8
