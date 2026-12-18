from collections.abc import Iterator
from dataclasses import dataclass, field
from decimal import Decimal, InvalidOperation
import math
import re
import struct
from typing import TypeAlias

from durin_header_tool.model.export_info import ExportedSymbolInfo
from durin_header_tool.model.reflection_info import (
    ReflectedPropertyInfo,
    ReflectedPropertyDeprecationInfo,
    ReflectedPropertyMetadataInfo,
)
from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner
from durin_header_tool.parser.script_exposure import script_exposure
from durin_header_tool.parser.source_context import HeaderSourceContext, source_context_for
from durin_header_tool.resolver.reflection_resolver import (
    resolve_symbol,
    resolve_symbol_name,
    symbol_resolution_diagnostic,
)

from durin_header_tool.parser.declaration_reader import Declaration
from durin_header_tool.parser.annotation_parser import _unescape_string_literal, annotation_entries

from durin_header_tool.model.value_type import CONTAINERS, CPP_TYPES, MAX_DEPTH, VALUE_KINDS, ValueType
from durin_header_tool.parser.value_spelling import _normalize_type_spelling, _template_parts, _QUALIFIED_TYPE

ExportedSymbols: TypeAlias = dict[str, ExportedSymbolInfo]
_ALIAS_NAME = re.compile(r"(?:::)?[A-Za-z_]\w*(?:::\w+)*")
_USING = re.compile(r"using\s+(\w+)\s*=\s*([^;{}]+);")
_TYPEDEF = re.compile(r"typedef\s+([^;{}]+?)\s+(\w+)\s*;")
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
    aliases: dict[str, tuple[int, str]] = field(default_factory=dict)

    @property
    def source(self) -> str:
        return self.source_context.source

    @property
    def scanner(self) -> CppSourceScanner:
        return self.source_context.scanner

    @classmethod
    def from_source(cls, source: str, *, source_context: HeaderSourceContext | None = None) -> "HeaderPropertyContext":
        return cls(source_context_for(source, source_context))

    def record_alias(self, token: re.Match, scope: str) -> None:
        """Only direct using/typedef declarations reach this hook from the shared reader."""
        if token.group() == "using":
            match = _USING.match(self.source, token.start())
            if not match:
                return
            name, target = match.groups()
        else:
            match = _TYPEDEF.match(self.source, token.start())
            if not match:
                return
            target, name = match.groups()
        key = f"{scope}::{name}" if scope else name
        start, end = match.span(2 if token.group() == "using" else 1)
        if "/" in target:
            target = "".join(" " if self.scanner.is_comment_position(i) else self.source[i] for i in range(start, end))
        self.aliases[key] = (token.start(), target.strip())

    def expand_aliases(
        self, spelling: str, scope: str, position: int, location: str,
        symbols: ExportedSymbols | None, *, in_alias: bool = False,
    ) -> str:
        if not self.aliases:
            return spelling

        def expand(match):
            name = match[0]
            if name in _PROPERTY_KIND_BY_TYPE or name in _BYTE_BUFFER_TYPE_SPELLINGS:
                return name
            prefix = "" if name.startswith("::") else scope
            while True:
                key = f"{prefix}::{name}" if prefix else name.removeprefix("::")
                alias = self.aliases.get(key)
                if alias and alias[0] < position:
                    start, target = alias
                    target = self.expand_aliases(
                        target, key.rpartition("::")[0], start, location, symbols, in_alias=True,
                    )
                    for policy in _OBJECT_WRAPPER_POLICIES:
                        if _template_parts(target)[0] == policy.template_name:
                            raise ValueError(
                                f"[DHT-{policy.diagnostic_tag}002] {location}: aliases of "
                                f"{policy.template_name}<T> are unsupported; spell the template directly"
                            )
                    return target
                if not prefix:
                    # Bind names in an alias at its declaration, before substituting at the use site.
                    if in_alias and symbols:
                        resolved = resolve_symbol_name(name, symbols, declaring_namespace=scope)
                        if resolved:
                            return "::" + resolved
                    return name
                prefix = prefix.rpartition("::")[0]

        return _ALIAS_NAME.sub(expand, spelling)


_PROPERTY_KIND_BY_TYPE = {name: kind for name, kind in VALUE_KINDS.items() if kind not in ("Void", "Blob")}
_PROPERTY_KIND_BY_TYPE.update({cpp: kind for kind, cpp in CPP_TYPES.items() if cpp.startswith(("::int", "::uint"))})
_PROPERTY_KIND_BY_TYPE.update({"Durin::" + name: kind for name, kind in VALUE_KINDS.items()
                               if kind in ("Name", "Guid", "BulkData")})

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

def _property_flags_from_annotation(annotation: str) -> str:
    return " | ".join(
        f"Durin::EPropertyFlags::{key}"
        for key, _ in annotation_entries(annotation) if key in _PROPERTY_FLAGS
    ) or "None"


def _validate_property_specifiers(annotation: str, location: str) -> None:
    seen: set[str] = set()
    for specifier, value in annotation_entries(annotation):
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
    for name, value in annotation_entries(annotation):
        if name == key and value is not None and (match := _QUOTED_VALUE.fullmatch(value)):
            return _unescape_string_literal(match.group(1))
    return ""


def _string_list_metadata_from_annotation(annotation: str, key: str) -> list[str]:
    for name, value in annotation_entries(annotation):
        if name == key and value is not None:
            match = _QUOTED_VALUE.fullmatch(value)
            if not match:
                return []
            return [item.strip() for item in _unescape_string_literal(match.group(1)).split(";")]
    return []


def _property_metadata_from_annotation(annotation: str) -> list[tuple[str, str]]:
    payload = _string_metadata_from_annotation(annotation, "MetaData")
    if not payload:
        for key, value in annotation_entries(annotation):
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


def _numeric_metadata_kind(prop: ReflectedPropertyInfo) -> str:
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
    prop: ReflectedPropertyInfo, numeric_kind: str, key: str, raw: str, location: str,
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
    prop: ReflectedPropertyInfo, annotation: str, location: str
) -> ReflectedPropertyMetadataInfo | None:
    values: dict[str, str] = {}
    for key, raw_value in annotation_entries(annotation):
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
    prop: ReflectedPropertyInfo, result: ReflectedPropertyMetadataInfo, values: dict[str, str], location: str,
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
    prop: ReflectedPropertyInfo, annotation: str, location: str
) -> ReflectedPropertyDeprecationInfo | None:
    deprecated = False
    removed_keys = {"CustomVersion", "DeprecatedBefore", "DeprecatedName", "MigratesTo"}
    for key, value in annotation_entries(annotation):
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
    prop: ReflectedPropertyInfo, annotation: str, location: str = "DPROPERTY",
) -> None:
    _validate_property_specifiers(annotation, location)
    script = script_exposure(
        annotation_entries(annotation), {"ScriptReadOnly", "ScriptReadWrite", "ScriptName", "ScriptNoExport"}, location,
    )
    if script.get("ScriptReadWrite") and (prop.has_flag("ReadOnly") or prop.has_flag("NonTransactional")):
        raise ValueError(f"{location}: ScriptReadWrite conflicts with ReadOnly/NonTransactional")
    prop.metadata = _property_metadata_from_annotation(annotation)
    if "ScriptName" in script:
        prop.metadata.append(("ScriptName", script["ScriptName"]))
    prop.legacy_names = _string_list_metadata_from_annotation(annotation, "LegacyNames")
    prop.typed_metadata = _typed_metadata_from_annotation(prop, annotation, location)
    prop.deprecation = _deprecation_from_annotation(prop, annotation, location)
    if not prop.has_flag("Transient") and any(t.kind == "WeakObject" for t in prop.value_type.walk()):
        raise ValueError(
            f"[DHT-WEAK007] {location}: weak object properties must be explicitly Transient"
        )


@dataclass(frozen=True)
class _FieldDeclaration:
    name: str
    line: int
    annotation: str
    spelling: str
    array_dim: int | None

    @property
    def location(self) -> str:
        return f"DPROPERTY '{self.name}' at line {self.line}"


_FIELD = re.compile(
    r"\s*(?:(?:public|private|protected)\s*:\s*)?(.+?)(?:\s+|(?<=\*))([A-Za-z_]\w*)"
    r"(?:\s*\[\s*([^\]]+)\s*\])?\s*(?:=.*|\{.*\})?", re.DOTALL,
)


def _field_end(scanner: CppSourceScanner, start: int, limit: int, line: int) -> int:
    # Skip balanced initializers, including lambdas with internal semicolons.
    stop = start
    initializer = False
    while stop < limit:
        ch = scanner.source[stop]
        if scanner.is_code_position(stop):
            if ch == ";":
                return stop
            if ch in "({[":
                close = scanner.find_matching_delimiter(stop)
                if close is None or close >= limit:
                    raise ValueError(f"DPROPERTY at line {line}: unbalanced field declaration")
                stop = close
            elif ch == "=":
                initializer = True
            elif initializer and ch == ",":
                raise ValueError(f"DPROPERTY at line {line}: expected a single named field")
        stop += 1
    raise ValueError(f"DPROPERTY at line {line}: missing field terminator")


def _source_fields(
    context: HeaderPropertyContext, declaration: Declaration, symbols: ExportedSymbols | None,
) -> Iterator[_FieldDeclaration]:
    source, scanner = context.source, context.scanner
    for index, member in enumerate(declaration.members):
        if member.token.group() != "DPROPERTY":
            continue
        following = index + 1
        limit = (declaration.members[following].token.start()
                 if following < len(declaration.members) else declaration.bounds[1])
        line = scanner.line_number(member.token.start())
        start = member.end
        stop = _field_end(scanner, start, limit, line)
        text = "".join(" " if scanner.is_comment_position(i) else source[i] for i in range(start, stop))
        match = _FIELD.fullmatch(text)
        if not match:
            raise ValueError(f"DPROPERTY at line {line}: expected a single named field")
        spelling, name, dimension = match.groups()
        line = scanner.line_number(start + match.start(2))
        location = f"DPROPERTY '{name}' at line {line}"
        spelling = context.expand_aliases(
            spelling.strip(), declaration.symbol.QualifiedName, start, location, symbols,
        )
        opening = source.index("(", member.token.end())
        annotation = "DPROPERTY," + source[opening + 1:start - 1].strip()
        extent = (dimension or "1").strip()
        dimension = int(extent) if re.fullmatch(r"0|[1-9][0-9]*", extent) else None
        yield _FieldDeclaration(name, line, annotation, spelling, dimension)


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
    if name in CONTAINERS or name == "TObjectPtr" or any(
        name == policy.template_name for policy in _OBJECT_WRAPPER_POLICIES
    ):
        return tuple(
            reference for arg in args[:2 if name == "std::unordered_map" else 1]
            for reference in _reflected_reference_spellings(arg)
        )
    if normalized in _PROPERTY_KIND_BY_TYPE:
        return ()
    return (normalized,)


def _classify_wrapper(
    raw: str, name: str, args: tuple[str, ...], policy: _ObjectWrapperPolicy,
    symbols: ExportedSymbols | None, namespace: str, location: str, map_key: bool,
) -> ValueType | None:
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
    target = resolve_symbol_name(
        pointee, symbols, kinds=("class",), declaring_namespace=namespace,
    ) if symbols else pointee
    if target:
        return ValueType(policy.property_kind, target)
    if not location:
        return None
    non_object = resolve_symbol_name(
        pointee, symbols, kinds=("struct", "enum"), declaring_namespace=namespace,
    )
    code = "004" if non_object else "005"
    reason = "is not an object class" if non_object else "could not be resolved"
    raise ValueError(f"[{diagnostic}{code}] {location}: {policy.description} target '{args[0]}' {reason}")


def _classify_container(
    kind: str, args: tuple[str, ...], symbols: ExportedSymbols | None,
    namespace: str, depth: int, location: str,
) -> ValueType | None:
    array = kind == "Array"
    arity = 1 if array else 2
    if depth >= MAX_DEPTH:
        if location:
            raise ValueError(
                f"[DHT-CONT005] {location}: container nesting exceeds the supported "
                f"depth of {MAX_DEPTH}"
            )
        return None
    if len(args) != arity:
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
    for index, arg in enumerate(args):
        child = _classify_type(
            arg, symbols, namespace, location=location, depth=depth + 1, map_key=not array and index == 0,
        )
        if child is not None:
            children.append(child)
    if len(children) != arity:
        return None
    return ValueType(kind, arguments=tuple(children))


def _classify_type(
    spelling: str, symbols: ExportedSymbols | None, namespace: str,
    *, depth: int = 0, map_key: bool = False, location: str = "",
) -> ValueType | None:
    raw = spelling.strip()
    name, args = _template_parts(raw)
    spelling = _normalize_type_spelling(raw)
    container = name in CONTAINERS
    if not container or map_key or _QUALIFIED_TYPE.search(raw):
        for policy in _OBJECT_WRAPPER_POLICIES:
            if policy.template_name in raw or policy.raw_name in raw:
                return _classify_wrapper(raw, name, args, policy, symbols, namespace, location, map_key)
    if container and not map_key:
        return _classify_container(
            CONTAINERS[name], args, symbols, namespace, depth, location,
        )
    if location and map_key and (container or name == "TObjectPtr" or spelling.endswith("*")):
        raise ValueError(f"[DHT-CONT004] {location}: Map key type '{spelling}' is unsupported")
    if spelling in _BYTE_BUFFER_TYPE_SPELLINGS:
        return ValueType("Blob") if depth == 0 else None
    kind = _PROPERTY_KIND_BY_TYPE.get(spelling)
    if kind:
        return ValueType(kind)
    if symbols:
        target = resolve_symbol_name(spelling, symbols, kinds=("struct", "enum"), declaring_namespace=namespace)
        if target:
            return ValueType(symbols[target].Kind.capitalize(), target)
    if map_key:
        return None

    if spelling.endswith("*"):
        pointee = spelling[:-1].strip()
    elif name == "TObjectPtr" and len(args) == 1:
        pointee = _normalize_type_spelling(args[0])
    else:
        return None
    target = resolve_symbol_name(
        pointee, symbols, kinds=("class",), declaring_namespace=namespace,
    ) if symbols else pointee
    return ValueType("ObjectPtr" if name == "TObjectPtr" else "Object", target) if target else None


def _record_properties(
    context: HeaderPropertyContext, declaration: Declaration, symbols: ExportedSymbols | None,
) -> Iterator[ReflectedPropertyInfo]:
    owner = declaration.symbol
    seen = set()
    for field in _source_fields(context, declaration, symbols):
        if field.name in seen:
            raise ValueError(f"{field.location}: duplicate reflected field")
        seen.add(field.name)
        selected = _classify_type(field.spelling, symbols, owner.Namespace, location=field.location)
        if not selected:
            _validate_property_specifiers(field.annotation, field.location)
            _report_unsupported_field(field, symbols, owner.Namespace, owner.Header)
        dimension = field.array_dim
        if dimension is not None and not 1 <= dimension <= 65535:
            raise ValueError(f"{field.location}: expected positive array extent fitting uint16")
        flags = _property_flags_from_annotation(field.annotation)
        prop = ReflectedPropertyInfo(field.name, selected, array_dim=dimension, flags=flags)
        _apply_property_annotation(prop, field.annotation, field.location)
        yield prop
