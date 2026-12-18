from collections.abc import Iterable
from dataclasses import dataclass
import re

from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for

_INCLUDE_PATTERN = re.compile(r'^[ \t]*#[ \t]*include\b[^\r\n]*$', re.MULTILINE)


@dataclass(frozen=True)
class _DMetaUse:
    line: int
    column: int


@dataclass(frozen=True)
class _ClassSpecifiers:
    is_abstract: bool = False
    no_class_default_object: bool = False
    display_name: str = ""
    default_object_name: str = ""
    legacy_names: tuple[str, ...] = ()


def _annotation_payload(prefix: str, payload: str) -> str:
    payload = payload.strip().replace("\\", "\\\\").replace('"', '\\"')
    return f'{prefix},{payload}' if payload else prefix


def annotation_fields(entries: Iterable[str]) -> tuple[tuple[str, str | None], ...]:
    # Preserve duplicates and distinguish bare flags from explicitly empty values.
    fields = []
    for entry in entries:
        key, sep, value = entry.partition("=")
        fields.append((key.strip(), value.strip() if sep else None))
    return tuple(fields)


def _macro_arguments(payload: str, location: str) -> list[str]:
    try:
        return CppSourceScanner(payload).split_macro_arguments()
    except ValueError as error:
        raise ValueError(f"{location}: {error}") from None


def _unescape_string_literal(value: str) -> str:
    return CppSourceScanner.unescape_string_literal(value)


def _qualified_name_list(raw_value: str, key: str, location: str) -> list[str]:
    match = re.fullmatch(r'"((?:\\.|[^"\\])*)"', raw_value.strip())
    if not match:
        raise ValueError(f"{location}: {key} requires a quoted semicolon-separated list")
    entries = _unescape_string_literal(match.group(1)).split(";")
    names: list[str] = []
    for raw_entry in entries:
        name = raw_entry.strip()
        if not re.fullmatch(r'[A-Za-z_]\w*(?:::[A-Za-z_]\w*)+', name):
            raise ValueError(f"{location}: {key} entries require qualified C++ identifiers")
        if name in names:
            raise ValueError(f"{location}: duplicate {key} entry '{name}'")
        names.append(name)
    return names


def _property_name_list(raw_value: str, key: str, location: str) -> list[str]:
    match = re.fullmatch(r'"((?:\\.|[^"\\])*)"', raw_value.strip())
    if not match:
        raise ValueError(f"{location}: {key} requires a quoted semicolon-separated list")
    names: list[str] = []
    for raw_entry in _unescape_string_literal(match.group(1)).split(";"):
        name = raw_entry.strip()
        if not re.fullmatch(r"[A-Za-z_]\w*", name):
            raise ValueError(f"{location}: {key} entries require unqualified C++ identifiers")
        if name in names:
            raise ValueError(f"{location}: duplicate {key} entry '{name}'")
        names.append(name)
    return names


def _validate_property_payload(payload: str, line: int, column: int) -> None:
    location = f"DPROPERTY at line {line}, column {column}"
    seen_keys: set[str] = set()
    for raw_entry in _macro_arguments(payload, location):
        key, separator, raw_value = raw_entry.strip().partition("=")
        key = key.strip()
        if key != "LegacyNames":
            continue
        if not separator:
            raise ValueError(f"{location}: {key} requires a value")
        if key in seen_keys:
            raise ValueError(f"{location}: duplicate {key} metadata")
        seen_keys.add(key)
        if key == "LegacyNames":
            _property_name_list(raw_value, key, location)


def _display_name_from_payload(payload: str, macro_name: str, line: int, column: int) -> str:
    location = f"{macro_name} at line {line}, column {column}"
    if not payload.strip():
        return ""

    fields = annotation_fields(_macro_arguments(payload, location))

    display_name = ""
    seen_keys: set[str] = set()
    allowed_keys = (
        ("DisplayName", "LegacyNames")
        if macro_name in ("DSTRUCT", "DENUM")
        else ("DisplayName",)
    )
    checked_script = False
    for key, raw_value in fields:
        if not key and raw_value is None:
            raise ValueError(f"{location}: empty metadata entry")
        if key.startswith("Script"):
            if not checked_script:
                allowed = {"ScriptName", "ScriptNoExport"}
                if macro_name in ("DSTRUCT", "DENUM"):
                    allowed.add("ScriptType")
                script_exposure(fields, allowed, location)
                checked_script = True
            continue
        if raw_value is None:
            raise ValueError(f"{location}: metadata '{key}' requires = \"...\"")
        if key not in allowed_keys:
            raise ValueError(f"{location}: unsupported metadata key '{key}'")
        if key in seen_keys:
            raise ValueError(f"{location}: duplicate {key} metadata")
        seen_keys.add(key)
        if key == "LegacyNames":
            _qualified_name_list(raw_value, key, location)
            continue

        match = re.fullmatch(r'"((?:\\.|[^"\\])*)"', raw_value)
        if not match:
            raise ValueError(f"{location}: DisplayName requires a quoted string")
        display_name = _unescape_string_literal(match.group(1))
    return display_name


def _class_specifiers_from_payload(
    payload: str, line: int, column: int
) -> _ClassSpecifiers:
    location = f"DCLASS at line {line}, column {column}"
    if not payload.strip():
        return _ClassSpecifiers()

    entries = _macro_arguments(payload, location)

    is_abstract = False
    no_class_default_object = False
    metadata: dict[str, str] = {}
    legacy_names: list[str] = []
    seen_metadata: set[str] = set()
    for raw_entry in entries:
        entry = raw_entry.strip()
        if not entry:
            raise ValueError(f"{location}: empty class specifier")
        key, separator, raw_value = entry.partition("=")
        key = key.strip()
        if key.startswith("Script"):
            continue  # validated and retained by script_exposure
        if not separator:
            if key not in ("Abstract", "NoClassDefaultObject"):
                raise ValueError(f"{location}: unsupported class specifier '{key}'")
            if key == "Abstract":
                if is_abstract:
                    raise ValueError(f"{location}: duplicate Abstract class specifier")
                is_abstract = True
            else:
                if no_class_default_object:
                    raise ValueError(f"{location}: duplicate NoClassDefaultObject class specifier")
                no_class_default_object = True
            continue

        if key not in ("DisplayName", "DefaultObjectName", "LegacyNames"):
            raise ValueError(f"{location}: unsupported class metadata key '{key}'")
        if key in seen_metadata:
            raise ValueError(f"{location}: duplicate {key} class metadata")
        seen_metadata.add(key)
        if key == "LegacyNames":
            legacy_names = _qualified_name_list(raw_value, key, location)
            continue
        raw_value = raw_value.strip()
        match = re.fullmatch(r'"((?:\\.|[^"\\])*)"', raw_value)
        if not match:
            raise ValueError(f"{location}: {key} requires a quoted string")
        metadata[key] = _unescape_string_literal(match.group(1))

    return _ClassSpecifiers(
        is_abstract=is_abstract,
        no_class_default_object=no_class_default_object,
        display_name=metadata.get("DisplayName", ""),
        default_object_name=metadata.get("DefaultObjectName", ""),
        legacy_names=tuple(legacy_names),
    )


def _replace_macro_calls(source: str, macro_name: str, replacement, *, context: HeaderSourceContext | None = None) -> str:
    pattern = re.compile(rf"\b{re.escape(macro_name)}\s*\(")
    scanner = source_context_for(source, context).scanner
    search_from = 0
    pieces: list[str] = []
    output_from = 0
    while match := pattern.search(source, search_from):
        if not scanner.is_code_position(match.start()):
            search_from = match.end()
            continue
        line, column = scanner.line_column(match.start())
        line_start = match.start() - column + 1
        if source[line_start:match.start()].lstrip().startswith("#"):
            search_from = match.end()
            continue

        closing_parenthesis = scanner.find_matching_parenthesis(match.end() - 1)
        if closing_parenthesis is None:
            raise ValueError(f"{macro_name} at line {line}, column {column}: missing closing ')'")

        payload = source[match.end():closing_parenthesis]
        # Macro payloads may span lines, but the synthetic annotation must not
        # retain those line breaks in addition to the padding below. Doubling
        # them shifts every later Clang cursor and can make source recovery
        # associate properties with the following reflected type.
        replacement_text = replacement(payload, line, column)
        replacement_text = replacement_text.replace("\r\n", " ").replace("\r", " ").replace("\n", " ")
        replacement_text += "\n" * payload.count("\n")
        pieces.extend((source[output_from:match.start()], replacement_text))
        output_from = closing_parenthesis + 1
        search_from = closing_parenthesis + 1
    if not pieces:
        # Keep snapshot identity when no marker was rewritten.
        return source
    pieces.append(source[output_from:])
    return "".join(pieces)


def _make_dht_parse_source(source: str, *, context: HeaderSourceContext | None = None) -> tuple[str, dict[int, _DMetaUse]]:
    # Includes are deliberately not part of DHT's semantic input. Replacing
    # directive text while retaining its newline keeps every later source
    # location stable for generated-body and metadata diagnostics.
    if context is not None:
        source = source_context_for(source, context).source
    stripped_source = _INCLUDE_PATTERN.sub("", source)
    if stripped_source != source:
        source = stripped_source
        context = None
    dmeta_uses: dict[int, _DMetaUse] = {}

    def rewrite_marker(macro_name: str, replacement) -> None:
        nonlocal source, context
        if context is None or context.source is not source:
            context = HeaderSourceContext(source)
        source = _replace_macro_calls(source, macro_name, replacement, context=context)

    def replace_dmeta(payload: str, line: int, column: int) -> str:
        _display_name_from_payload(payload, "DMETA", line, column)
        use_id = len(dmeta_uses)
        dmeta_uses[use_id] = _DMetaUse(line, column)
        return f'__attribute__((annotate("{_annotation_payload(f"DMETA:{use_id}", payload)}")))'

    # Record DMETA before rewriting other markers so diagnostics retain its
    # original source location even when markers share a line.
    rewrite_marker("DMETA", replace_dmeta)
    def replace_dclass(payload: str, line: int, column: int) -> str:
        _class_specifiers_from_payload(payload, line, column)
        return (
            f'__attribute__((annotate("{_annotation_payload("DCLASS", payload)}"))) '
            f"void DHT_CLASS_{line}_{column}();"
        )

    rewrite_marker("DCLASS", replace_dclass)
    def replace_dstruct(payload: str, line: int, column: int) -> str:
        _display_name_from_payload(payload, "DSTRUCT", line, column)
        return (
            f'__attribute__((annotate("{_annotation_payload("DSTRUCT", payload)}"))) '
            f"void DHT_STRUCT_{line}_{column}();"
        )

    rewrite_marker("DSTRUCT", replace_dstruct)

    def replace_denum(payload: str, line: int, column: int) -> str:
        _display_name_from_payload(payload, "DENUM", line, column)
        return (
            f'__attribute__((annotate("{_annotation_payload("DENUM", payload)}"))) '
            f"void DHT_ENUM_{line}_{column}();"
        )

    rewrite_marker("DENUM", replace_denum)
    def replace_dproperty(payload: str, line: int, column: int) -> str:
        _validate_property_payload(payload, line, column)
        return f'__attribute__((annotate("{_annotation_payload("DPROPERTY", payload)}")))'

    rewrite_marker("DPROPERTY", replace_dproperty)

    def replace_dfunction(payload: str, line: int, column: int) -> str:
        from durin_header_tool.parser.function_parser import function_metadata
        function_metadata(payload, f"DFUNCTION at line {line}, column {column}")
        return f'__attribute__((annotate("{_annotation_payload("DFUNCTION", payload)}")))'

    rewrite_marker("DFUNCTION", replace_dfunction)
    rewrite_marker(
        "GENERATED_BODY",
        lambda _payload, _line, _column: "void DHT_GENERATED_BODY();",
    )
    return source, dmeta_uses


def make_dht_parse_source(source: str) -> str:
    return _make_dht_parse_source(source)[0]


def _dmeta_use_id(annotation: str) -> int | None:
    match = re.match(r"^DMETA:(\d+)(?:,|$)", annotation)
    return int(match.group(1)) if match else None
