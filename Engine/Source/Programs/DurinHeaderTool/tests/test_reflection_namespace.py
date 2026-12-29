import pytest

from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
from durin_header_tool.resolver.reflection_resolver import resolve_symbol
from durin_header_tool.writers.reflection_header_writer import generate_header_content
from durin_header_tool.writers.reflection_source_writer import generate_cpp_content
from reflection_test_support import exported_symbol, parse_header


class TestNamespaceAwareResolution:
    @pytest.fixture
    def symbols(self):
        values = (
            exported_symbol("Durin::AActor"), exported_symbol("Other::AActor"),
            exported_symbol("Durin::Gameplay::APawn"),
            exported_symbol("Durin::Gameplay::FData", "struct"),
            exported_symbol("Other::FData", "struct"),
            exported_symbol("Durin::Gameplay::EMode", "enum"),
            exported_symbol("Other::EMode", "enum"),
        )
        return {symbol.QualifiedName: symbol for symbol in values}

    @pytest.mark.parametrize(
        ("spelling", "namespace", "expected"),
        [
            ("AActor", "Durin::Gameplay", "Durin::AActor"),
            ("APawn", "Durin::Gameplay", "Durin::Gameplay::APawn"),
            ("Gameplay::APawn", "Durin::Sandbox", "Durin::Gameplay::APawn"),
            ("Durin::Gameplay::APawn", "Durin::Sandbox", "Durin::Gameplay::APawn"),
            ("::Durin::Gameplay::APawn", "Other", "Durin::Gameplay::APawn"),
        ],
    )
    def test_lexical_candidate_chain(self, symbols, spelling, namespace, expected):
        assert resolve_symbol(
            spelling, symbols, declaring_namespace=namespace, kinds=("class",)
        ).qualified_name == expected

    def test_unrelated_unique_name_is_not_visible(self, symbols):
        symbol = exported_symbol("Unrelated::AUnique")
        symbols[symbol.QualifiedName] = symbol
        resolution = resolve_symbol(
            "AUnique", symbols, declaring_namespace="Durin::Gameplay", kinds=("class",)
        )
        assert not resolution.resolved
        assert resolution.candidates == ("Unrelated::AUnique",)

    def test_kind_filtering_and_order_independence(self, symbols):
        wrong_kind = exported_symbol("Durin::Gameplay::AActor", "struct")
        symbols[wrong_kind.QualifiedName] = wrong_kind
        expected = resolve_symbol(
            "AActor", symbols, declaring_namespace="Durin::Gameplay", kinds=("class",)
        )
        actual = resolve_symbol(
            "AActor", dict(reversed(tuple(symbols.items()))),
            declaring_namespace="Durin::Gameplay", kinds=("class",),
        )
        assert actual == expected
        assert actual.qualified_name == "Durin::AActor"

    @staticmethod
    def parse_items(tmp_path, symbols, spelling):
        source = ("namespace Durin::Gameplay { DCLASS() class AOwner { GENERATED_BODY() "
                  f"DPROPERTY() {spelling} Items; " + "}; }")
        return parse_header(tmp_path, source, symbols)

    def test_nested_container_inherits_declaring_namespace(self, tmp_path, symbols):
        info = self.parse_items(tmp_path, symbols, "std::unordered_map<EMode, std::vector<FData>>")
        prop, = info.classes[0].properties
        assert prop.value_type.arguments[0].target == "Durin::Gameplay::EMode"
        assert prop.value_type.arguments[1].arguments[0].target == "Durin::Gameplay::FData"

    @pytest.mark.parametrize("argument, expected", [
        ("AActor*", "Durin::AActor"),
        ("TObjectPtr<AActor>", "Durin::AActor"),
        ("TSoftObjectPtr<::Other::AActor>", "Other::AActor"),
        ("TWeakObjectPtr<AActor>", "Durin::AActor"),
    ])
    def test_nested_object_types_resolve_in_declaring_scope(self, tmp_path, symbols, argument, expected):
        spelling = f"std::vector<std::unordered_map<EMode, std::vector<{argument}>>>"
        info = self.parse_items(tmp_path, symbols, spelling)
        prop, = info.classes[0].properties
        assert prop.value_type.arguments[0].arguments[1].arguments[0].target == expected

    def test_global_property_target_is_not_rebound_to_nearer_symbol(self, tmp_path, symbols):
        symbols["APawn"] = exported_symbol("APawn")
        info = self.parse_items(tmp_path, symbols, "std::vector<TObjectPtr<::APawn>>")
        prop, = info.classes[0].properties
        assert prop.value_type.arguments[0].target == "APawn"
        assert prop.value_type.cpp(field=True) == "std::vector<Durin::TObjectPtr<::APawn>>"


class TestReflectionNamespaceIntegration:
    def test_namespace_scoped_symbols_preserve_underscores_inline_and_global_scope(self, tmp_path):
        header_info = parse_header(tmp_path, """
            DSTRUCT() struct F_Global_Value { GENERATED_BODY() };
            namespace A_B { DCLASS() class C { GENERATED_BODY() }; }
            namespace A { DCLASS() class B_C { GENERATED_BODY() }; }
            namespace Root_Name { inline namespace V_1 {
                DSTRUCT() struct F_Row_Value { GENERATED_BODY() };
            } }
        """)
        assert {item.qualified_name for item in header_info.classes} == {"A_B::C", "A::B_C"}
        assert {item.qualified_name for item in header_info.structs} == {"F_Global_Value", "Root_Name::V_1::F_Row_Value"}

        generated_header = generate_header_content(header_info)
        generated_source = generate_cpp_content(header_info, {})
        assert "inline namespace V_1" in generated_header
        assert "inline namespace V_1" in generated_source

    def test_anonymous_namespace_reflection_is_rejected_before_generation(self, tmp_path):
        with pytest.raises(ValueError, match="cannot be declared in an anonymous namespace"):
            parse_header(tmp_path, "namespace { DSTRUCT() struct FHidden { GENERATED_BODY() }; }")

    def test_module_export_resolves_cold_same_module_base(self):
        base = exported_symbol("Fixture::ABase")
        derived = exported_symbol("Fixture::ADerived", BaseQualifiedName="ABase")
        for order in ((base, derived), (derived, base)):
            exports = resolve_module_export_info(
                "Fixture", {item.Header: {item.QualifiedName: item} for item in order}, {},
            )
            assert exports.Symbols[derived.QualifiedName].BaseQualifiedName == base.QualifiedName

    def test_same_short_name_in_different_namespaces_uses_local_class_source(self, tmp_path):
        header_info = parse_header(tmp_path, """namespace Alpha {
            DCLASS() class FItem {
                GENERATED_BODY()
                DPROPERTY() int32 First;
            };
        }
        namespace Beta {
            DCLASS() class FItem {
                GENERATED_BODY()
                DPROPERTY() float Second;
            };
        }""")

        classes = {class_info.qualified_name: class_info for class_info in header_info.classes}
        assert classes["Alpha::FItem"].generated_body_line == 3
        assert classes["Beta::FItem"].generated_body_line == 9
        assert [prop.name for prop in classes["Alpha::FItem"].properties] == ["First"]
        assert [prop.name for prop in classes["Beta::FItem"].properties] == ["Second"]
