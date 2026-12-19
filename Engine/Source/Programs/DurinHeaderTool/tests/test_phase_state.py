import json
import logging
from pathlib import Path
import sys
from unittest import mock

import pytest

ROOT = Path(__file__).resolve().parents[1]
if str(ROOT) not in sys.path:
    sys.path.insert(0, str(ROOT))

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.generators import module_export_file_generator as export
from durin_header_tool.generators import module_reflection_files_generator as reflection
from durin_header_tool.cache.phase_inputs import same_cache_context
from durin_header_tool.cache.phase_state import (
    ExportPhaseState,
    ReflectionPhaseState,
    canonical_json_bytes,
    export_state_path,
    load_export_phase_state,
    load_reflection_phase_state,
    reflection_state_path,
    save_export_phase_state,
    save_reflection_phase_state,
    sha256_bytes,
)
from durin_header_tool.io import FileFingerprint
from durin_header_tool.model.export_info import ExportedSymbolInfo, ModuleExportInfo, save_module_export_file
from durin_header_tool.model.generated_output import (
    generated_output_names,
    header_generated_names,
    validate_unique_reflected_header_stems,
)
from durin_header_tool.model.reflection_generation import ReflectionHeaderGenerationResult
from durin_header_tool.model.source import SourceHeader


HEADER = "Public/Fixture/Actor.h"
DIGEST = "a" * 64


def _symbol() -> ExportedSymbolInfo:
    return ExportedSymbolInfo(
        Kind="class",
        ShortName="AActor",
        Namespace="Durin",
        QualifiedName="Durin::AActor",
        Header=HEADER,
        API="FIXTURE_API",
        BaseQualifiedName="Durin::DObject",
    )


def _fingerprint() -> FileFingerprint:
    return FileFingerprint(timestamp=1.0, file_size=12, sha256=DIGEST)


def _result() -> ReflectionHeaderGenerationResult:
    return ReflectionHeaderGenerationResult(
        header=HEADER,
        generated_header="// header\n",
        generated_source="// source\n",
        class_count=1,
        property_count=2,
    )


@pytest.fixture
def isolated_state_dir(tmp_path, monkeypatch):
    state_dir = tmp_path / "Fixture" / "DHTState"
    monkeypatch.setattr(utils, "get_module_dht_state_dir", lambda _module: state_dir)
    return state_dir


def test_file_fingerprint_codec_uses_sha256_and_ignores_fast_path_metadata():
    original = _fingerprint()
    touched = FileFingerprint(timestamp=2.0, file_size=13, sha256=DIGEST)

    assert original == touched
    assert FileFingerprint.from_json(original.to_json()) == original
    assert set(original.to_json()) == {"Timestamp", "FileSize", "SHA256"}


def test_fingerprint_rejects_legacy_md5():
    with pytest.raises(ValueError, match="invalid JSON object shape"):
        FileFingerprint.from_json({"Timestamp": 1.0, "FileSize": 12, "MD5": "legacy"})


def test_exported_symbol_codec_is_strict_and_round_trips():
    symbol = _symbol()
    assert ExportedSymbolInfo.from_json(symbol.to_json()) == symbol
    malformed = symbol.to_json()
    malformed["Unexpected"] = True
    with pytest.raises(ValueError, match="invalid JSON object shape"):
        ExportedSymbolInfo.from_json(malformed)


def test_generated_output_naming_is_centralized_and_collision_checked():
    assert header_generated_names(HEADER) == ("Actor.gen.h", "Actor.gen.cpp")
    assert generated_output_names("Fixture", [HEADER]) == [
        "Fixture.module.gen.cpp",
        "Actor.gen.cpp",
        "Actor.gen.h",
    ]
    with pytest.raises(ValueError, match="basenames must be unique"):
        validate_unique_reflected_header_stems(["Public/A/Actor.h", "Public/B/Actor.hpp"])


def test_export_phase_bundle_round_trips_canonical_checked_state(isolated_state_dir):
    source = SourceHeader(HEADER, "FIXTURE_API", (), (), ())
    state = ExportPhaseState(
        module="Fixture",
        tool_fingerprint="tool",
        platform="Win64",
        runtime_variant="DurinEditor",
        context_digest=DIGEST,
        dependency_exports={"CoreDObject": DIGEST},
        reflect_headers={HEADER: _fingerprint()},
        source_records={HEADER: source.to_json()},
        resolved_export_digest=DIGEST,
    )

    content = save_export_phase_state(state)
    loaded = load_export_phase_state("Fixture")

    assert "NativeLibClangFingerprint" not in json.loads(content)["Payload"]
    assert export_state_path("Fixture") == isolated_state_dir / "export-state.json"
    assert loaded.decode_source(HEADER, source.api) == source
    assert canonical_json_bytes(loaded.to_json()) == canonical_json_bytes(state.to_json())
    assert content.encode("utf-8") == canonical_json_bytes(json.loads(content))


def test_v4_raw_export_cache_is_a_miss(isolated_state_dir):
    state = ExportPhaseState(
        schema_version=4, module="Fixture", tool_fingerprint="tool",
        platform="Win64", runtime_variant="DurinEditor", context_digest=DIGEST,
    )
    save_export_phase_state(state)
    assert load_export_phase_state("Fixture") is None


def test_reflection_phase_bundle_round_trips_generated_content(isolated_state_dir):
    result = _result()
    state = ReflectionPhaseState(
        module="Fixture",
        tool_fingerprint="tool",
        platform="Win64",
        runtime_variant="DurinEditor",
        context_digest=DIGEST,
        reflect_headers={HEADER: _fingerprint()},
        results_by_header={HEADER: result},
        generated_outputs=["Actor.gen.cpp", "Actor.gen.h", "Fixture.module.gen.cpp"],
        generated_output_digests={"Actor.gen.h": DIGEST},
    )

    save_reflection_phase_state(state)
    loaded = load_reflection_phase_state("Fixture")

    assert reflection_state_path("Fixture") == isolated_state_dir / "reflection-state.json"
    assert loaded == state
    assert loaded.results_by_header[HEADER] == result
    assert "ResolvedSymbolDependencies" not in result.to_json()


def test_corrupt_bundle_is_a_typed_module_miss(isolated_state_dir, caplog):
    caplog.set_level(logging.DEBUG)
    path = export_state_path("Fixture")
    path.parent.mkdir(parents=True)
    path.write_text('{"SchemaVersion":', encoding="utf-8")

    assert load_export_phase_state("Fixture") is None
    assert not any(record.levelno >= logging.INFO for record in caplog.records)
    assert "Ignoring invalid export phase state" in caplog.text


def test_incompatible_bundle_schema_is_a_quiet_module_miss(isolated_state_dir, caplog):
    state = ReflectionPhaseState(module="Fixture")
    save_reflection_phase_state(state)
    path = reflection_state_path("Fixture")
    envelope = json.loads(path.read_text(encoding="utf-8"))
    envelope["SchemaVersion"] = 1
    path.write_bytes(canonical_json_bytes(envelope))
    caplog.set_level(logging.DEBUG)

    assert load_reflection_phase_state("Fixture") is None
    assert not any(record.levelno >= logging.WARNING for record in caplog.records)
    assert "Ignoring incompatible reflection phase-state schema" in caplog.text


def test_wrong_bundle_kind_is_a_quiet_module_miss(isolated_state_dir, caplog):
    caplog.set_level(logging.DEBUG)
    state = ReflectionPhaseState(module="Fixture")
    save_reflection_phase_state(state)
    path = reflection_state_path("Fixture")
    envelope = json.loads(path.read_text(encoding="utf-8"))
    envelope["Kind"] = "export"
    path.write_bytes(canonical_json_bytes(envelope))

    assert load_reflection_phase_state("Fixture") is None
    assert not any(record.levelno >= logging.INFO for record in caplog.records)
    assert "Ignoring invalid reflection phase state" in caplog.text


def test_invalid_reflection_header_record_only_invalidates_that_record(isolated_state_dir, caplog):
    caplog.set_level(logging.DEBUG)
    first = _result()
    second_header = "Public/Fixture/Pawn.h"
    second = ReflectionHeaderGenerationResult(
        header=second_header,
        generated_header="// pawn header\n",
        generated_source="// pawn source\n",
        class_count=1,
        property_count=0,
    )
    state = ReflectionPhaseState(
        module="Fixture",
        tool_fingerprint="tool",
        platform="Win64",
        runtime_variant="DurinEditor",
        context_digest=DIGEST,
        reflect_headers={HEADER: _fingerprint(), second_header: _fingerprint()},
        results_by_header={HEADER: first, second_header: second},
    )
    save_reflection_phase_state(state)
    path = reflection_state_path("Fixture")
    envelope = json.loads(path.read_text(encoding="utf-8"))
    envelope["Payload"]["ResultsByHeader"][HEADER]["ClassCount"] = -1
    envelope["PayloadDigest"] = sha256_bytes(canonical_json_bytes(envelope["Payload"]))
    path.write_bytes(canonical_json_bytes(envelope))

    loaded = load_reflection_phase_state("Fixture")

    assert HEADER not in loaded.results_by_header
    assert loaded.results_by_header[second_header] == second
    assert not any(record.levelno >= logging.INFO for record in caplog.records)
    assert "Ignoring invalid reflection phase record" in caplog.text


@pytest.mark.parametrize("version", [2, 3])
def test_legacy_reflection_results_miss_but_preserve_output_ownership(isolated_state_dir, version):
    state = ReflectionPhaseState(
        module="Fixture", tool_fingerprint="tool",
        platform="Win64", runtime_variant="DurinEditor", context_digest=DIGEST,
        reflect_headers={HEADER: _fingerprint()}, results_by_header={HEADER: _result()},
        generated_outputs=["Actor.gen.h"], pending_cleanup_outputs=["Old.gen.cpp"],
    )
    save_reflection_phase_state(state)
    path = reflection_state_path("Fixture")
    envelope = json.loads(path.read_bytes())
    payload = envelope["Payload"]
    payload["SchemaVersion"] = version
    payload["NativeLibClangFingerprint"] = DIGEST
    if version == 2:
        payload["ResultsByHeader"][HEADER]["ResolvedSymbolDependencies"] = {}
    envelope["PayloadDigest"] = sha256_bytes(canonical_json_bytes(payload))
    path.write_bytes(canonical_json_bytes(envelope))

    previous = load_reflection_phase_state("Fixture")
    assert previous.generated_outputs == state.generated_outputs
    assert previous.pending_cleanup_outputs == state.pending_cleanup_outputs
    assert not previous.results_by_header
    assert not same_cache_context(previous, state)


@pytest.fixture
def reflection_module(tmp_path, isolated_state_dir, monkeypatch):
    headers = [HEADER, "Public/Fixture/Pawn.h"]
    module = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=headers)
    (tmp_path / HEADER).parent.mkdir(parents=True)
    for name in headers:
        field = "FItem" if name == HEADER else "int32"
        (tmp_path / name).write_text(f"""namespace Game::Local {{
DSTRUCT()
struct F{Path(name).stem} {{
    GENERATED_BODY()
    DPROPERTY()
    {field} Value;
}};
}}
""", encoding="utf-8")
    monkeypatch.setattr(configs, "get_module_config", lambda _: module)
    monkeypatch.setattr(configs, "collect_all_dependent_modules", lambda _: {"Types"})
    monkeypatch.setattr(configs, "collect_all_dependent_module_with_export_file", lambda _: ["Types"])
    monkeypatch.setattr(utils, "get_module_dht_output_dir", lambda _: tmp_path / "DHT")
    monkeypatch.setattr(utils, "get_module_export_file_path", lambda _: tmp_path / "Types.export")
    symbol = ExportedSymbolInfo("struct", "FItem", "Game", "Game::FItem", "Item.h", "TYPES_API")
    exports = ModuleExportInfo(Module="Types", Symbols={symbol.QualifiedName: symbol})
    save_module_export_file(exports)
    return module, exports


def test_cold_warm_repair_and_isolated_header_edit(reflection_module):
    module, _ = reflection_module
    output = utils.get_module_dht_output_dir("Fixture")
    with mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse:
        reflection.generate_reflection_files("Fixture")
        assert [call.args[1] for call in parse.call_args_list] == module.reflect_headers
        parse.reset_mock()
        header = output / "Actor.gen.h"
        source = output / "Pawn.gen.cpp"
        expected = header.read_bytes(), source.read_bytes()
        with mock.patch.object(reflection, "load_available_symbols") as load:
            with mock.patch.object(reflection, "_write_reflection_output") as write:
                reflection.generate_reflection_files("Fixture")
                write.assert_not_called()
            header.unlink()
            source.write_bytes(b"damaged")
            reflection.generate_reflection_files("Fixture")
            assert (header.read_bytes(), source.read_bytes()) == expected
            load.assert_not_called()
            parse.assert_not_called()

        path = module.module_dir / HEADER
        path.write_text("\n" + path.read_text(encoding="utf-8"), encoding="utf-8")
        reflection.generate_reflection_files("Fixture")
        assert [call.args[1] for call in parse.call_args_list] == [HEADER]
        assert header.read_bytes() != expected[0]


def test_mixed_repair_edit_and_reuse_preserve_order_and_timestamps(reflection_module, caplog):
    module, _ = reflection_module
    actor, pawn = module.reflect_headers
    unchanged = "Public/Fixture/Other.h"
    pawn_path = module.module_dir / pawn
    pawn_text = pawn_path.read_text(encoding="utf-8")
    (module.module_dir / unchanged).write_text(pawn_text.replace("FPawn", "FOther"), encoding="utf-8")
    module.reflect_headers[:] = [pawn, unchanged, actor]
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    repaired = output / "Pawn.gen.cpp"
    expected = repaired.read_bytes()
    repaired.write_bytes(b"damaged")
    edited = module.module_dir / actor
    edited.write_text("\n" + edited.read_text(encoding="utf-8"), encoding="utf-8")
    untouched = [output / name for name in ("Pawn.gen.h", "Other.gen.h", "Other.gen.cpp", "Fixture.module.gen.cpp")]
    timestamps = [path.stat().st_mtime_ns for path in untouched]

    with (
        caplog.at_level(logging.INFO),
        mock.patch.object(reflection, "load_available_symbols", wraps=reflection.load_available_symbols) as load,
        mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse,
        mock.patch.object(reflection, "_write_reflection_output", wraps=reflection._write_reflection_output) as write,
    ):
        reflection.generate_reflection_files("Fixture")
    load.assert_called_once_with("Fixture")
    assert [call.args[1] for call in parse.call_args_list] == [actor]
    assert [call.args[1].header for call in write.call_args_list] == [pawn, actor]
    assert "prepared 2/3 headers (1 resolved, 1 parsed, 1 rematerialized" in caplog.text
    assert repaired.read_bytes() == expected
    assert [path.stat().st_mtime_ns for path in untouched] == timestamps


def test_module_source_repair_uses_only_header_digests(reflection_module):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    source = output / "Fixture.module.gen.cpp"
    expected = source.read_bytes()
    state = load_reflection_phase_state("Fixture")
    assert source.name in state.generated_outputs
    assert state.generated_output_digests == {
        name: utils.calc_sha256(output / name)
        for header in module.reflect_headers for name in header_generated_names(header)
    }

    with mock.patch.object(reflection, "_resolve_reflection_header") as parse:
        source.unlink()
        reflection.generate_reflection_files("Fixture")
        assert source.read_bytes() == expected
        source.write_bytes(b"damaged")
        reflection.generate_reflection_files("Fixture")
        assert source.read_bytes() == expected
        parse.assert_not_called()


def test_late_parse_error_defers_cached_repair(reflection_module):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    state = reflection_state_path("Fixture").read_bytes()
    missing = utils.get_module_dht_output_dir("Fixture") / "Actor.gen.h"
    missing.unlink()
    last = module.module_dir / module.reflect_headers[-1]
    last.write_text("DPROPERTY() int32 Value;", encoding="utf-8")
    with pytest.raises(ValueError, match="DPROPERTY requires a reflected record"):
        reflection.generate_reflection_files("Fixture")
    assert not missing.exists()
    assert reflection_state_path("Fixture").read_bytes() == state


def test_late_parse_error_prevents_earlier_header_publication(reflection_module):
    module, _ = reflection_module
    last = module.module_dir / module.reflect_headers[-1]
    last.write_text("DPROPERTY() int32 Value;", encoding="utf-8")
    with pytest.raises(ValueError, match="DPROPERTY requires a reflected record"):
        reflection.generate_reflection_files("Fixture")
    assert not list(utils.get_module_dht_output_dir("Fixture").glob("*.gen.*"))
    assert not reflection_state_path("Fixture").exists()


def test_mixed_cached_and_fresh_exports_preserve_consumer_cache(reflection_module, monkeypatch):
    consumer, _ = reflection_module
    producer = DurinModuleConfig(
        module_name="Types", module_dir=consumer.module_dir,
        reflect_headers=["Public/Actions.h", "Public/Item.h"],
    )
    modules = {"Fixture": consumer, "Types": producer}
    monkeypatch.setattr(configs, "get_module_config", modules.__getitem__)
    monkeypatch.setattr(configs, "collect_all_dependent_modules", lambda name: {"Types"} if name == "Fixture" else set())
    (producer.module_dir / "Public/Actions.h").write_text(
        "DCLASS() class AActions { GENERATED_BODY() DFUNCTION() void Run(int Z = 7, int A = 2); };",
        encoding="utf-8",
    )
    item = producer.module_dir / "Public/Item.h"
    item.write_text("namespace Game { DSTRUCT() struct FItem { GENERATED_BODY() }; }", encoding="utf-8")
    export.generate_module_export_file("Types")
    reflection.generate_reflection_files("Fixture")
    path = utils.get_module_export_file_path("Types")
    original = path.read_bytes()
    modified = path.stat().st_mtime_ns
    assert "Defaults" not in json.loads(original)["Symbols"]["AActions"]["Functions"][0]

    # Reproject the unchanged function from the private source record.
    with item.open("a", encoding="utf-8") as stream:
        stream.write("\n")
    with mock.patch.object(export, "read_source", wraps=export.read_source) as parse:
        export.generate_module_export_file("Types")
        parse.assert_called_once_with("Types", "Public/Item.h")
    assert path.read_bytes() == original
    assert path.stat().st_mtime_ns == modified
    with mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse:
        reflection.generate_reflection_files("Fixture")
        parse.assert_not_called()


def test_default_edit_updates_owner_table_without_reparsing_derived_module(tmp_path, monkeypatch):
    modules = {}
    for name in ("Base", "Derived"):
        root = tmp_path / name
        (root / "Public").mkdir(parents=True)
        modules[name] = DurinModuleConfig(module_name=name, module_dir=root, reflect_headers=[f"Public/{name}.h"])
    monkeypatch.setattr(configs, "get_module_config", modules.__getitem__)
    monkeypatch.setattr(configs, "collect_all_dependent_modules", lambda name: {"Base"} if name == "Derived" else set())
    monkeypatch.setattr(configs, "collect_all_dependent_module_with_export_file",
                        lambda name: ["Base", "Derived"] if name == "Derived" else ["Base"])
    monkeypatch.setattr(utils, "get_module_dht_state_dir", lambda name: tmp_path / name / "State")
    monkeypatch.setattr(utils, "get_module_dht_output_dir", lambda name: tmp_path / name / "DHT")
    monkeypatch.setattr(utils, "get_module_export_file_path", lambda name: tmp_path / name / f"{name}.export")
    (tmp_path / "Derived/Public/Derived.h").write_text(
        "DCLASS() class AChild : public ABase { GENERATED_BODY() void Run(int Renamed) override; };", encoding="utf-8",
    )

    def generate(parameter, base=""):
        (tmp_path / "Base/Public/Base.h").write_text(
            "DCLASS() class ARoot { GENERATED_BODY() };\n"
            "DCLASS() class ABase" + base + " { GENERATED_BODY() DFUNCTION() virtual void Run(" + parameter + "); };",
            encoding="utf-8",
        )
        for module in modules:
            export.generate_module_export_file(module)
            reflection.generate_reflection_files(module)

    generate("int Value = 7")
    path = utils.get_module_export_file_path("Base")
    original = path.read_bytes(), path.stat().st_mtime_ns
    source = utils.get_module_dht_output_dir("Base") / "Base.gen.cpp"
    assert "7LL" in source.read_text(encoding="utf-8")
    with mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse:
        generate("int Value = 123")
        assert "123LL" in source.read_text(encoding="utf-8")
        assert (path.read_bytes(), path.stat().st_mtime_ns) == original
        assert [call.args[0] for call in parse.call_args_list] == ["Base"]
        parse.reset_mock()
        generate("int Value = 123", " : public ARoot")
        inherited = path.read_bytes()
        assert inherited != original[0]
        assert [call.args[0] for call in parse.call_args_list] == ["Base", "Derived"]
        parse.reset_mock()
        with pytest.raises(ValueError, match="hides reflected ancestor"):
            generate("float Value = 1.5f", " : public ARoot")
        assert path.read_bytes() != inherited
        assert [call.args[0] for call in parse.call_args_list] == ["Base", "Derived"]


@pytest.fixture
def single_header_module(tmp_path, monkeypatch):
    module = DurinModuleConfig(module_name="Fixture", module_dir=tmp_path, reflect_headers=[HEADER])
    monkeypatch.setattr(configs, "get_module_config", lambda _: module)
    monkeypatch.setattr(configs, "collect_all_dependent_modules", lambda _: set())
    monkeypatch.setattr(configs, "collect_all_dependent_module_with_export_file", lambda _: ["Fixture"])
    monkeypatch.setattr(utils, "get_module_dht_state_dir", lambda _: tmp_path / "State")
    monkeypatch.setattr(utils, "get_module_dht_output_dir", lambda _: tmp_path / "DHT")
    monkeypatch.setattr(utils, "get_module_export_file_path", lambda _: tmp_path / "Fixture.export")
    path = tmp_path / HEADER
    path.parent.mkdir(parents=True)

    return path


@pytest.mark.parametrize(("setting", "before", "after"), [
    ("TOOL_FINGERPRINT", "tool-a", "tool-b"),
    ("ARCH", "Win64", "MacOS"),
    ("RUNTIME_VARIANT", "DurinEditor", "DurinGame"),
])
def test_context_change_reparses_once_and_rebinds(single_header_module, monkeypatch, setting, before, after):
    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")

    def generate():
        export.generate_module_export_file("Fixture")
        reflection.generate_reflection_files("Fixture")

    monkeypatch.setattr(configs, setting, before)
    generate()
    with (
        mock.patch.object(export, "read_source", wraps=export.read_source) as scan,
        mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse,
    ):
        generate()
        scan.assert_not_called()
        parse.assert_not_called()
        monkeypatch.setattr(configs, setting, after)
        generate()
        generate()
        scan.assert_called_once_with("Fixture", HEADER)
        assert [call.args[1] for call in parse.call_args_list] == [HEADER]


def test_reconstruct_missing_files_without_rehashing_published_outputs(single_header_module):
    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export_path = utils.get_module_export_file_path("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    export.generate_module_export_file("Fixture")
    reflection.generate_reflection_files("Fixture")
    previous = load_reflection_phase_state("Fixture")
    paths = [export_path, *(output / name for name in previous.generated_outputs)]
    expected = {path: path.read_bytes() for path in paths}
    for path in paths:
        path.unlink()

    with (
        mock.patch.object(export, "read_source") as scan,
        mock.patch.object(reflection, "_resolve_reflection_header") as parse,
        mock.patch.object(utils, "calc_sha256", wraps=utils.calc_sha256) as hash_file,
    ):
        export.generate_module_export_file("Fixture")
        hash_file.assert_not_called()
        reflection.generate_reflection_files("Fixture")
        # Reflection must still fingerprint its input export.
        hash_file.assert_called_once_with(export_path)
        scan.assert_not_called()
        parse.assert_not_called()

    assert {path: path.read_bytes() for path in paths} == expected
    assert load_export_phase_state("Fixture").resolved_export_digest == utils.calc_sha256(export_path)
    state = load_reflection_phase_state("Fixture")
    assert state.generated_output_digests == previous.generated_output_digests
    for name in header_generated_names(HEADER):
        assert state.generated_output_digests[name] == utils.calc_sha256(output / name)


def test_export_reuses_serialized_records_across_edits_and_removals(single_header_module):
    module = configs.get_module_config("Fixture")
    empty, other = "Public/Empty.h", "Public/Other.h"
    module.reflect_headers.extend([empty, other])
    single_header_module.write_text("DSTRUCT() struct First {};", encoding="utf-8")
    (module.module_dir / empty).write_text("// no declarations", encoding="utf-8")
    (module.module_dir / other).write_text("DSTRUCT() struct Other {};", encoding="utf-8")
    encoded = []
    original = SourceHeader.to_json

    def encode(source):
        encoded.append(source.header)
        return original(source)

    def generate(expected):
        encoded.clear()
        export.generate_module_export_file("Fixture")
        assert encoded == expected
        return load_export_phase_state("Fixture").source_records

    with mock.patch.object(SourceHeader, "to_json", encode):
        cold = generate([HEADER, empty, other])
        with mock.patch.object(ExportPhaseState, "decode_source", side_effect=AssertionError("warm decode")):
            assert generate([]) == cold
        single_header_module.write_text("DSTRUCT() struct Replacement {};", encoding="utf-8")
        mixed = generate([HEADER])
        assert mixed[HEADER] != cold[HEADER]
        assert all(mixed[key] == cold[key] for key in (empty, other))
        module.reflect_headers.remove(other)
        assert generate([]) == {HEADER: mixed[HEADER], empty: cold[empty]}
        assert list(json.loads(utils.get_module_export_file_path("Fixture").read_bytes())["Symbols"]) == ["Replacement"]

        # A valid envelope can contain a malformed record. Repair only that header.
        state = load_export_phase_state("Fixture")
        state.source_records[empty] = {"Version": 0}
        save_export_phase_state(state)
        assert generate([])[empty] == {"Version": 0}
        utils.get_module_export_file_path("Fixture").unlink()
        assert generate([empty]) == {HEADER: mixed[HEADER], empty: cold[empty]}


def test_export_cache_switches_runtime_variant(single_header_module, monkeypatch):
    single_header_module.write_text(
        """#if DURIN_WITH_EDITORONLY_DATA
DSTRUCT() struct FData {};
#endif
""", encoding="utf-8")
    for variant in ("DurinEditor", "DurinGame", "DurinEditor"):
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", variant)
        export.generate_module_export_file("Fixture")
        state = load_export_phase_state("Fixture")
        assert state.runtime_variant == variant
        source = state.decode_source(HEADER, configs.get_module_config("Fixture").api_macro)
        assert [decl.name for decl in source.declarations] == (["FData"] if variant == "DurinEditor" else [])


@pytest.mark.parametrize("conditional", [False, True])
def test_cached_export_cannot_hide_invalid_property_metadata(single_header_module, conditional):
    def publish(payload):
        source = f"DSTRUCT() struct FData {{ GENERATED_BODY()\nDPROPERTY({payload}) int32 Value;\n}};"
        if conditional:
            source = "#if 1\n" + source + "\n#endif\n"
        single_header_module.write_text(source, encoding="utf-8")
        export.generate_module_export_file("Fixture")

    publish("Edit")
    reflection.generate_reflection_files("Fixture")
    state = reflection_state_path("Fixture")
    output = utils.get_module_export_file_path("Fixture")
    original = state.read_bytes(), output.read_bytes(), output.stat().st_mtime_ns
    publish("InvalidFlag")
    for _ in range(2):
        export.generate_module_export_file("Fixture")
        with pytest.raises(ValueError, match="DHT-PROP001.*InvalidFlag"):
            reflection.generate_reflection_files("Fixture")
        assert (state.read_bytes(), output.read_bytes(), output.stat().st_mtime_ns) == original

    publish('Edit, Category="Updated"')
    reflection.generate_reflection_files("Fixture")
    assert state.read_bytes() != original[0]
    assert output.read_bytes() == original[1]


def test_reflection_decodes_only_headers_requiring_binding(single_header_module):
    module = configs.get_module_config("Fixture")
    other = "Public/Other.h"
    module.reflect_headers.append(other)
    (module.module_dir / other).write_text("DSTRUCT() struct Other { GENERATED_BODY() };", encoding="utf-8")

    def publish(category):
        single_header_module.write_text(
            'DSTRUCT() struct Actor { GENERATED_BODY() DPROPERTY(Edit, Category="' + category + '") int32 X; };',
            encoding="utf-8",
        )
        export.generate_module_export_file("Fixture")

    def reflect(expected):
        with (
            mock.patch.object(reflection, "load_export_phase_state", wraps=load_export_phase_state) as load,
            mock.patch.object(ExportPhaseState, "decode_source", autospec=True,
                              side_effect=ExportPhaseState.decode_source) as decode,
            mock.patch.object(reflection, "parse_reflection_header", side_effect=AssertionError("unexpected parse")),
        ):
            reflection.generate_reflection_files("Fixture")
            assert load.call_count == (1 if expected else 0)
            assert [call.args[1] for call in decode.call_args_list] == expected

    publish("First")
    reflect([HEADER, other])
    reflect([])
    output = utils.get_module_dht_output_dir("Fixture") / "Other.gen.cpp"
    original = output.read_bytes()
    output.unlink()
    reflect([])
    assert output.read_bytes() == original

    publish("Updated")
    output.write_bytes(b"damaged")
    reflect([HEADER])
    assert output.read_bytes() == original
    assert "Updated" in (output.parent / "Actor.gen.cpp").read_text(encoding="utf-8")


def test_nearer_export_reuses_source_but_invalidates_all_reflection(reflection_module, monkeypatch):
    module, exports = reflection_module
    monkeypatch.setattr(utils, "get_module_export_file_path", lambda name: module.module_dir / f"{name}.export")
    monkeypatch.setattr(configs, "collect_all_dependent_module_with_export_file", lambda _: ["Fixture", "Types"])
    export.generate_module_export_file("Fixture")
    reflection.generate_reflection_files("Fixture")
    source = utils.get_module_dht_output_dir("Fixture") / "Actor.gen.cpp"
    assert exports.Symbols["Game::FItem"].generated_symbol.helper_reference in source.read_text(encoding="utf-8")

    nearer = ExportedSymbolInfo("struct", "FItem", "Game::Local", "Game::Local::FItem", "Local.h", "TYPES_API")
    exports.Symbols[nearer.QualifiedName] = nearer
    save_module_export_file(exports)
    with (
        mock.patch.object(export, "read_source", wraps=export.read_source) as scan,
        mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse,
    ):
        export.generate_module_export_file("Fixture")
        reflection.generate_reflection_files("Fixture")
        scan.assert_not_called()
        assert [call.args[1] for call in parse.call_args_list] == module.reflect_headers
    digests = {name: utils.calc_sha256(utils.get_module_export_file_path(name)) for name in ("Types", "Fixture")}
    assert load_export_phase_state("Fixture").dependency_exports == {"Types": digests["Types"]}
    assert load_reflection_phase_state("Fixture").dependency_exports == digests
    assert nearer.generated_symbol.helper_reference in source.read_text(encoding="utf-8")


@pytest.mark.parametrize(("invalid", "error"), [
    ("DCLASS() class A { GENERATED_BODY() GENERATED_BODY() };", "duplicate GENERATED_BODY"),
    ("DPROPERTY() int32 Value;", "DPROPERTY requires a reflected record"),
    ("DCLASS() class A { GENERATED_BODY() DFUNCTION() void Run(; };", "unbalanced"),
    ("DCLASS() class A { GENERATED_BODY() DFUNCTION(BadFlag) void Run(); };", "BadFlag"),
    ("DENUM() enum class E { One = 1 DMETA() };", "only valid on an enumerator"),
    ("DSTRUCT() struct S { GENERATED_BODY() DPROPERTY() int32 Missing };", "missing field terminator"),
])
def test_malformed_marker_preserves_published_reflection(single_header_module, invalid, error):
    single_header_module.write_text("DCLASS() class A { GENERATED_BODY() };", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")

    def snapshot():
        return reflection_state_path("Fixture").read_bytes(), {
            path.name: path.read_bytes() for path in output.glob("*.gen.*")
        }

    before = snapshot()
    assert before[1]
    single_header_module.write_text(invalid, encoding="utf-8")
    with pytest.raises(ValueError, match=error):
        reflection.generate_reflection_files("Fixture")
    assert snapshot() == before


@pytest.mark.parametrize("version", [2, 3])
def test_upgrade_retries_interrupted_cleanup_without_reparsing(reflection_module, version):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    stale = output / "Removed.gen.cpp"
    pending = output / "Previous.gen.h"
    for path in (stale, pending):
        path.write_text("old", encoding="utf-8")
    state_path = reflection_state_path("Fixture")
    envelope = json.loads(state_path.read_bytes())
    payload = envelope["Payload"]
    payload["SchemaVersion"] = version
    payload["NativeLibClangFingerprint"] = DIGEST
    payload["GeneratedOutputs"].append(stale.name)
    payload["PendingCleanupOutputs"] = [pending.name, "Actor.gen.h"]
    envelope["PayloadDigest"] = sha256_bytes(canonical_json_bytes(payload))
    state_path.write_bytes(canonical_json_bytes(envelope))

    with mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse:
        with mock.patch.object(reflection, "_cleanup_stale_generated_outputs", side_effect=OSError("interrupted")):
            with pytest.raises(OSError, match="interrupted"):
                reflection.generate_reflection_files("Fixture")
        assert [call.args[1] for call in parse.call_args_list] == module.reflect_headers
        upgraded = load_reflection_phase_state("Fixture")
        assert upgraded.schema_version == 4
        assert upgraded.pending_cleanup_outputs == sorted([stale.name, pending.name])
        parse.reset_mock()
        reflection.generate_reflection_files("Fixture")
        parse.assert_not_called()
    assert not stale.exists() and not pending.exists()
    assert (output / "Actor.gen.h").is_file()
    assert not load_reflection_phase_state("Fixture").pending_cleanup_outputs


def test_interrupted_state_replace_keeps_previous_bundle(reflection_module):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    path = reflection_state_path("Fixture")
    previous = path.read_bytes()
    state = load_reflection_phase_state("Fixture")
    state.tool_fingerprint = "changed"
    with mock.patch("os.replace", side_effect=OSError("interrupted")):
        with pytest.raises(OSError, match="interrupted"):
            save_reflection_phase_state(state)
    assert path.read_bytes() == previous
    assert not list(path.parent.glob(f".{path.name}.*.tmp"))
    assert load_reflection_phase_state("Fixture").tool_fingerprint != "changed"

    path.write_bytes(previous[:len(previous) // 2])
    with mock.patch.object(reflection, "_resolve_reflection_header", wraps=reflection._resolve_reflection_header) as parse:
        reflection.generate_reflection_files("Fixture")
        assert [call.args[1] for call in parse.call_args_list] == module.reflect_headers
    assert set(load_reflection_phase_state("Fixture").results_by_header) == set(module.reflect_headers)


@pytest.mark.parametrize("name", ["../outside.gen.cpp", "C:outside.gen.h", "notes.txt"])
def test_legacy_cleanup_rejects_invalid_output_names(name):
    with pytest.raises(ValueError, match="invalid output name"):
        ReflectionPhaseState.from_json({
            "SchemaVersion": 3, "Module": "Fixture", "GeneratedOutputs": [name], "PendingCleanupOutputs": [],
        })


@pytest.mark.parametrize("damage", ["missing", "truncated", "legacy", "version", "shape", "identity",
                                    "absent", "tool", "stale", "marker"])
def test_reflection_recovers_locally_without_writing_export(single_header_module, damage):
    from durin_header_tool.parser import reflection_parser
    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    path = export_state_path("Fixture")
    envelope = json.loads(path.read_bytes())
    payload = envelope["Payload"]
    record = payload["Sources"][HEADER]
    if damage == "missing":
        path.unlink()
    elif damage == "truncated":
        path.write_bytes(b"{")
    elif damage == "stale":
        single_header_module.write_text(
            "DSTRUCT() struct FData { GENERATED_BODY() DPROPERTY() float Current; };", encoding="utf-8")
    else:
        if damage == "legacy":
            payload["SchemaVersion"] = 5
            payload["RawSymbolsByHeader"] = payload.pop("Sources")
        elif damage == "version":
            record["Version"] = 0
        elif damage == "shape":
            record["Source"][2] = [False]
        elif damage == "marker":
            record["Source"][-1] = []
        elif damage == "identity":
            record["Source"][0] = "Other.h"
        elif damage == "tool":
            payload["ToolFingerprint"] = "old-tool"
        else:
            payload["Sources"].clear()
        envelope["PayloadDigest"] = sha256_bytes(canonical_json_bytes(payload))
        path.write_bytes(canonical_json_bytes(envelope))
    before = path.read_bytes() if path.exists() else None
    with mock.patch.object(reflection_parser, "read_source", wraps=reflection_parser.read_source) as fallback:
        reflection.generate_reflection_files("Fixture")
        fallback.assert_called_once_with("Fixture", HEADER)
    assert (path.read_bytes() if path.exists() else None) == before
    if damage in {"version", "shape", "identity", "marker"}:
        # Warm Export trusts the envelope. The next projection repairs damaged records.
        export.generate_module_export_file("Fixture")
        assert path.read_bytes() == before
        utils.get_module_export_file_path("Fixture").unlink()
    if damage == "stale":
        assert "Current" in (utils.get_module_dht_output_dir("Fixture") / "Actor.gen.cpp").read_text()
    with mock.patch.object(export, "read_source", wraps=export.read_source) as scan:
        export.generate_module_export_file("Fixture")
        scan.assert_called_once_with("Fixture", HEADER)
    assert load_export_phase_state("Fixture").decode_source(HEADER, configs.get_module_config("Fixture").api_macro)


def test_prior_source_layout_regenerates_without_rewriting_public_export(single_header_module):
    from durin_header_tool.model.source import SOURCE_VERSION

    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    path = utils.get_module_export_file_path("Fixture")
    before = path.read_bytes(), path.stat().st_mtime_ns
    state = load_export_phase_state("Fixture")
    state.context_digest = "prior-source-layout"
    state.source_records[HEADER]["Version"] = 4
    save_export_phase_state(state)
    with mock.patch.object(export, "read_source", wraps=export.read_source) as scan:
        export.generate_module_export_file("Fixture")
        export.generate_module_export_file("Fixture")
        scan.assert_called_once_with("Fixture", HEADER)
    assert load_export_phase_state("Fixture").source_records[HEADER]["Version"] == SOURCE_VERSION
    assert (path.read_bytes(), path.stat().st_mtime_ns) == before
    with mock.patch.object(reflection, "parse_reflection_header", side_effect=AssertionError("unexpected parse")):
        reflection.generate_reflection_files("Fixture")


def test_interrupted_export_bundle_rebuilds_and_hands_off(single_header_module):
    from durin_header_tool.parser import reflection_parser
    single_header_module.write_text("DSTRUCT() struct First {};", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    state = export_state_path("Fixture")
    before = state.read_bytes()
    single_header_module.write_text("DSTRUCT() struct Second { GENERATED_BODY() };", encoding="utf-8")
    with mock.patch.object(export, "save_export_phase_state", side_effect=OSError("interrupted")):
        with pytest.raises(OSError, match="interrupted"):
            export.generate_module_export_file("Fixture")
    assert state.read_bytes() == before
    export.generate_module_export_file("Fixture")
    source = load_export_phase_state("Fixture").decode_source(HEADER, configs.get_module_config("Fixture").api_macro)
    assert source.declarations[0].name == "Second"
    with mock.patch.object(reflection_parser, "read_source", side_effect=AssertionError("unexpected parse")):
        reflection.generate_reflection_files("Fixture")
        reflection_state_path("Fixture").unlink()
        reflection.generate_reflection_files("Fixture")


@pytest.mark.parametrize("damaged", [b'{"SchemaVersion":12,"Module":"Fixture","Symbols":{}}', b'{"SchemaVersion":'])
def test_export_digest_repairs_incompatible_or_malformed_file(single_header_module, damaged, caplog):
    single_header_module.write_text("DSTRUCT() struct FData {};", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    path = utils.get_module_export_file_path("Fixture")
    expected = path.read_bytes()
    path.write_bytes(damaged)
    with mock.patch.object(export, "read_source", side_effect=AssertionError("unexpected scan")):
        export.generate_module_export_file("Fixture")
    assert path.read_bytes() == expected
    assert not any(record.levelno >= logging.WARNING for record in caplog.records)


def test_source_v5_positional_layout():
    from durin_header_tool.parser.declaration_reader import read_declarations
    from durin_header_tool.parser.source_context import HeaderSourceContext

    context = HeaderSourceContext(
        "namespace N { DCLASS() class C : public B { DFUNCTION() virtual void Run(int Value); }; }")
    source = read_declarations(context, "FIXTURE_API", "Test.h")
    method = ["Run", 1, ["void"], [["Value", ["int"], ""]], True, False, False, False]
    declaration = ["class", "C", [["N", False]], "B", False, "", 42, 85, 1,
                   [["DFUNCTION", 44, 55, False, False, 1]], [[55, "Run", 1, True, "", method, ""]],
                   0, 14, [], [], ""]
    annotations = [["DCLASS", "", 14, 1, 15, True], ["DFUNCTION", "", 44, 1, 45, True]]
    fixture = {"Version": 5, "Source": ["Test.h", "FIXTURE_API", [declaration], [], annotations]}
    assert canonical_json_bytes(source.to_json()) == canonical_json_bytes(fixture)
    assert SourceHeader.from_json(fixture) == source
