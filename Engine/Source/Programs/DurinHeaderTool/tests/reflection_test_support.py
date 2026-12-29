from contextlib import contextmanager
from unittest import mock

import pytest

from durin_header_tool import config as configs
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.extractors.export_symbol_extractor import project_exports, resolve_module_export_info
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.parser.annotation_parser import read_annotations, validate_calls
from durin_header_tool.parser.declaration_reader import read_source
from durin_header_tool.parser.source_context import HeaderSourceContext
from durin_header_tool.parser.reflection_parser import parse_reflection_header


def parse_annotations(source):
    return validate_calls(read_annotations(HeaderSourceContext(source)))


def read_exports(module, header):
    return project_exports(read_source(module, header))


def exported_symbol(qualified_name, kind="class", **kwargs):
    namespace, _, short_name = qualified_name.rpartition("::")
    return ExportedSymbolInfo(
        Kind=kind, ShortName=short_name, Namespace=namespace, QualifiedName=qualified_name,
        Header=f"{short_name}.h", API="FIXTURE_API", **kwargs,
    )


def declaration(member):
    return "DCLASS() class AActions { GENERATED_BODY() " + member + " };"


@contextmanager
def probe_header(tmp_path, body, name="Public/Probe.h"):
    header = tmp_path / name
    header.parent.mkdir(parents=True, exist_ok=True)
    header.write_text(body, encoding="utf-8")
    config = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=[name])
    with (
        mock.patch.object(configs, "get_module_config", return_value=config),
        mock.patch.object(configs, "collect_all_dependent_modules", return_value=set()),
    ):
        yield name


def parse_header(tmp_path, body, symbols=None):
    with probe_header(tmp_path, body) as name:
        return parse_reflection_header("Fixture", name, exported_symbols=symbols)


def export_and_reflect(tmp_path, source):
    with probe_header(tmp_path, source) as header:
        raw = read_exports("Fixture", header)
        symbols = resolve_module_export_info("Fixture", {header: raw}, {}).Symbols
        return symbols, parse_reflection_header("Fixture", header, exported_symbols=symbols)


def assert_rejected_by_both(tmp_path, source, diagnostic):
    with probe_header(tmp_path, source) as header:
        with pytest.raises(ValueError, match=diagnostic):
            read_exports("Fixture", header)
        with pytest.raises(ValueError, match=diagnostic):
            parse_reflection_header("Fixture", header)
