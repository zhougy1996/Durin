"""Immutable source facts. Named tuple field order defines the private JSON arrays."""
from functools import cache
from types import UnionType
from typing import NamedTuple, get_args, get_origin


SOURCE_VERSION = 5
TYPE_MARKERS = ("DCLASS", "DSTRUCT", "DENUM")
MARKERS = ("DMETA", *TYPE_MARKERS, "DPROPERTY", "DFUNCTION", "GENERATED_BODY")


@cache
def _decoder(kind):
    if kind in (str, int, bool):
        def scalar(value):
            if type(value) is not kind or (kind is int and value < 0):
                raise ValueError("Invalid source scalar")
            return value
        return scalar
    if get_origin(kind) is UnionType:
        args = get_args(kind)
        if len(args) != 2 or args[1] is not type(None):
            raise TypeError(f"Expected T | None, got {kind}")
        decode = _decoder(args[0])
        return lambda value: None if value is None else decode(value)
    if get_origin(kind) is tuple:
        args = get_args(kind)
        if len(args) != 2 or args[1] is not Ellipsis:
            raise TypeError(f"Expected tuple[T, ...], got {kind}")
        decode = _decoder(args[0])

        def sequence(value):
            if not isinstance(value, (list, tuple)):
                raise ValueError("Invalid source sequence")
            return tuple(map(decode, value))
        return sequence
    if not isinstance(kind, type) or not issubclass(kind, tuple) or not hasattr(kind, "_fields"):
        raise TypeError(f"Unsupported source record type: {kind}")
    decoders = tuple(_decoder(kind.__annotations__[name]) for name in kind._fields)

    def record(value):
        if not isinstance(value, (list, tuple)) or len(value) != len(decoders):
            raise ValueError("Invalid source record")
        return kind(*(decode(v) for decode, v in zip(decoders, value)))
    return record


class SourceNamespace(NamedTuple):
    name: str
    is_inline: bool


class Alias(NamedTuple):
    key: str
    offset: int
    target: str


class Annotation(NamedTuple):
    name: str
    payload: str
    offset: int
    line: int
    column: int
    closed: bool


class MemberMarker(NamedTuple):
    name: str
    offset: int
    end: int
    invalid_prefix: bool
    local_prefix: bool
    line: int


class Parameter(NamedTuple):
    name: str
    tokens: tuple[str, ...]
    default: str


class Method(NamedTuple):
    name: str
    line: int
    result: tuple[str, ...]
    parameters: tuple[Parameter, ...]
    virtual: bool
    final: bool
    const: bool
    return_const: bool


class MemberHead(NamedTuple):
    start: int
    name: str
    line: int
    callable: bool
    special: str
    method: Method | None
    error: str


class Enumerator(NamedTuple):
    name: str
    metadata: int | None


class Field(NamedTuple):
    offset: int
    line: int
    name: str
    spelling: str
    extent: str


class Declaration(NamedTuple):
    kind: str
    name: str
    path: tuple[SourceNamespace, ...]
    base: str
    scoped: bool
    underlying: str
    opening: int
    closing: int
    line: int
    function_markers: tuple[MemberMarker, ...]
    member_heads: tuple[MemberHead, ...]
    generated_body_line: int
    marker_offset: int
    enumerators: tuple[Enumerator, ...] = ()
    fields: tuple[Field, ...] = ()
    syntax_error: str = ""

    @property
    def qualified_name(self):
        return "::".join([s.name for s in self.path] + [self.name])


class SourceHeader(NamedTuple):
    header: str
    api: str
    declarations: tuple[Declaration, ...]
    aliases: tuple[Alias, ...]
    annotations: tuple[Annotation, ...]

    def to_json(self):
        return {"Version": SOURCE_VERSION, "Source": self}

    @classmethod
    def from_json(cls, data):
        if (not isinstance(data, dict) or data.keys() != {"Version", "Source"}
                or type(data["Version"]) is not int or data["Version"] != SOURCE_VERSION):
            raise ValueError("Incompatible source record")
        raw = _decoder(cls)(data["Source"])
        if not raw.header or len({d.qualified_name for d in raw.declarations}) != len(raw.declarations):
            raise ValueError("Invalid declaration identity")
        markers = {a.offset: a.name for a in raw.annotations}
        if len(markers) != len(raw.annotations) or any(name not in MARKERS for name in markers.values()):
            raise ValueError("Invalid annotation name or offset")
        for decl in raw.declarations:
            if (decl.kind not in ("class", "struct", "enum") or not decl.name
                    or decl.opening >= decl.closing or any(not part.name for part in decl.path)):
                raise ValueError("Invalid type declaration")
            if markers.get(decl.marker_offset) != "D" + decl.kind.upper():
                raise ValueError("Missing type annotation")
            for item in decl.enumerators:
                if item.metadata is not None and markers.get(item.metadata) != "DMETA":
                    raise ValueError("Missing enumerator annotation")
            for field in decl.fields:
                if markers.get(field.offset) != "DPROPERTY":
                    raise ValueError("Missing field annotation")
            for member in decl.function_markers:
                if member.name != "DFUNCTION" or markers.get(member.offset) != member.name:
                    raise ValueError("Missing method annotation")
        return raw
