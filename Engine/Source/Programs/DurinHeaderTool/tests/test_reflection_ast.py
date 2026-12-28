import json
import sys
from pathlib import Path
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.generators.module_reflection_files_generator import make_new_reflection_state
from durin_header_tool.model.export_info import load_module_export_file, save_module_export_file
from durin_header_tool.cache.phase_state import save_reflection_phase_state
from durin_header_tool.resolver.reflection_resolver import load_available_symbols
from durin_header_tool.resolver import reflection_resolver
from reflection_test_support import reflection_fixture


@pytest.mark.usefixtures("reflection_fixture")
class TestReflectionAstAndState:
    def test_export_schema_uses_qualified_symbol_identity(self):
        export_path = self.temp_root / "Fixture.export"
        with mock.patch.object(utils, "get_module_export_file_path", return_value=export_path):
            content = save_module_export_file(self.export_info)
        data = json.loads(content)

        assert data["SchemaVersion"] == 13
        actor = data["Symbols"]["Fixture::ASampleActor"]
        assert actor["QualifiedName"] == "Fixture::ASampleActor"
        assert "GeneratedHelperName" not in actor
        assert actor["NamespacePath"] == [{"Name": "Fixture", "IsInline": False}]
        assert actor["BaseQualifiedName"] == "Durin::DObject"
        for symbol in data["Symbols"].values():
            assert {"IsAbstract", "UnderlyingKind", "UnderlyingSize"}.isdisjoint(symbol)
        assert load_module_export_file(export_path) == self.export_info


    @pytest.mark.parametrize("include_self", [False, True])
    def test_symbol_loading_queries_exports_once_and_preserves_precedence(self, include_self):
        dependency_export = self.temp_root / "Dependency.export"
        current_export = self.temp_root / "Fixture.export"
        dependency_export.touch()
        current_export.touch()
        exports = {
            dependency_export: mock.Mock(Symbols={"Durin::FVector2": mock.sentinel.dependency}),
            current_export: mock.Mock(Symbols={"Durin::FVector2": mock.sentinel.current}),
        }
        with (
            mock.patch.object(
                configs,
                "collect_all_dependent_module_with_export_file",
                return_value=["Fixture", "Dependency"],
            ) as query_exports,
            mock.patch.object(
                utils,
                "get_module_export_file_path",
                side_effect=lambda module_name: {
                    "Dependency": dependency_export,
                    "Fixture": current_export,
                }[module_name],
            ),
            mock.patch.object(
                reflection_resolver,
                "load_module_export_file",
                side_effect=exports.__getitem__,
            ) as load_export,
        ):
            load = load_available_symbols if include_self else reflection_resolver.load_dependency_symbols
            symbols = load("Fixture")

        query_exports.assert_called_once_with("Fixture")
        expected = [mock.call(dependency_export)]
        if include_self:
            expected.append(mock.call(current_export))
        assert load_export.call_args_list == expected
        assert symbols["Durin::FVector2"] is (mock.sentinel.current if include_self else mock.sentinel.dependency)
        assert symbols["Durin::FVector2d"] is mock.sentinel.dependency


    def test_phase_state_records_generator_contract(self):
        state_dir = self.temp_root / "Fixture" / "DHTState"
        with (
            mock.patch.object(configs, "get_module_config", return_value=self.module_config),
            mock.patch.object(configs, "collect_all_dependent_module_with_export_file", return_value=[]),
            mock.patch.object(configs, "ARCH", "Win64"),
            mock.patch.object(configs, "RUNTIME_VARIANT", "DurinEditor"),
            mock.patch.object(configs, "TOOL_FINGERPRINT", "fixture-fingerprint"),
            mock.patch.object(utils, "get_module_dht_state_dir", return_value=state_dir),
        ):
            state = make_new_reflection_state("Fixture")
            content = save_reflection_phase_state(state)
        data = json.loads(content)["Payload"]

        assert data["SchemaVersion"] == 4
        assert "NativeLibClangFingerprint" not in data
        assert data["ToolFingerprint"] == "fixture-fingerprint"
        assert data["Module"] == "Fixture"
        assert data["RuntimeVariant"] == "DurinEditor"
        assert "Profile" not in data
        assert data["Platform"] == "Win64"
        assert data["GeneratedOutputs"] == [
            "Fixture.module.gen.cpp",
            "FixtureTypes.gen.cpp",
            "FixtureTypes.gen.h",
        ]
        assert data["PendingCleanupOutputs"] == []
        assert data["GeneratedOutputDigests"] == {}
