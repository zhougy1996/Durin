from collections.abc import Iterable
from dataclasses import dataclass
import re

from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for

# Marker order determines which invalid annotation is diagnosed first.
_MARKERS = ("DMETA", "DCLASS", "DSTRUCT", "DENUM", "DPROPERTY", "DFUNCTION", "GENERATED_BODY")
_MARKER = r"\b(" + "|".join(_MARKERS) + r")\b"
# Uppercase names can have mixed-case suffixes, e.g. parameter counts.
MACRO_CALL = r"\b(?P<call>[A-Z][A-Z0-9]*_\w+|[A-Z][A-Z0-9]+)\b(?=\s*(?:\(|/[/*]))"
_EDIT = re.compile(r"^[ \t]*#[ \t]*include\b[^\r\n]*|" + _MARKER + r"\s*\(|" + MACRO_CALL, re.M)
_EMBEDDED = re.compile(_MARKER + r"|#")


def skip_trivia(context: HeaderSourceContext, start: int) -> int:
    source = context.source
    while start < len(source) and (source[start].isspace() or context.scanner.is_comment_position(start)):
        start += 1
    return start


def standalone_macro_end(context: HeaderSourceContext, token: re.Match) -> int | None:
    """Accept a complete call on its own line, never a wrapper around reflection."""
    source, scanner = context.source, context.scanner
    start = source.rfind("\n", 0, token.start()) + 1
    if token.group() in _MARKERS or skip_trivia(context, start) != token.start():
        return None
    opening = skip_trivia(context, token.end())
    close = scanner.find_matching_parenthesis(opening)
    if close is None or any(scanner.is_code_position(m.start()) for m in _EMBEDDED.finditer(source, opening, close)):
        return None
    end = close + 1
    pos = skip_trivia(context, end)
    if pos < len(source) and source[pos] == ";":
        pos = skip_trivia(context, pos + 1)
    if pos < len(source) and "\n" not in source[end:pos]:
        return None
    return end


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


@dataclass
class _AnnotationUses:
    metadata: dict[int, _DMetaUse]
    function_lines: list[int]


def _replacement(macro: str, payload: str, line: int, column: int, uses: _AnnotationUses) -> str:
    if macro == "GENERATED_BODY":
        return "void DHT_GENERATED_BODY();"

    prefix = macro
    if macro == "DCLASS":
        _class_specifiers_from_payload(payload, line, column)
    elif macro == "DPROPERTY":
        _validate_property_payload(payload, line, column)
    elif macro == "DFUNCTION":
        from durin_header_tool.parser.function_parser import function_metadata
        function_metadata(payload, f"DFUNCTION at line {line}, column {column}")
    else:
        _display_name_from_payload(payload, macro, line, column)
        if macro == "DMETA":
            use_id = len(uses.metadata)
            uses.metadata[use_id] = _DMetaUse(line, column)
            prefix = f"DMETA:{use_id}"

    if macro == "DFUNCTION":
        uses.function_lines.append(line)
    annotation = f'__attribute__((annotate("{_annotation_payload(prefix, payload)}")))'
    if macro in ("DCLASS", "DSTRUCT", "DENUM"):
        return f"{annotation} void DHT_{macro[1:]}_{line}_{column}();"
    return annotation


def _make_dht_parse_source(source: str, *, context: HeaderSourceContext | None = None,
                           local_macros=()) -> tuple[str, _AnnotationUses]:
    context = source_context_for(source, context)
    source, scanner = context.source, context.scanner
    uses = _AnnotationUses({}, [])
    pieces = []
    pending = {name: [] for name in _MARKERS}
    search = copied = 0
    while match := _EDIT.search(source, search):
        search = match.end()
        if not scanner.is_code_position(match.start()):
            continue
        if match["call"]:
            # A raw call without a semicolon can swallow Clang's next annotation.
            end = standalone_macro_end(context, match)
            if end is not None:
                search = end
                next_token = skip_trivia(context, end)
                if match["call"] not in local_macros and _EMBEDDED.match(source, next_token):
                    pieces.append(source[copied:end] + ";")
                    copied = end
            continue
        macro = match[1]
        if macro is None:
            # Drop the include, leaving the original newline in the next slice.
            pieces.append(source[copied:match.start()])
            copied = search
            continue
        line, column = scanner.line_column(match.start())
        if source[match.start() - column + 1:match.start()].lstrip().startswith("#"):
            continue
        close = scanner.find_matching_parenthesis(match.end() - 1)
        pieces.append(source[copied:match.start()])
        pending[macro].append((len(pieces), match, close, line, column))
        pieces.append("")
        if close is not None:
            search = copied = close + 1

    # Fill the reserved slots in validation order without rescanning edited text.
    for macro, calls in pending.items():
        for slot, match, close, line, column in calls:
            if close is None:
                raise ValueError(f"{macro} at line {line}, column {column}: missing closing ')'")
            payload = source[match.end():close]
            text = _replacement(macro, payload, line, column, uses)
            text = text.replace("\r\n", " ").replace("\r", " ").replace("\n", " ")
            pieces[slot] = text + "\n" * source.count("\n", match.start(), close)
    if not pieces:
        return source, uses
    pieces.append(source[copied:])
    return "".join(pieces), uses


def make_dht_parse_source(source: str) -> str:
    return _make_dht_parse_source(source)[0]


def _dmeta_use_id(annotation: str) -> int | None:
    match = re.match(r"^DMETA:(\d+)(?:,|$)", annotation)
    return int(match.group(1)) if match else None
