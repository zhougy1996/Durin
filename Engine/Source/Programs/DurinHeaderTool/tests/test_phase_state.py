from collections import Counter
from contextlib import contextmanager
import logging
import os
from pathlib import Path
import sys
from unittest import mock

import pytest

from durin_header_tool import config as configs
from durin_header_tool import io as utils
from durin_header_tool.config.module_config import DurinModuleConfig
from durin_header_tool.generators import module_export_file_generator as export
from durin_header_tool.generators import module_reflection_files_generator as reflection
from durin_header_tool.cache.phase_state import (
    ExportPhaseState,
    ReflectionPhaseState,
    export_state_path,
    load_export_phase_state,
    load_reflection_phase_state,
    reflection_state_path,
    save_export_phase_state,
    save_reflection_phase_state,
)
from durin_header_tool.model.export_info import (
    ExportedSymbolInfo, ModuleExportInfo, load_module_export_file, save_module_export_file,
)
from durin_header_tool.model.generated_output import generated_output_names
from durin_header_tool.model.source import SourceHeader
from durin_header_tool.parser import reflection_parser


HEADER = "Public/Fixture/Actor.h"


@contextmanager
def track_bindings():
    """Count actual bindings for both cached declarations and freshly parsed headers."""
    headers = []
    bind = reflection_parser.bind_reflection_header

    def record(module, raw, symbols=None):
        headers.append(raw.header)
        return bind(module, raw, symbols)

    with (
        mock.patch.object(reflection, "bind_reflection_header", record),
        mock.patch.object(reflection_parser, "bind_reflection_header", record),
    ):
        yield headers


def test_generated_output_collisions_are_rejected():
    with pytest.raises(ValueError, match="Actor.gen.cpp"):
        generated_output_names("Fixture", ["Public/A/Actor.h", "Public/B/Actor.hpp"])
    with pytest.raises(ValueError, match="Fixture.module.gen.cpp"):
        generated_output_names("Fixture", ["Public/Fixture.module.h"])
    if sys.platform in ("win32", "darwin"):
        with pytest.raises(ValueError, match="actor.gen.cpp"):
            generated_output_names("Fixture", ["Public/A/Actor.h", "Private/actor.hpp"])


def test_invalid_reflection_record_only_rebinds_that_header(reflection_module):
    reflection.generate_reflection_files("Fixture")
    state = load_reflection_phase_state("Fixture")
    state.results_by_header[HEADER] = state.results_by_header["Public/Fixture/Pawn.h"]
    save_reflection_phase_state(state)
    with track_bindings() as bound:
        reflection.generate_reflection_files("Fixture")
        assert bound == [HEADER]
        bound.clear()
        reflection.generate_reflection_files("Fixture")
        assert not bound


@pytest.fixture
def reflection_module(tmp_path, monkeypatch):
    monkeypatch.setattr(utils, "get_module_dht_state_dir", lambda _: tmp_path / "State")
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
    with track_bindings() as bound:
        reflection.generate_reflection_files("Fixture")
        assert Counter(bound) == Counter(module.reflect_headers)
        bound.clear()
        header = output / "Actor.gen.h"
        source = output / "Pawn.gen.cpp"
        expected = header.read_bytes(), source.read_bytes()
        with mock.patch.object(reflection, "load_available_symbols") as load:
            timestamps = {p: p.stat().st_mtime_ns for p in output.glob("*.gen.*")}
            reflection.generate_reflection_files("Fixture")
            assert {p: p.stat().st_mtime_ns for p in timestamps} == timestamps
            header.unlink()
            source.write_bytes(b"damaged")
            reflection.generate_reflection_files("Fixture")
            assert (header.read_bytes(), source.read_bytes()) == expected
            load.assert_not_called()
            assert not bound

        path = module.module_dir / HEADER
        path.write_text("\n" + path.read_text(encoding="utf-8"), encoding="utf-8")
        reflection.generate_reflection_files("Fixture")
        assert bound == [HEADER]
        assert header.read_bytes() != expected[0]


def test_mixed_repair_and_edit_preserve_unchanged_timestamps(reflection_module):
    module, _ = reflection_module
    actor, pawn = module.reflect_headers
    unchanged = "Public/Fixture/Other.h"
    pawn_path = module.module_dir / pawn
    pawn_text = pawn_path.read_text(encoding="utf-8")
    (module.module_dir / unchanged).write_text(pawn_text.replace("FPawn", "FOther"), encoding="utf-8")
    module.reflect_headers[:] = [pawn, unchanged, actor]
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    actor_header = output / "Actor.gen.h"
    before = actor_header.read_bytes()
    repaired = output / "Pawn.gen.cpp"
    expected = repaired.read_bytes()
    repaired.write_bytes(b"damaged")
    edited = module.module_dir / actor
    edited.write_text("\n" + edited.read_text(encoding="utf-8"), encoding="utf-8")
    untouched = [output / name for name in ("Pawn.gen.h", "Other.gen.h", "Other.gen.cpp", "Fixture.module.gen.cpp")]
    timestamps = [path.stat().st_mtime_ns for path in untouched]

    with track_bindings() as bound:
        reflection.generate_reflection_files("Fixture")
    assert bound == [actor]
    assert actor_header.read_bytes() != before
    assert repaired.read_bytes() == expected
    assert [path.stat().st_mtime_ns for path in untouched] == timestamps


def test_module_source_repair_without_rebinding(reflection_module):
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    source = output / "Fixture.module.gen.cpp"
    expected = source.read_bytes()
    assert b'Durin::RegisterCompiledInPackage("Fixture")' in expected

    with track_bindings() as bound:
        source.unlink()
        reflection.generate_reflection_files("Fixture")
        assert source.read_bytes() == expected
        source.write_bytes(b"damaged")
        reflection.generate_reflection_files("Fixture")
        assert source.read_bytes() == expected
        assert not bound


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

    # Reproject the unchanged function from the private source record.
    with item.open("a", encoding="utf-8") as stream:
        stream.write("\n")
    with mock.patch.object(export, "read_source", wraps=export.read_source) as parse:
        export.generate_module_export_file("Types")
        parse.assert_called_once_with("Types", "Public/Item.h")
    assert path.read_bytes() == original
    assert path.stat().st_mtime_ns == modified
    with track_bindings() as bound:
        reflection.generate_reflection_files("Fixture")
    assert not bound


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
    before = source.read_bytes()
    with track_bindings() as bound:
        generate("int Value = 123")
        assert source.read_bytes() != before
        assert (path.read_bytes(), path.stat().st_mtime_ns) == original
        assert bound == ["Public/Base.h"]
        bound.clear()
        generate("int Value = 123", " : public ARoot")
        inherited = path.read_bytes()
        assert inherited != original[0]
        assert Counter(bound) == Counter(["Public/Base.h", "Public/Derived.h"])
        bound.clear()
        with pytest.raises(ValueError, match="hides reflected ancestor"):
            generate("float Value = 1.5f", " : public ARoot")
        assert path.read_bytes() != inherited
        assert Counter(bound) == Counter(["Public/Base.h", "Public/Derived.h"])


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
    ("CACHE_FINGERPRINT", "cache-a", "cache-b"),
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
        track_bindings() as bound,
    ):
        generate()
        if setting == "CACHE_FINGERPRINT":
            # A new command identity must still reuse the parsed source and binding.
            monkeypatch.setattr(configs, "TOOL_FINGERPRINT", "different-tool")
            generate()
        scan.assert_not_called()
        assert not bound
        monkeypatch.setattr(configs, setting, after)
        generate()
        generate()
        scan.assert_called_once_with("Fixture", HEADER)
        assert bound == [HEADER]


def test_reconstruct_missing_files_from_phase_caches(single_header_module):
    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export_path = utils.get_module_export_file_path("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    export.generate_module_export_file("Fixture")
    reflection.generate_reflection_files("Fixture")
    paths = [export_path, *(output / name for name in generated_output_names("Fixture", [HEADER]))]
    expected = {path: path.read_bytes() for path in paths}
    for path in paths:
        path.unlink()

    with (
        mock.patch.object(export, "read_source") as scan,
        track_bindings() as bound,
    ):
        export.generate_module_export_file("Fixture")
        reflection.generate_reflection_files("Fixture")
        scan.assert_not_called()
        assert not bound

    assert {path: path.read_bytes() for path in paths} == expected


def test_export_reuses_serialized_records_across_edits_and_removals(single_header_module):
    module = configs.get_module_config("Fixture")
    empty, other = "Public/Empty.h", "Public/Other.h"
    module.reflect_headers.extend([empty, other])
    single_header_module.write_text("DSTRUCT() struct First {};", encoding="utf-8")
    (module.module_dir / empty).write_text("// no declarations", encoding="utf-8")
    (module.module_dir / other).write_text("DSTRUCT() struct Other {};", encoding="utf-8")
    path = utils.get_module_export_file_path("Fixture")

    def generate(expected):
        with (
            mock.patch.object(export, "read_source", wraps=export.read_source) as scan,
            mock.patch.object(SourceHeader, "to_json", autospec=True, side_effect=SourceHeader.to_json) as encode,
        ):
            export.generate_module_export_file("Fixture")
        assert Counter(call.args[1] for call in scan.call_args_list) == Counter(expected)
        assert Counter(call.args[0].header for call in encode.call_args_list) == Counter(expected)
        return set(load_module_export_file(path).Symbols)

    assert generate([HEADER, empty, other]) == {"First", "Other"}
    with mock.patch.object(ExportPhaseState, "decode_source", side_effect=AssertionError("warm decode")):
        generate([])
        stat = single_header_module.stat()
        os.utime(single_header_module, ns=(stat.st_atime_ns, stat.st_mtime_ns + 2_000_000_000))
        generate([])

    single_header_module.write_text("DSTRUCT() struct Replacement {};", encoding="utf-8")
    assert generate([HEADER]) == {"Replacement", "Other"}
    module.reflect_headers.remove(other)
    assert generate([]) == {"Replacement"}

    # A warm export skips decoding. A forced projection repairs only the bad record.
    state = load_export_phase_state("Fixture")
    state.source_records[empty] = {}
    save_export_phase_state(state)
    generate([])
    path.unlink()
    assert generate([empty]) == {"Replacement"}
    path.unlink()
    generate([])


def test_export_cache_switches_runtime_variant(single_header_module, monkeypatch):
    single_header_module.write_text(
        """#if DURIN_WITH_EDITORONLY_DATA
DSTRUCT() struct FData {};
#endif
""", encoding="utf-8")
    for variant in ("DurinEditor", "DurinGame", "DurinEditor"):
        monkeypatch.setattr(configs, "RUNTIME_VARIANT", variant)
        export.generate_module_export_file("Fixture")
        public = load_module_export_file(utils.get_module_export_file_path("Fixture"))
        assert set(public.Symbols) == ({"FData"} if variant == "DurinEditor" else set())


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
    source = utils.get_module_dht_output_dir("Fixture") / "Actor.gen.cpp"
    output = utils.get_module_export_file_path("Fixture")
    original = source.read_bytes(), output.read_bytes(), output.stat().st_mtime_ns
    publish("InvalidFlag")
    for _ in range(2):
        export.generate_module_export_file("Fixture")
        with pytest.raises(ValueError, match="DHT-PROP001.*InvalidFlag"):
            reflection.generate_reflection_files("Fixture")
        assert (source.read_bytes(), output.read_bytes(), output.stat().st_mtime_ns) == original

    publish('Edit, Category="Updated"')
    reflection.generate_reflection_files("Fixture")
    assert b"Updated" in source.read_bytes()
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
            mock.patch.object(reflection_parser, "read_source", side_effect=AssertionError("unexpected parse")),
        ):
            reflection.generate_reflection_files("Fixture")
            assert Counter(call.args[1] for call in decode.call_args_list) == Counter(expected)
            if not expected:
                load.assert_not_called()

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
        track_bindings() as bound,
    ):
        export.generate_module_export_file("Fixture")
        reflection.generate_reflection_files("Fixture")
        scan.assert_not_called()
        assert Counter(bound) == Counter(module.reflect_headers)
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


def test_upgrade_retries_interrupted_cleanup_without_reparsing(reflection_module):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    output = utils.get_module_dht_output_dir("Fixture")
    stale = output / "Removed.gen.cpp"
    pending = output / "Previous.gen.h"
    # A directory at an obsolete file path makes unlink fail on every platform.
    stale.mkdir()
    pending.write_text("old", encoding="utf-8")
    state = load_reflection_phase_state("Fixture")
    state.schema_version -= 1
    state.generated_outputs.append(stale.name)
    state.pending_cleanup_outputs = [pending.name, "Actor.gen.h"]
    save_reflection_phase_state(state)

    with track_bindings() as bound:
        with pytest.raises(OSError):
            reflection.generate_reflection_files("Fixture")
        assert Counter(bound) == Counter(module.reflect_headers)
        stale.rmdir()
        stale.write_text("old", encoding="utf-8")
        bound.clear()
        reflection.generate_reflection_files("Fixture")
        assert not bound
    assert not stale.exists() and not pending.exists()
    assert (output / "Actor.gen.h").is_file()


def test_interrupted_state_replace_keeps_previous_bundle(reflection_module):
    module, _ = reflection_module
    reflection.generate_reflection_files("Fixture")
    path = reflection_state_path("Fixture")
    previous = path.read_bytes()
    files = set(path.parent.iterdir())
    state = load_reflection_phase_state("Fixture")
    state.tool_fingerprint = "changed"
    with mock.patch("os.replace", side_effect=OSError("interrupted")):
        with pytest.raises(OSError, match="interrupted"):
            save_reflection_phase_state(state)
    assert path.read_bytes() == previous
    assert set(path.parent.iterdir()) == files

    path.write_bytes(previous[:len(previous) // 2])
    with track_bindings() as bound:
        reflection.generate_reflection_files("Fixture")
        assert Counter(bound) == Counter(module.reflect_headers)
        bound.clear()
        reflection.generate_reflection_files("Fixture")
        assert not bound


@pytest.mark.parametrize("name", ["../outside.gen.cpp", "C:outside.gen.h", "notes.txt"])
def test_legacy_cleanup_rejects_invalid_output_names(name):
    with pytest.raises(ValueError, match="invalid output name"):
        ReflectionPhaseState.from_json({
            "SchemaVersion": ReflectionPhaseState.schema_version - 1,
            "Module": "Fixture", "GeneratedOutputs": [name], "PendingCleanupOutputs": [],
        })


@pytest.mark.parametrize("damage", ["missing", "truncated", "checksum", "legacy", "malformed", "absent", "tool", "stale"])
def test_reflection_recovers_locally_without_writing_export(single_header_module, damage):
    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    path = export_state_path("Fixture")
    if damage == "missing":
        path.unlink()
    elif damage == "truncated":
        path.write_bytes(b"{")
    elif damage == "checksum":
        path.write_bytes(path.read_bytes().replace(b"FData", b"FOldX"))
    elif damage == "stale":
        single_header_module.write_text(
            "DSTRUCT() struct FData { GENERATED_BODY() DPROPERTY() float Current; };", encoding="utf-8")
    else:
        state = load_export_phase_state("Fixture")
        if damage == "legacy":
            state.schema_version -= 1
        elif damage == "malformed":
            state.source_records[HEADER] = {}
        elif damage == "tool":
            state.tool_fingerprint = "old-tool"
        else:
            state.source_records.clear()
        save_export_phase_state(state)
    before = path.read_bytes() if path.exists() else None
    with mock.patch.object(reflection_parser, "read_source", wraps=reflection_parser.read_source) as fallback:
        reflection.generate_reflection_files("Fixture")
        fallback.assert_called_once_with("Fixture", HEADER)
    assert (path.read_bytes() if path.exists() else None) == before
    if damage == "malformed":
        # Warm Export trusts the envelope. The next projection repairs damaged records.
        export.generate_module_export_file("Fixture")
        assert path.read_bytes() == before
        utils.get_module_export_file_path("Fixture").unlink()
    if damage == "stale":
        assert "Current" in (utils.get_module_dht_output_dir("Fixture") / "Actor.gen.cpp").read_text()
    with mock.patch.object(export, "read_source", wraps=export.read_source) as scan:
        export.generate_module_export_file("Fixture")
        scan.assert_called_once_with("Fixture", HEADER)
    reflection_state_path("Fixture").unlink()
    with mock.patch.object(reflection_parser, "read_source", side_effect=AssertionError("unexpected parse")):
        reflection.generate_reflection_files("Fixture")


def test_prior_source_layout_regenerates_without_rewriting_public_export(single_header_module):
    from durin_header_tool.model.source import SOURCE_VERSION

    single_header_module.write_text("DSTRUCT() struct FData { GENERATED_BODY() };", encoding="utf-8")
    export.generate_module_export_file("Fixture")
    path = utils.get_module_export_file_path("Fixture")
    before = path.read_bytes(), path.stat().st_mtime_ns
    state = load_export_phase_state("Fixture")
    state.context_digest = "prior-source-layout"
    state.source_records[HEADER]["Version"] = SOURCE_VERSION - 1
    save_export_phase_state(state)
    with mock.patch.object(export, "read_source", wraps=export.read_source) as scan:
        export.generate_module_export_file("Fixture")
        export.generate_module_export_file("Fixture")
        scan.assert_called_once_with("Fixture", HEADER)
    assert (path.read_bytes(), path.stat().st_mtime_ns) == before
    with mock.patch.object(reflection_parser, "read_source", side_effect=AssertionError("unexpected parse")):
        reflection.generate_reflection_files("Fixture")


def test_interrupted_export_bundle_rebuilds_and_hands_off(single_header_module):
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
    with mock.patch.object(reflection_parser, "read_source", side_effect=AssertionError("unexpected parse")):
        reflection.generate_reflection_files("Fixture")
        reflection_state_path("Fixture").unlink()
        reflection.generate_reflection_files("Fixture")
    assert b"Second" in (utils.get_module_dht_output_dir("Fixture") / "Actor.gen.cpp").read_bytes()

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
