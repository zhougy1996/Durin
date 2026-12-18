from durin_header_tool.parser.script_exposure import script_exposure

from collections.abc import Iterator
from dataclasses import dataclass, field
from decimal import Decimal, InvalidOperation
from functools import lru_cache
import math
import re
import struct
from typing import TypeAlias

import clang.cindex

from durin_header_tool import config as configs
from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedClassInfo,
    ReflectedEnumInfo,
    ReflectedEnumValueInfo,
    ReflectedHeaderInfo,
    PropertyDeclaration,
    ReflectedPropertyInfo,
    ReflectedPropertyDeprecationInfo,
    ReflectedPropertyMetadataInfo,
    ReflectedStructInfo,
)
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for
from durin_header_tool.resolver.reflection_resolver import (
    resolve_symbol,
    resolve_property_symbol,
    symbol_resolution_diagnostic,
)

from durin_header_tool.parser.reflection_ast_helpers import (
    _get_annotation,
    _qualified_name,
)
from durin_header_tool.parser.annotation_rewriter import _annotation_payload, _unescape_string_literal, annotation_fields

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]
MAX_CONTAINER_PROPERTY_DEPTH = 4
_RECORD_TOKEN = re.compile(r"\{|\bDPROPERTY\s*\(")
_BYTE_BUFFER_TYPE_SPELLINGS = frozenset(("FByteBuffer", "Durin::FByteBuffer", "::Durin::FByteBuffer"))


@dataclass(frozen=True)
class _ObjectWrapperPolicy:
    template_name: str
    raw_name: str
    diagnostic_tag: str
    description: str
    property_kind: str


_SOFT_OBJECT_POLICY = _ObjectWrapperPolicy(
    "TSoftObjectPtr", "FSoftObjectPtr", "SOFT", "soft object", "SoftObject"
)
_WEAK_OBJECT_POLICY = _ObjectWrapperPolicy(
    "TWeakObjectPtr", "FWeakObjectPtr", "WEAK", "weak object", "WeakObject"
)
_OBJECT_WRAPPER_POLICIES = (_SOFT_OBJECT_POLICY, _WEAK_OBJECT_POLICY)


@dataclass(frozen=True)
class HeaderPropertyContext:
    source_context: HeaderSourceContext
    wrapper_aliases: tuple[tuple[_ObjectWrapperPolicy, frozenset[str]], ...]

    @property
    def source(self) -> str:
        return self.source_context.source

    @property
    def scanner(self) -> CppSourceScanner:
        return self.source_context.scanner

    @classmethod
    def from_source(cls, source: str, *, source_context: HeaderSourceContext | None = None) -> "HeaderPropertyContext":
        return cls(
            source_context=source_context_for(source, source_context),
            wrapper_aliases=tuple(
                (policy, frozenset(_object_wrapper_alias_names(source, policy)))
                for policy in _OBJECT_WRAPPER_POLICIES
            ),
        )

_PROPERTY_KIND_BY_TYPE = {
    "int8": "Int8",
    "int16": "Int16",
    "int32": "Int32",
    "int64": "Int64",
    "uint8": "UInt8",
    "uint16": "UInt16",
    "uint32": "UInt32",
    "uint64": "UInt64",
    "::int8": "Int8",
    "::int16": "Int16",
    "::int32": "Int32",
    "::int64": "Int64",
    "::uint8": "UInt8",
    "::uint16": "UInt16",
    "::uint32": "UInt32",
    "::uint64": "UInt64",
    "float": "Float",
    "double": "Double",
    "bool": "Bool",
    "std::string": "String",
    "FName": "Name",
    "Durin::FName": "Name",
    "FGuid": "Guid",
    "Durin::FGuid": "Guid",
    "std::byte": "Byte",
    "FEditorBulkData": "BulkData",
    "Durin::FEditorBulkData": "BulkData",
}

_PROPERTY_FLAGS = {
    "Edit", "ScriptReadOnly", "ScriptReadWrite", "ScriptNoExport", "Transient",
    "NonTransactional", "ReadOnly", "Deprecated", "EditorOnly", "AlwaysSerialize",
}

# Table order determines which invalid field is diagnosed first.
_TEXT_FIELDS = {"DisplayName": "display_name", "ToolTip": "tooltip", "Category": "category"}
_DECIMAL_FIELDS = {
    "Step": "step", "ClampMin": "clamp_min", "ClampMax": "clamp_max",
    "UIMin": "ui_min", "UIMax": "ui_max",
}
_NUMERIC_METADATA_KEYS = _DECIMAL_FIELDS.keys() | {"Units", "Precision"}
_TYPED_METADATA_KEYS = _TEXT_FIELDS.keys() | _NUMERIC_METADATA_KEYS
_VALID_UNITS = {
    "Unitless", "Percent", "Degrees", "Radians", "Seconds", "Milliseconds",
    "Meters", "Centimeters", "Millimeters", "Kilometers",
}
_INTEGER_RANGES = {
    "Int8": (-(1 << 7), (1 << 7) - 1), "Int16": (-(1 << 15), (1 << 15) - 1),
    "Int32": (-(1 << 31), (1 << 31) - 1), "Int64": (-(1 << 63), (1 << 63) - 1),
    "UInt8": (0, (1 << 8) - 1), "UInt16": (0, (1 << 16) - 1),
    "UInt32": (0, (1 << 32) - 1), "UInt64": (0, (1 << 64) - 1),
}

def _normalize_type_spelling(type_spelling: str) -> str:
    return (
        type_spelling
        .replace("class ", "")
        .replace("struct ", "")
        .replace("enum ", "")
        .replace("const ", "")
        .replace(" &", "&")
        .replace(" *", "*")
        .strip()
    )


@lru_cache(maxsize=512)
def _annotation_entries(annotation: str) -> tuple[tuple[str, str | None], ...]:
    _, separator, payload = annotation.partition(",")
    if not separator:
        return ()
    scanner = CppSourceScanner(_unescape_string_literal(payload))
    return annotation_fields(scanner.split_macro_arguments())


def _property_flags_from_annotation(annotation: str) -> str:
    return " | ".join(
        f"Durin::EPropertyFlags::{key}"
        for key, _ in _annotation_entries(annotation) if key in _PROPERTY_FLAGS
    ) or "None"


def _validate_property_specifiers(annotation: str, location: str) -> None:
    seen: set[str] = set()
    for specifier, value in _annotation_entries(annotation):
        if value is not None:
            continue
        if specifier not in _PROPERTY_FLAGS:
            raise ValueError(
                f"[DHT-PROP001] {location}: unknown property specifier '{specifier}'"
            )
        if specifier in seen:
            raise ValueError(
                f"[DHT-PROP002] {location}: duplicate property specifier '{specifier}'"
            )
        seen.add(specifier)


_QUOTED_VALUE = re.compile(r'"((?:\\.|[^"\\])*)"')


def _string_metadata_from_annotation(annotation: str, key: str) -> str:
    for name, value in _annotation_entries(annotation):
        if name == key and value is not None and (match := _QUOTED_VALUE.fullmatch(value)):
            return _unescape_string_literal(match.group(1))
    return ""


def _string_list_metadata_from_annotation(annotation: str, key: str) -> list[str]:
    for name, value in _annotation_entries(annotation):
        if name == key and value is not None:
            match = _QUOTED_VALUE.fullmatch(value)
            if not match:
                return []
            return [item.strip() for item in _unescape_string_literal(match.group(1)).split(";")]
    return []


def _property_metadata_from_annotation(annotation: str) -> list[tuple[str, str]]:
    payload = _string_metadata_from_annotation(annotation, "MetaData")
    if not payload:
        for key, value in _annotation_entries(annotation):
            if key == "MetaData" and value and re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", value):
                payload = value
                break
    metadata: list[tuple[str, str]] = []
    for entry in payload.split(";"):
        entry = entry.strip()
        if not entry:
            continue
        key, separator, value = entry.partition("=")
        key = key.strip()
        if not re.fullmatch(r"[A-Za-z_][A-Za-z0-9_]*", key):
            continue
        metadata.append((key, value.strip() if separator else "true"))
    return metadata


def _quoted_annotation_value(raw_value: str, key: str, location: str) -> str:
    match = _QUOTED_VALUE.fullmatch(raw_value)
    if not match:
        raise ValueError(f"[DHT-META001] {location}: {key} requires a quoted string value")
    return _unescape_string_literal(match.group(1))


def _metadata_decimal(value: str, key: str, location: str) -> Decimal:
    try:
        parsed = Decimal(value)
    except InvalidOperation as error:
        raise ValueError(f"[DHT-META002] {location}: {key} has invalid numeric value '{value}'") from error
    if not parsed.is_finite():
        raise ValueError(f"[DHT-META003] {location}: {key} must be finite")
    return parsed


def _numeric_metadata_kind(prop: PropertyDeclaration) -> str:
    if prop.kind in _INTEGER_RANGES:
        return "Signed" if prop.kind.startswith("Int") else "Unsigned"
    if prop.kind in ("Float", "Double"):
        return prop.kind
    if prop.kind != "Struct":
        return ""
    struct_name = prop.referenced_type.rsplit("::", 1)[-1]
    if struct_name in {"FVector2f", "FVector3f", "FVector4f", "FQuatf"}:
        return "Float"
    if struct_name in {
        "FVector2", "FVector3", "FVector4", "FVector2d", "FVector3d", "FVector4d",
        "FQuat", "FQuatd",
    }:
        return "Double"
    return ""


def _numeric_literal(
    prop: PropertyDeclaration, numeric_kind: str, key: str, raw: str, location: str,
) -> tuple[str, Decimal]:
    literal = _quoted_annotation_value(raw, key, location)
    value = _metadata_decimal(literal, key, location)
    if prop.kind in _INTEGER_RANGES:
        if value != value.to_integral_value():
            raise ValueError(f"[DHT-META009] {location}: {key} is not an integer")
        low, high = _INTEGER_RANGES[prop.kind]
        if not low <= value <= high:
            raise ValueError(f"[DHT-META010] {location}: {key} is outside the {prop.kind} range")
        literal = str(int(value))
    else:
        target = float(value)
        if numeric_kind == "Float":
            try:
                target = struct.unpack("f", struct.pack("f", target))[0]
            except (OverflowError, struct.error):
                target = math.inf
        if not math.isfinite(target) or (value != 0 and target == 0):
            raise ValueError(f"[DHT-META010] {location}: {key} is outside the {numeric_kind.lower()} range")
    if key == "Step" and value <= 0:
        raise ValueError(f"[DHT-META011] {location}: Step must be positive")
    return literal, value


def _typed_metadata_from_annotation(
    prop: PropertyDeclaration, annotation: str, location: str
) -> ReflectedPropertyMetadataInfo | None:
    values: dict[str, str] = {}
    for key, raw_value in _annotation_entries(annotation):
        if key not in _TYPED_METADATA_KEYS:
            continue
        if key in values:
            raise ValueError(f"[DHT-META004] {location}: duplicate metadata key '{key}'")
        if raw_value is None:
            raise ValueError(f"[DHT-META001] {location}: {key} requires a value")
        values[key] = raw_value
    if not values:
        return None
    extension_keys = {key for key, _ in prop.metadata}
    duplicate_extensions = sorted(extension_keys & _TYPED_METADATA_KEYS)
    if duplicate_extensions:
        raise ValueError(
            f"[DHT-META004] {location}: selected metadata key '{duplicate_extensions[0]}' "
            "cannot also be declared through MetaData"
        )

    result = ReflectedPropertyMetadataInfo()
    for key, attribute in _TEXT_FIELDS.items():
        if key in values:
            value = _quoted_annotation_value(values[key], key, location)
            if not value:
                raise ValueError(f"[DHT-META006] {location}: {key} may not be empty")
            setattr(result, attribute, value)

    result.numeric_kind = _numeric_metadata_kind(prop)
    if _NUMERIC_METADATA_KEYS.isdisjoint(values):
        return result
    if not prop.has_flag("Edit"):
        raise ValueError(f"[DHT-META005] {location}: numeric metadata requires the Edit property flag")
    if not result.numeric_kind:
        raise ValueError(
            f"[DHT-META005] {location}: numeric metadata is not applicable to {prop.kind} property '{prop.name}'"
        )
    _apply_numeric_metadata(prop, result, values, location)
    return result


def _apply_numeric_metadata(
    prop: PropertyDeclaration, result: ReflectedPropertyMetadataInfo, values: dict[str, str], location: str,
) -> None:
    numeric_kind = result.numeric_kind
    if "Units" in values:
        result.units = _quoted_annotation_value(values["Units"], "Units", location)
        if result.units not in _VALID_UNITS:
            raise ValueError(f"[DHT-META007] {location}: unknown Units value '{result.units}'")
    if "Precision" in values:
        if not re.fullmatch(r"[0-9]+", values["Precision"]):
            raise ValueError(f"[DHT-META008] {location}: Precision requires a nonnegative integer")
        result.precision = int(values["Precision"])
        limit = {"Float": 9, "Double": 17}.get(numeric_kind, -1)
        if result.precision > limit:
            raise ValueError(f"[DHT-META008] {location}: Precision exceeds the {numeric_kind} limit of {limit}")

    parsed: dict[str, Decimal] = {}
    for key, attribute in _DECIMAL_FIELDS.items():
        if key in values:
            literal, parsed[key] = _numeric_literal(prop, numeric_kind, key, values[key], location)
            setattr(result, attribute, literal)

    if "ClampMin" in parsed and "ClampMax" in parsed and parsed["ClampMin"] > parsed["ClampMax"]:
        raise ValueError(f"[DHT-META012] {location}: ClampMin exceeds ClampMax")
    if "UIMin" in parsed and "UIMax" in parsed and parsed["UIMin"] > parsed["UIMax"]:
        raise ValueError(f"[DHT-META012] {location}: UIMin exceeds UIMax")
    if "UIMin" in parsed and "ClampMin" in parsed and parsed["UIMin"] < parsed["ClampMin"]:
        raise ValueError(f"[DHT-META012] {location}: UIMin is below ClampMin")
    if "UIMax" in parsed and "ClampMax" in parsed and parsed["UIMax"] > parsed["ClampMax"]:
        raise ValueError(f"[DHT-META012] {location}: UIMax exceeds ClampMax")


def _deprecation_from_annotation(
    prop: PropertyDeclaration, annotation: str, location: str
) -> ReflectedPropertyDeprecationInfo | None:
    deprecated = False
    removed_keys = {"CustomVersion", "DeprecatedBefore", "DeprecatedName", "MigratesTo"}
    for key, value in _annotation_entries(annotation):
        if key == "Deprecated" and value is None:
            deprecated = True
        if key in removed_keys:
            raise ValueError(
                f"[DHT-DEPR005] {location}: Deprecated does not accept migration metadata; "
                "perform migration in PostLoad or PostDeserialize"
            )
    if not deprecated:
        return None
    if not prop.name.endswith("_DEPRECATED"):
        raise ValueError(f"[DHT-DEPR003] {location}: Deprecated property names must end in _DEPRECATED")
    if prop.has_flag("Edit") or prop.has_flag("Transient"):
        raise ValueError(f"[DHT-DEPR004] {location}: Deprecated cannot be combined with Edit or Transient")
    historical_name = prop.name.removesuffix("_DEPRECATED")
    return ReflectedPropertyDeprecationInfo(historical_name)


def _apply_property_annotation(
    prop: PropertyDeclaration, annotation: str, location: str = "DPROPERTY", *, contains_weak: bool = False,
) -> None:
    _validate_property_specifiers(annotation, location)
    script = script_exposure(
        _annotation_entries(annotation), {"ScriptReadOnly", "ScriptReadWrite", "ScriptName", "ScriptNoExport"}, location,
    )
    if script.get("ScriptReadWrite") and (prop.has_flag("ReadOnly") or prop.has_flag("NonTransactional")):
        raise ValueError(f"{location}: ScriptReadWrite conflicts with ReadOnly/NonTransactional")
    prop.metadata = _property_metadata_from_annotation(annotation)
    if "ScriptName" in script:
        prop.metadata.append(("ScriptName", script["ScriptName"]))
    prop.legacy_names = _string_list_metadata_from_annotation(annotation, "LegacyNames")
    prop.typed_metadata = _typed_metadata_from_annotation(prop, annotation, location)
    prop.deprecation = _deprecation_from_annotation(prop, annotation, location)
    if (prop.kind == "WeakObject" or contains_weak) and not prop.has_flag("Transient"):
        raise ValueError(
            f"[DHT-WEAK007] {location}: weak object properties must be explicitly Transient"
        )


def _array_dim(field_cursor: clang.cindex.Cursor) -> int:
    field_type = field_cursor.type
    if field_type.kind == clang.cindex.TypeKind.CONSTANTARRAY:
        return int(field_type.element_count)
    return 1


def _element_type(field_cursor: clang.cindex.Cursor) -> clang.cindex.Type:
    field_type = field_cursor.type
    if field_type.kind == clang.cindex.TypeKind.CONSTANTARRAY:
        return field_type.element_type
    return field_type


def _split_template_args(args: str) -> list[str]:
    result: list[str] = []
    depth = 0
    start = 0
    for index, char in enumerate(args):
        if char == "<":
            depth += 1
        elif char == ">":
            depth -= 1
        elif char == "," and depth == 0:
            result.append(args[start:index].strip())
            start = index + 1
    tail = args[start:].strip()
    if tail:
        result.append(tail)
    return result


_QUALIFIED_TYPE = re.compile(r"^(?:const|volatile)\b|\b(?:const|volatile)$|[*&]$")
_CONTAINERS = {"std::vector": "Array", "std::unordered_map": "Map"}


@lru_cache(maxsize=512)
def _template_parts(spelling: str) -> tuple[str, tuple[str, ...]]:
    # Normalize only the template name. Children need their original qualifiers.
    head, opening, tail = spelling.strip().partition("<")
    if not opening:
        return "", ()
    name = _normalize_type_spelling(head).removeprefix("::")
    if name.startswith("Durin::T"):
        name = name.removeprefix("Durin::")
    return name, tuple(_split_template_args(tail[:-1])) if tail.endswith(">") else ()


@dataclass(frozen=True)
class _FieldDeclaration:
    name: str
    line: int
    annotation: str
    spelling: str
    array_dim: int | None = 1
    cursor: clang.cindex.Cursor | None = None

    @property
    def location(self) -> str:
        return f"DPROPERTY '{self.name or '<unknown>'}' at line {self.line}"


def _source_fields(
    context: HeaderPropertyContext, bounds: tuple[int, int] | None,
) -> Iterator[_FieldDeclaration]:
    scanner, source = context.scanner, context.source
    if bounds is None:
        return

    opening, closing = bounds
    pos = opening + 1
    while pos < closing:
        match = _RECORD_TOKEN.search(source, pos, closing)
        if not match:
            break
        pos = match.end()
        if not scanner.is_code_position(match.start()):
            continue
        if match.group() == "{":
            # A local declaration or nested type belongs to a different scope.
            end = scanner.find_matching_brace(match.start())
            if end is None:
                break
            pos = end + 1
            continue
        close = scanner.find_matching_parenthesis(pos - 1)
        if close is None or close >= closing:
            raise ValueError(f"DPROPERTY at line {scanner.line_number(match.start())}: missing closing ')'")
        annotation = _annotation_payload("DPROPERTY", source[pos:close])
        stop = scanner.find_next_code_position(";", close + 1, closing)
        if stop is None:
            break
        pos = stop + 1
        # Keep offsets intact for multiline declarations and intervening comments.
        text = "".join(" " if scanner.is_comment_position(i) else source[i] for i in range(close + 1, stop))
        declaration = re.fullmatch(
            r"\s*(?:(?:public|private|protected)\s*:\s*)?(.+?)\s+(\w+)"
            r"(?:\s*\[\s*([^\]]+)\s*\])?\s*(?:=.*|\{.*\})?", text, re.DOTALL,
        )
        if not declaration:
            yield _FieldDeclaration("", scanner.line_number(stop), annotation, text.strip())
            continue
        spelling, name, dimension = declaration.groups()
        # A nonliteral extent needs Clang evidence. Never recover it as a scalar.
        extent = (dimension or "1").strip()
        yield _FieldDeclaration(
            name, scanner.line_number(close + 1 + declaration.start(2)), annotation,
            spelling.strip(), int(extent) if extent.isdecimal() else None,
        )


def _report_unsupported_field(field: _FieldDeclaration, symbols: ExportedSymbols | None,
                              namespace: str, header: str) -> None:
    if symbols:
        for spelling in _reflected_reference_spellings(field.spelling):
            resolution = resolve_symbol(spelling, symbols, declaring_namespace=namespace)
            if resolution.candidates and not resolution.resolved:
                raise ValueError(symbol_resolution_diagnostic(resolution, header, field.location))
    raise ValueError(
        f"DPROPERTY at line {field.line}: unsupported non-hermetic type spelling '{field.spelling}'"
    )


def _reflected_reference_spellings(type_spelling: str) -> tuple[str, ...]:
    normalized = _normalize_type_spelling(type_spelling)
    if normalized.endswith("*"):
        return _reflected_reference_spellings(normalized[:-1])
    name, args = _template_parts(type_spelling)
    if name in _CONTAINERS or name == "TObjectPtr" or any(
        name == policy.template_name for policy in _OBJECT_WRAPPER_POLICIES
    ):
        return tuple(
            reference for arg in args[:2 if name == "std::unordered_map" else 1]
            for reference in _reflected_reference_spellings(arg)
        )
    if normalized in _PROPERTY_KIND_BY_TYPE or normalized in (
        "bool", "float", "double", "std::string", "FName", "Durin::FName",
        "FGuid", "Durin::FGuid",
    ):
        return ()
    return (normalized,)


def _object_wrapper_alias_names(source: str, policy: _ObjectWrapperPolicy) -> set[str]:
    template = re.escape(policy.template_name)
    aliases = {
        match.group(1)
        for match in re.finditer(
            rf"\busing\s+([A-Za-z_][A-Za-z0-9_]*)\s*=\s*"
            rf"(?:::)?(?:Durin::)?{template}\s*<[^;]+>;",
            source,
        )
    }
    aliases.update(
        match.group(1)
        for match in re.finditer(
            rf"\btypedef\s+(?:::)?(?:Durin::)?{template}\s*<[^;]+>\s+"
            r"([A-Za-z_][A-Za-z0-9_]*)\s*;",
            source,
        )
    )
    return aliases


def _reject_wrapper_alias(field: _FieldDeclaration, policy: _ObjectWrapperPolicy) -> None:
    raise ValueError(
        f"[DHT-{policy.diagnostic_tag}002] {field.location}: aliases of {policy.template_name}<T> are unsupported; "
        "spell the template directly"
    )


# Temporary type evidence has no field metadata or layout. Only the selected
# spelling is materialized into a property and its generated children.
@dataclass(frozen=True)
class _PropertyType:
    # Different spellings can resolve to the same reflected identity.
    spelling: str = field(compare=False)
    kind: str
    target: str = ""
    arguments: tuple["_PropertyType", ...] = ()

    def has_weak_argument(self) -> bool:
        return any(arg.kind == "WeakObject" or arg.has_weak_argument() for arg in self.arguments)

    def diagnostic_identity(self) -> tuple:
        inner = key = value = None
        if self.kind == "Array":
            inner = self.arguments[0].diagnostic_identity()
        elif self.kind == "Map":
            key, value = (arg.diagnostic_identity() for arg in self.arguments)
        return (
            self.kind,
            self.target if self.kind not in ("Enum", "Struct") else "",
            self.target if self.kind == "Enum" else "",
            self.target if self.kind == "Struct" else "",
            inner, key, value,
        )


def _classify_wrapper(
    raw: str, name: str, args: tuple[str, ...], policy: _ObjectWrapperPolicy,
    symbols: ExportedSymbols | None, namespace: str, location: str, map_key: bool,
) -> _PropertyType | None:
    if not location and (map_key or name != policy.template_name or len(args) != 1):
        return None
    diagnostic = f"DHT-{policy.diagnostic_tag}"
    if location:
        if policy.raw_name in raw:
            raise ValueError(
                f"[{diagnostic}001] {location}: raw {policy.raw_name} is unsupported; "
                f"use {policy.template_name}<ReflectedObjectClass>"
            )
        if map_key:
            raise ValueError(
                f"[{diagnostic}006] {location}: {policy.description} references are unsupported as Map keys"
            )
        if _QUALIFIED_TYPE.search(raw):
            raise ValueError(
                f"[{diagnostic}003] {location}: {policy.description} properties do not "
                "support cv-qualifiers, pointers, or references"
            )
        if name != policy.template_name and raw.removeprefix("::").removeprefix("Durin::") != policy.template_name:
            raise ValueError(
                f"[{diagnostic}002] {location}: unsupported {policy.description} declaration "
                f"'{_normalize_type_spelling(raw)}'; spell {policy.template_name}<T> directly"
            )
        if len(args) != 1 or not args[0]:
            raise ValueError(
                f"[{diagnostic}001] {location}: {policy.template_name} requires exactly "
                "one reflected object class"
            )
        if re.search(r"\b(?:const|volatile)\b|[*&]$", args[0]):
            raise ValueError(
                f"[{diagnostic}003] {location}: {policy.description} target '{args[0]}' "
                "must be an unqualified object class"
            )
    pointee = _normalize_type_spelling(args[0])
    target = resolve_property_symbol(
        (pointee,), symbols, kinds=("class",), declaring_namespace=namespace,
    ) if symbols else pointee
    if target:
        return _PropertyType(_normalize_type_spelling(raw), policy.property_kind, target)
    if not location:
        return None
    non_object = resolve_property_symbol(
        (pointee,), symbols, kinds=("struct", "enum"), declaring_namespace=namespace,
    )
    code = "004" if non_object else "005"
    reason = "is not an object class" if non_object else "could not be resolved"
    raise ValueError(f"[{diagnostic}{code}] {location}: {policy.description} target '{args[0]}' {reason}")


def _classify_container(
    kind: str, spelling: str, args: tuple[str, ...], symbols: ExportedSymbols | None,
    namespace: str, depth: int, location: str, *, explicit: bool,
) -> _PropertyType | None:
    array = kind == "Array"
    arity = 1 if array else 2
    if depth >= MAX_CONTAINER_PROPERTY_DEPTH:
        if location:
            raise ValueError(
                f"[DHT-CONT005] {location}: container nesting exceeds the supported "
                f"depth of {MAX_CONTAINER_PROPERTY_DEPTH}"
            )
        return None
    if len(args) < arity or (explicit and len(args) != arity):
        if not location:
            return None
        if array:
            raise ValueError(
                f"[DHT-CONT001] {location}: std::vector requires the default "
                "allocator form std::vector<T>"
            )
        raise ValueError(
            f"[DHT-CONT003] {location}: std::unordered_map requires the default "
            "hash, equality, and allocator form std::unordered_map<K, V>"
        )
    element = _normalize_type_spelling(args[0]) if array else ""
    if element in ("bool", "std::byte"):
        if location and element == "bool":
            raise ValueError(
                f"[DHT-CONT002] {location}: std::vector<bool> proxy references are unsupported"
            )
        return None
    children = []
    for index, arg in enumerate(args[:arity]):
        child = _classify_type(
            arg, symbols, namespace, location=location, depth=depth + 1, map_key=not array and index == 0,
        )
        if child is not None:
            children.append(child)
    if len(children) != arity:
        return None
    return _PropertyType(spelling, kind, arguments=tuple(children))


def _classify_type(
    spelling: str, symbols: ExportedSymbols | None, namespace: str,
    *, canonical: str = "", enum_name: str = "", enum_short_name: str = "",
    depth: int = 0, map_key: bool = False, location: str = "",
) -> _PropertyType | None:
    # Only source declarations carry a location. Clang evidence can include
    # implicit template defaults and must not issue source-form diagnostics.
    raw = spelling.strip()
    name, args = _template_parts(raw)
    spelling = _normalize_type_spelling(raw)
    container = name in _CONTAINERS
    if not container or map_key or _QUALIFIED_TYPE.search(raw):
        for policy in _OBJECT_WRAPPER_POLICIES:
            if policy.template_name in raw or policy.raw_name in raw:
                return _classify_wrapper(raw, name, args, policy, symbols, namespace, location, map_key)
    if container and not map_key:
        return _classify_container(
            _CONTAINERS[name], spelling, args, symbols, namespace, depth, location, explicit=True,
        )
    if location and map_key and (container or name == "TObjectPtr" or spelling.endswith("*")):
        raise ValueError(f"[DHT-CONT004] {location}: Map key type '{spelling}' is unsupported")
    canonical = _normalize_type_spelling(canonical)
    if spelling in _BYTE_BUFFER_TYPE_SPELLINGS:
        return _PropertyType(spelling, "Blob") if depth == 0 else None
    kind = _PROPERTY_KIND_BY_TYPE.get(spelling) or _PROPERTY_KIND_BY_TYPE.get(canonical)
    if kind:
        return _PropertyType(spelling, kind)
    if spelling == "std::string" or canonical.startswith("std::basic_string<"):
        return _PropertyType(spelling, "String")

    struct = resolve_property_symbol(
        (spelling, canonical), symbols, kinds=("struct",), declaring_namespace=namespace,
    )
    if struct:
        return _PropertyType(spelling, "Struct", struct)
    enum = resolve_property_symbol(
        (enum_name, canonical, spelling, enum_short_name), symbols,
        kinds=("enum",), declaring_namespace=namespace,
    ) if symbols else enum_name
    if enum:
        return _PropertyType(spelling, "Enum", enum)
    if map_key:
        return None

    canonical_name, defaults = _template_parts(canonical)
    if canonical_name in _CONTAINERS:
        return _classify_container(
            _CONTAINERS[canonical_name], spelling, defaults, symbols, namespace, depth, "", explicit=False,
        )

    if spelling.endswith("*"):
        pointee = spelling[:-1].strip()
    elif name == "TObjectPtr" and args:
        pointee = _normalize_type_spelling(args[0])
    else:
        return None
    target = resolve_property_symbol(
        (pointee,), symbols, kinds=("class",), declaring_namespace=namespace,
    ) if symbols else pointee
    return _PropertyType(spelling, "Object", target) if target else None


def _classify_ast_type(type_info: clang.cindex.Type, symbols: ExportedSymbols | None,
                       namespace: str) -> _PropertyType | None:
    declaration = type_info.get_declaration()
    is_enum = declaration.kind == clang.cindex.CursorKind.ENUM_DECL and declaration.spelling
    return _classify_type(
        type_info.spelling, symbols, namespace, canonical=type_info.get_canonical().spelling,
        enum_name=_qualified_name(declaration) if is_enum else "",
        enum_short_name=declaration.spelling if is_enum else "",
    )


def _build_property(
    name: str, selected: _PropertyType, *, array_dim: int = 1, flags: str = "None",
) -> ReflectedPropertyInfo:
    prop = ReflectedPropertyInfo(
        name=name, kind=selected.kind, array_dim=array_dim,
        flags=flags, referenced_type=selected.target,
        is_object_ptr_wrapper=selected.kind == "Object" and _template_parts(selected.spelling)[0] == "TObjectPtr",
    )
    if selected.kind == "Array":
        prop.inner = _build_property(f"{name}_Inner", selected.arguments[0])
    elif selected.kind == "Map":
        prop.key = _build_property(f"{name}_Key", selected.arguments[0])
        prop.value = _build_property(f"{name}_Value", selected.arguments[1])
    return prop


def _make_property(
    field: _FieldDeclaration, symbols: ExportedSymbols | None,
    context: HeaderPropertyContext, namespace: str, *, export_mode: bool,
) -> PropertyDeclaration | None:
    spelling = field.spelling
    template, _ = _template_parts(spelling)
    source = None
    if spelling:
        # Both alias checks precede any spelling diagnostics.
        for policy, aliases in context.wrapper_aliases:
            if any(re.search(rf"\b{re.escape(alias)}\b", spelling) for alias in aliases):
                _reject_wrapper_alias(field, policy)
        source = _classify_type(spelling, symbols, namespace, location=field.location)

    element = _element_type(field.cursor) if field.cursor is not None else None
    ast = _classify_ast_type(element, symbols, namespace) if element is not None else None
    if source and ast and source != ast:
        raise ValueError(
            f"{field.location}: AST/source reflected type disagreement: "
            f"source={source.diagnostic_identity()}, AST={ast.diagnostic_identity()}"
        )

    # Explicit containers keep their source shape even when Clang recovers
    # a different type. Otherwise prefer the AST when available.
    selected = source if template in _CONTAINERS or not ast else ast
    if not selected or not field.name or field.array_dim is None:
        _validate_property_specifiers(field.annotation, field.location)
        return None
    if spelling and selected is ast:
        for policy in _OBJECT_WRAPPER_POLICIES:
            if selected.kind == policy.property_kind and template != policy.template_name:
                _reject_wrapper_alias(field, policy)
    flags = _property_flags_from_annotation(field.annotation)
    if export_mode:
        prop = PropertyDeclaration(
            name=field.name, kind=selected.kind, referenced_type=selected.target, flags=flags,
        )
    else:
        prop = _build_property(field.name, selected, array_dim=field.array_dim, flags=flags)
    _apply_property_annotation(
        prop, field.annotation, field.location, contains_weak=selected.has_weak_argument(),
    )
    return prop


def _record_properties(
    record: clang.cindex.Cursor, members: list[clang.cindex.Cursor],
    context: HeaderPropertyContext, bounds: tuple[int, int] | None,
    symbols: ExportedSymbols | None, namespace: str, *, export_mode: bool,
) -> Iterator[PropertyDeclaration]:
    pending = {(field.line, field.name): field for field in _source_fields(context, bounds)}
    fields = []
    for member in members:
        annotation = _get_annotation(member)
        if annotation.startswith("DPROPERTY"):
            name, line = member.spelling, member.location.line
            source = pending.pop((line, name), None)
            fields.append(_FieldDeclaration(
                name, line, annotation, source.spelling if source else "", _array_dim(member), member,
            ))

    # Preserve AST order, followed by source-only fields in declaration order.
    known = set()
    for field in (*fields, *pending.values()):
        if field.name in known:
            continue
        prop = _make_property(field, symbols, context, namespace, export_mode=export_mode)
        if prop:
            known.add(field.name)
            yield prop
        elif not export_mode and field.array_dim is None:
            raise ValueError(f"{field.location}: cannot recover array extent without Clang")
        elif not export_mode and field.spelling:
            _report_unsupported_field(field, symbols, namespace, str(record.location.file or "<unknown>"))
