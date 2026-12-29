from reflection_test_support import parse_header
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content


def test_enum_display_names_and_escaped_cpp_literals(tmp_path):
    header = parse_header(tmp_path, r"""
        namespace Fixture {
            DENUM(DisplayName="Editor \"Mode\"", LegacyNames="Legacy::EMode")
            enum class EMode : int {
                Disabled DMETA(DisplayName="C:\\Mode") = -1,
                URLValue,
                Final DMETA(DisplayName="Final (Ready)") = 7,
            };
            DENUM() enum ELegacy : unsigned char { First, Second = 4 };
        }
    """)
    mode, legacy = header.enums
    assert mode.is_scoped and mode.display_name == 'Editor "Mode"'
    assert [(item.name, item.display_name) for item in mode.values] == [
        ("Disabled", r"C:\Mode"), ("URLValue", ""), ("Final", "Final (Ready)"),
    ]
    assert not legacy.is_scoped and not legacy.display_name
    content = generate_cpp_content(header, {})
    assert r'"Editor \"Mode\""' in content
    assert r'"C:\\Mode"' in content
    assert '"Legacy::EMode"' in content


def test_type_and_property_names_survive_generation(tmp_path):
    header = parse_header(tmp_path, """
        namespace Fixture {
            DCLASS(DisplayName="Sample Actor", DefaultObjectName="SampleActor",
                   LegacyNames="Legacy::Actor;Older::Actor")
            class AActor {
                GENERATED_BODY()
                DPROPERTY(LegacyNames="OldValue;OlderValue") float Value;
            };
            DSTRUCT(LegacyNames="Legacy::FPoint")
            struct FPoint { GENERATED_BODY() };
        }
    """)
    content = generate_cpp_content(header, {})
    for name in (
        "/Cpp/Fixture", "Fixture::AActor", "Sample Actor", "SampleActor",
        "Legacy::Actor", "Older::Actor", "OldValue", "OlderValue", "Fixture::FPoint", "Legacy::FPoint",
    ):
        assert f'"{name}"' in content


def test_class_capabilities_are_independent(tmp_path):
    header = parse_header(tmp_path, """
        DCLASS(Abstract, AsyncConstruct, AsyncRestore)
        class ABase { GENERATED_BODY() };
        DCLASS(AsyncRestore, AsyncValidate, AsyncPostLoad)
        class AChild : public ABase { GENERATED_BODY() };
        DCLASS(NoClassDefaultObject)
        class AInfrastructure { GENERATED_BODY() };
    """)
    base, child, infrastructure = header.classes
    assert base.is_abstract and not child.is_abstract
    assert set(base.class_flags) == {"Abstract", "AsyncConstruct", "AsyncRestore"}
    assert set(child.class_flags) == {"AsyncRestore", "AsyncValidate", "AsyncPostLoad"}
    assert set(infrastructure.class_flags) == {"NoClassDefaultObject"}
