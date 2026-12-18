import json
import re
import sys
import traceback
from pathlib import Path
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.extractors.export_symbol_extractor import (
    extract_header_export_symbols,
    resolve_module_export_info,
)
from durin_header_tool.generators import module_reflection_files_generator as reflection_generator
from durin_header_tool.generators.module_reflection_files_generator import (
    _write_reflection_files,
    make_new_reflection_state,
)
from durin_header_tool.model.export_info import (
    ExportedSymbolInfo,
    load_module_export_file,
    save_module_export_file,
)
from durin_header_tool.cache.phase_state import ReflectionPhaseState, save_reflection_phase_state
from durin_header_tool.model.reflection_info import (
    ReflectedEnumInfo,
    ReflectedEnumValueInfo,
)
from durin_header_tool.parser.reflection_parser import parse_reflection_header
from durin_header_tool.parser import property_parser, reflection_parser
from durin_header_tool.parser.reflection_parser import _file_id_for_header
from durin_header_tool.parser.annotation_parser import validate_annotations
from durin_header_tool.parser.source_context import HeaderSourceContext
from durin_header_tool.parser.preprocessor import parser_definitions
from durin_header_tool.resolver.reflection_resolver import (
    load_available_symbols,
    resolve_header_symbols,
    resolve_symbol,
)
from durin_header_tool.resolver import reflection_resolver
from durin_header_tool.writers.reflection_source_writer import (
    _enum_definitions,
    generate_cpp_content,
    generate_header_content,
)


from reflection_test_support import reflection_fixture


@pytest.mark.usefixtures("reflection_fixture")
class TestReflectionAnnotation:
    @pytest.mark.parametrize(
        ("source", "diagnostic"),
        [
            (
                'DPROPERTY(LegacyNames = OldName) int Value;',
                "LegacyNames requires a quoted semicolon-separated list",
            ),
            (
                'DPROPERTY(LegacyNames = "Owner::OldName") int Value;',
                "LegacyNames entries require unqualified C++ identifiers",
            ),
            (
                'DPROPERTY(LegacyNames = "OldName;OldName") int Value;',
                "duplicate LegacyNames entry 'OldName'",
            ),
            (
                'DPROPERTY(LegacyNames = "OldName", LegacyNames = "OlderName") int Value;',
                "duplicate LegacyNames metadata",
            ),
        ],
    )
    def test_invalid_property_legacy_names_have_deterministic_diagnostics(self, source, diagnostic):
        with pytest.raises(ValueError, match=re.escape(diagnostic)):
            validate_annotations(HeaderSourceContext(source))

    @pytest.mark.parametrize(
        ("source", "diagnostic"),
        [
            (
                'DENUM(DisplayName = "First", DisplayName = "Second") enum E { A };',
                "duplicate DisplayName metadata",
            ),
            (
                'DENUM(ToolTip = "No") enum E { A };',
                "unsupported metadata key 'ToolTip'",
            ),
            (
                'DENUM(PersistentName = "Legacy::E") enum E { A };',
                "unsupported metadata key 'PersistentName'",
            ),
            (
                'DENUM(DisplayName = Bare) enum E { A };',
                "DisplayName requires a quoted string",
            ),
            (
                'DENUM(DisplayName = "Broken) enum E { A };',
                "missing closing ')'",
            ),
            (
                'DENUM(LegacyNames = Legacy::E) enum E { A };',
                "LegacyNames requires a quoted semicolon-separated list",
            ),
            (
                'DENUM(LegacyNames = "Legacy::E;Legacy::E") enum E { A };',
                "duplicate LegacyNames entry 'Legacy::E'",
            ),
            (
                'DENUM(DisplayName = "Missing"',
                "missing closing ')'",
            ),
            (
                'enum E { A DMETA(DisplayName = "First", DisplayName = "Second") };',
                "duplicate DisplayName metadata",
            ),
        ],
        ids=[
            "duplicate-enum-metadata",
            "unsupported-enum-metadata",
            "persistent-name-is-unsupported",
            "unquoted-enum-display-name",
            "unterminated-enum-string",
            "legacy-names-require-list",
            "duplicate-legacy-name",
            "unterminated-enum-annotation",
            "duplicate-enumerator-metadata",
        ],
    )
    def test_invalid_enum_metadata_has_deterministic_diagnostics(self, source, diagnostic):
        with pytest.raises(ValueError, match=re.escape(diagnostic)):
            validate_annotations(HeaderSourceContext(source))


    @pytest.mark.parametrize(
        ("source", "diagnostic"),
        [
            ("DCLASS(Abstract, Abstract) class FItem {};", "duplicate Abstract class specifier"),
            (
                "DCLASS(NoClassDefaultObject, NoClassDefaultObject) class FItem {};",
                "duplicate NoClassDefaultObject class specifier",
            ),
            ("DCLASS(Transient) class FItem {};", "unsupported class specifier 'Transient'"),
            (
                'DCLASS(Abstract = "true") class FItem {};',
                "unsupported class metadata key 'Abstract'",
            ),
            (
                'DCLASS(DisplayName = Bare) class FItem {};',
                "DisplayName requires a quoted string",
            ),
        ],
    )
    def test_invalid_class_specifiers_have_deterministic_diagnostics(self, source, diagnostic):
        with pytest.raises(ValueError, match=re.escape(diagnostic)):
            validate_annotations(HeaderSourceContext(source))


    def test_annotation_names_in_comments_and_strings_are_ignored(self):
        source = '''// DENUM(Unknown = "comment")
const char* Text = "DMETA(Unknown = \\"string\\")";
/* DMETA(DisplayName = Bare) */
'''
        assert not validate_annotations(HeaderSourceContext(source)).metadata


    def test_multiline_property_annotations_preserve_later_source_lines(self):
        source = '''DSTRUCT()
struct FFirst
{
    GENERATED_BODY()
    DPROPERTY(
        Edit,
        DisplayName="First"
    )
    int32 Value;
};
DSTRUCT()
struct FSecond
{
    GENERATED_BODY()
};
'''
        header = "Public/Multiline.h"
        (self.module_dir / header).write_text(source, encoding="utf-8")
        config = DurinModuleConfig(module_name="Fixture", module_dir=self.module_dir, reflect_headers=[header])
        with mock.patch.object(configs, "get_module_config", return_value=config):
            first, second = parse_reflection_header("Fixture", header).structs
        assert first.properties[0].typed_metadata.display_name == "First"
        assert second.generated_body_line == 14

    def test_ordinary_include_content_is_not_a_semantic_input(self):
        header = "Public/Hermetic.h"
        header_path = self.module_dir / header
        included_path = header_path.parent / "Ordinary.h"
        header_path.write_text(
            '''#include "Ordinary.h"
namespace Fixture
{
    DCLASS()
    class AHermetic : public Durin::DObject
    {
        GENERATED_BODY()
        DPROPERTY()
        float Value = 0.0f;
    };
}
''',
            encoding="utf-8",
        )
        included_path.write_text("using IncludedMeaning = int;\n", encoding="utf-8")
        config = DurinModuleConfig(
            module_name="Fixture",
            module_dir=self.module_dir,
            reflect_headers=[header],
        )

        def extract_outputs():
            header_info = parse_reflection_header("Fixture", header, exported_symbols=self.symbols)
            return (
                extract_header_export_symbols("Fixture", header),
                generate_header_content(header_info),
                generate_cpp_content(header_info, self.symbols),
            )

        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
        ):
            expected = extract_outputs()
            included_path.write_text("this is deliberately invalid C++\n", encoding="utf-8")
            assert extract_outputs() == expected
            included_path.unlink()
            assert extract_outputs() == expected


    def test_missing_include_alias_has_deterministic_diagnostic(self):
        header = "Public/UnsupportedAlias.h"
        header_path = self.module_dir / header
        header_path.write_text(
            '''#include "Alias.h"
namespace Fixture
{
    DSTRUCT()
    struct FUnsupportedAlias
    {
        GENERATED_BODY()
        DPROPERTY()
        IncludedAlias Value;
    };
}
''',
            encoding="utf-8",
        )
        config = DurinModuleConfig(
            module_name="Fixture",
            module_dir=self.module_dir,
            reflect_headers=[header],
        )
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
            pytest.raises(ValueError, match="unsupported non-hermetic type spelling 'IncludedAlias'"),
        ):
            parse_reflection_header("Fixture", header, exported_symbols=self.symbols)


    def test_unknown_conditional_macro_has_deterministic_diagnostic(self):
        header = "Public/UnsupportedConditional.h"
        header_path = self.module_dir / header
        header_path.write_text(
            "#if INCLUDED_FEATURE\nDCLASS() class FConditional {};\n#endif\n",
            encoding="utf-8",
        )
        config = DurinModuleConfig(
            module_name="Fixture",
            module_dir=self.module_dir,
            reflect_headers=[header],
        )
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            pytest.raises(ValueError, match="INCLUDED_FEATURE.*controls DCLASS"),
        ):
            parse_reflection_header("Fixture", header)

    @pytest.mark.parametrize("export_mode", [False, True])
    def test_commented_conditions_do_not_block_later_reflected_declarations(self, export_mode):
        header = "Public/CommentedConditional.h"
        (self.module_dir / header).write_text('''/*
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
''', encoding="utf-8")
        config = DurinModuleConfig(module_name="Fixture", module_dir=self.module_dir, reflect_headers=[header])
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
        ):
            if export_mode:
                symbols = extract_header_export_symbols("Fixture", header)
                assert [f["Name"] for f in next(iter(symbols.values())).Functions] == ["Run"]
                return
            info = parse_reflection_header("Fixture", header)
        assert [c.short_name for c in info.classes] == ["FConditional"]
        assert info.classes[0].generated_body_line > 0
        assert [p.name for p in info.classes[0].properties] == ["Value"]
        assert [f.name for f in info.classes[0].functions] == ["Run"]

    def test_platform_does_not_change_dht_definitions(self):
        with mock.patch.object(configs, "ARCH", "Win64"):
            win64 = parser_definitions()
        with mock.patch.object(configs, "ARCH", "MacOS"):
            assert parser_definitions() == win64

    def test_game_parser_defines_editor_only_data_as_zero(self):
        with mock.patch.object(configs, "RUNTIME_VARIANT", "DurinGame"):
            game = parser_definitions()
        assert game["DURIN_WITH_EDITOR"] == game["DURIN_WITH_EDITORONLY_DATA"] == 0

    def test_parser_can_retain_data_without_editor_behavior(self):
        variant = configs.DurinRuntimeVariantConfig("DataOnlyFixture", False, True, "Engine")
        with mock.patch.object(configs, "get_runtime_variant_config", return_value=variant):
            flags = parser_definitions()
        assert flags["DURIN_WITH_EDITOR"] == 0
        assert flags["DURIN_WITH_EDITORONLY_DATA"] == 1

    @pytest.mark.parametrize("variant, has_source", [("DurinEditor", True), ("DurinGame", False)])
    def test_editor_only_data_controls_reflected_layout(self, variant, has_source):
        header = "Public/EditorData.h"
        (self.module_dir / header).write_text('''#pragma once

#include "Ignored.h"

namespace Fixture {
    DCLASS()
    class AEditorData : public Durin::DObject {
        GENERATED_BODY()
        DPROPERTY()
        float RuntimeValue;
#if DURIN_WITH_EDITORONLY_DATA
        DPROPERTY(EditorOnly)
        float SourceValue;
#endif
    };
}''', encoding="utf-8")
        config = DurinModuleConfig(module_name="Fixture", module_dir=self.module_dir)
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
            mock.patch.object(configs, "RUNTIME_VARIANT", variant),
        ):
            info = parse_reflection_header("Fixture", header, exported_symbols=self.symbols)
            generated = generate_cpp_content(info, self.symbols)
        assert "RuntimeValue" in generated
        assert ("SourceValue" in generated) == has_source
        assert "_GENERATED_BODY" in generate_header_content(info)

    def test_file_id_distinguishes_paths_that_share_a_readable_prefix(self):
        flat_file_id = _file_id_for_header("Fixture", "Public/A_B.h")
        nested_file_id = _file_id_for_header("Fixture", "Public/A/B.h")

        assert flat_file_id != nested_file_id
        assert re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", flat_file_id)
        assert re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", nested_file_id)

    def test_file_id_is_stable_across_logical_path_separators(self):
        forward_slashes = _file_id_for_header("Fixture", "Public/Folder/Item.h")
        backslashes = _file_id_for_header("Fixture", r"Public\Folder\Item.h")

        assert forward_slashes == backslashes

    def test_macos_target_rejects_platform_specific_reflection(self):
        header = "Public/MacOnly.h"
        (self.module_dir / header).write_text(
            "#if defined(__APPLE__) && !defined(_WIN32)\n"
            "DCLASS() class FMacOnly {};\n"
            "#endif\n",
            encoding="utf-8",
        )
        config = DurinModuleConfig(
            module_name="Fixture", module_dir=self.module_dir, reflect_headers=[header]
        )
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
            mock.patch.object(configs, "ARCH", "MacOS"),
        ):
            with pytest.raises(ValueError, match="__APPLE__.*controls DCLASS"):
                parse_reflection_header("Fixture", header)


    def test_dmeta_outside_reflected_enum_is_rejected(self):
        header = "Public/Misplaced.h"
        header_path = self.module_dir / header
        header_path.write_text(
            '''namespace Fixture
{
    enum EPlain
    {
        Value DMETA(DisplayName = "Visible")
    };
}
''',
            encoding="utf-8",
        )
        config = DurinModuleConfig(
            module_name="Fixture",
            module_dir=self.module_dir,
            reflect_headers=[header],
        )
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
            mock.patch.object(utils, "get_module_dht_output_dir", return_value=self.dht_output_dir),
        ):
            with pytest.raises(ValueError, match="DMETA at line 5, column 15: "
                "annotation is only valid on an enumerator in a reflected enum"):
                parse_reflection_header("Fixture", header)

    def test_dmeta_usage_is_matched_by_source_occurrence(self):
        header = "Public/MixedMetadata.h"
        header_path = self.module_dir / header
        header_path.write_text(
            '''namespace Fixture
{
    DENUM()
    enum EReflected
    {
        Accepted DMETA(DisplayName = "Same")
    };

    enum EPlain
    {
        Rejected DMETA(DisplayName = "Same")
    };
}
''',
            encoding="utf-8",
        )
        config = DurinModuleConfig(
            module_name="Fixture",
            module_dir=self.module_dir,
            reflect_headers=[header],
        )
        with (
            mock.patch.object(configs, "get_module_config", return_value=config),
            mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
            mock.patch.object(utils, "get_module_dht_output_dir", return_value=self.dht_output_dir),
        ):
            with pytest.raises(ValueError, match="DMETA at line 11, column 18"):
                parse_reflection_header("Fixture", header)
