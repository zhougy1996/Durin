"""Validate reflection annotations directly against the active source snapshot."""
from functools import lru_cache
from dataclasses import dataclass
import re

from durin_header_tool.model.source import MARKERS, TYPE_MARKERS, Annotation
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.source_context import HeaderSourceContext

ANNOTATION_CALL = r"\b(" + "|".join(MARKERS) + r")\b(?=\s*\()"
# Uppercase names can have mixed-case suffixes, e.g. parameter counts.
MACRO_CALL = r"\b(?P<call>[A-Z][A-Z0-9]*_\w+|[A-Z][A-Z0-9]+)\b(?=\s*(?:\(|/[/*]))"
_CALL = re.compile(ANNOTATION_CALL + r"\s*\(")
_EMBEDDED = re.compile(ANNOTATION_CALL + r"|#")


def skip_trivia(context: HeaderSourceContext, start: int) -> int:
    source = context.source
    while start < len(source) and (source[start].isspace() or context.scanner.is_comment_position(start)):
        start += 1
    return start


def standalone_macro_end(context: HeaderSourceContext, token: re.Match) -> int | None:
    """Accept a complete call on its own line, never a wrapper around reflection."""
    source, scanner = context.source, context.scanner
    start = source.rfind("\n", 0, token.start()) + 1
    if token.group() in MARKERS or skip_trivia(context, start) != token.start():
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
    export_only: bool = False


AnnotationEntries = tuple[tuple[str, str | None], ...]


@lru_cache(maxsize=512)
def _payload_fields(payload: str) -> AnnotationEntries:
    # Validation and model construction share immutable fields, never source locations.
    if not payload:
        return ()
    fields = []
    for entry in CppSourceScanner(payload).split_macro_arguments():
        key, sep, value = entry.partition("=")
        fields.append((key.strip(), value.strip() if sep else None))
    return tuple(fields)


def annotation_entries(annotation: Annotation) -> AnnotationEntries:
    return _payload_fields(annotation.payload.strip())


def _validated_fields(payload: str, location: str) -> AnnotationEntries:
    try:
        return _payload_fields(payload.strip())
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


@dataclass(frozen=True)
class PropertyAnnotation:
    entries: AnnotationEntries
    legacy_names: tuple[str, ...]


def parse_property_annotation(payload: str, location: str = "DPROPERTY") -> PropertyAnnotation:
    entries = _validated_fields(payload, location)
    legacy_names = ()
    for key, value in entries:
        if key != "LegacyNames":
            continue
        if value is None:
            raise ValueError(f"{location}: {key} requires a value")
        if legacy_names:
            raise ValueError(f"{location}: duplicate {key} metadata")
        legacy_names = tuple(_property_name_list(value, key, location))
    return PropertyAnnotation(entries, legacy_names)


def _display_name_from_payload(payload: str, macro_name: str, line: int, column: int) -> str:
    location = f"{macro_name} at line {line}, column {column}"
    if not payload.strip():
        return ""

    fields = _validated_fields(payload, location)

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
    if payload.strip() == "ExportOnly":
        return _ClassSpecifiers(export_only=True)
    if not payload.strip():
        return _ClassSpecifiers()

    is_abstract = False
    no_class_default_object = False
    metadata: dict[str, str] = {}
    legacy_names: list[str] = []
    seen_metadata: set[str] = set()
    for key, raw_value in _validated_fields(payload, location):
        if not key and raw_value is None:
            raise ValueError(f"{location}: empty class specifier")
        if key.startswith("Script"):
            continue  # validated and retained by script_exposure
        if raw_value is None:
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


def function_metadata(payload: str, location: str) -> dict:
    fields = _validated_fields(payload, location)
    result = script_exposure(fields, {"ScriptCallable", "ScriptName", "ScriptNoExport"}, location)
    for key, value in fields:
        if key.startswith("Script"):
            continue
        if key in result:
            raise ValueError(f"{location}: duplicate {key}")
        if key == "CallInEditor" and value is None:
            result[key] = True
        elif key in ("Category", "DisplayName", "ToolTip") and value is not None:
            match = re.fullmatch(r'"((?:\\.|[^"\\])*)"', value)
            if not match:
                raise ValueError(f"{location}: {key} requires a quoted string")
            result[key] = CppSourceScanner.unescape_string_literal(match.group(1))
        else:
            raise ValueError(f"{location}: unsupported function specifier '{key}'")
    return result


@dataclass
class AnnotationUses:
    classes: dict[int, _ClassSpecifiers]
    metadata: dict[int, _DMetaUse]
    functions: dict[int, dict]
    properties: dict[int, PropertyAnnotation]


def has_type_annotation(context: HeaderSourceContext) -> bool:
    return any(call.name in TYPE_MARKERS for call in read_annotations(context))


def read_annotations(context: HeaderSourceContext):
    source, scanner = context.source, context.scanner
    search = 0
    while match := _CALL.search(source, search):
        search = match.end()
        if not scanner.is_code_position(match.start()):
            continue
        line, column = scanner.line_column(match.start())
        if source[match.start() - column + 1:match.start()].lstrip().startswith("#"):
            continue
        close = scanner.find_matching_parenthesis(match.end() - 1)
        yield Annotation(match[1], source[match.end():close], match.start(), line, column, close is not None)
        if close is not None:
            search = close + 1


def validate_calls(annotations) -> AnnotationUses:
    """Validate in source order, keyed by source offset."""
    uses = AnnotationUses(classes={}, metadata={}, functions={}, properties={})
    for call in annotations:
        macro = call.name
        line, column, offset, payload = call.line, call.column, call.offset, call.payload
        if not call.closed:
            raise ValueError(f"{macro} at line {line}, column {column}: missing closing ')'")
        if macro == "DCLASS":
            uses.classes[offset] = _class_specifiers_from_payload(payload, line, column)
        elif macro == "DPROPERTY":
            uses.properties[offset] = parse_property_annotation(
                payload, f"DPROPERTY at line {line}, column {column}",
            )
        elif macro == "DFUNCTION":
            uses.functions[offset] = function_metadata(payload, f"DFUNCTION at line {line}, column {column}")
        elif macro != "GENERATED_BODY":
            _display_name_from_payload(payload, macro, line, column)
            if macro == "DMETA":
                uses.metadata[offset] = _DMetaUse(line, column)
    return uses
