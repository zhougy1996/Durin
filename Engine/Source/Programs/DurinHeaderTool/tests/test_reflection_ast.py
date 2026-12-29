from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.model.export_info import (
    ExportedSymbolInfo, ModuleExportInfo, load_module_export_file, save_module_export_file,
)
from durin_header_tool.resolver.reflection_resolver import load_available_symbols
from durin_header_tool.resolver import reflection_resolver
from durin_header_tool.extractors.export_symbol_extractor import resolve_module_export_info
from reflection_test_support import exported_symbol, probe_header, read_exports


class TestReflectionExports:
    def test_export_round_trip_preserves_qualified_identity(self, tmp_path, monkeypatch):
        source = "namespace Fixture { DCLASS() class Actor : public Durin::DObject { GENERATED_BODY() }; }"
        base = exported_symbol("Durin::DObject")
        with probe_header(tmp_path, source) as header:
            exports = resolve_module_export_info(
                "Fixture", {header: read_exports("Fixture", header)}, {base.QualifiedName: base},
            )
        path = tmp_path / "Fixture.export"
        monkeypatch.setattr(utils, "get_module_export_file_path", lambda _: path)
        save_module_export_file(exports)
        loaded = load_module_export_file(path)
        assert loaded.Symbols["Fixture::Actor"].BaseQualifiedName == "Durin::DObject"
        assert loaded == exports

    def test_current_symbols_override_dependencies_but_not_their_aliases(self, tmp_path, monkeypatch):
        monkeypatch.setattr(configs, "collect_all_dependent_module_with_export_file", lambda _: ["Fixture", "Dependency"])
        monkeypatch.setattr(utils, "get_module_export_file_path", lambda name: tmp_path / f"{name}.export")
        name = "Durin::FVector2"
        for module in ("Dependency", "Fixture"):
            symbol = ExportedSymbolInfo(
                Kind="struct", ShortName="FVector2", Namespace="Durin", QualifiedName=name,
                Header=f"{module}.h", API=f"{module.upper()}_API",
            )
            save_module_export_file(ModuleExportInfo(Module=module, Symbols={name: symbol}))

        assert reflection_resolver.load_dependency_symbols("Fixture")[name].Header == "Dependency.h"
        symbols = load_available_symbols("Fixture")
        assert symbols[name].Header == "Fixture.h"
        assert symbols["Durin::FVector2d"].Header == "Dependency.h"
