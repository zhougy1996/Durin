"""Immutable reflected values. Field layout and function passing live on declarations."""
from dataclasses import dataclass


CPP_TYPES = {
    "Bool": "bool", "Int8": "::int8", "Int16": "::int16", "Int32": "::int32", "Int64": "::int64",
    "UInt8": "::uint8", "UInt16": "::uint16", "UInt32": "::uint32", "UInt64": "::uint64",
    "Float": "float", "Double": "double", "String": "std::string",
    "Name": "::Durin::FName", "Guid": "::Durin::FGuid", "Void": "void",
    "Byte": "std::byte", "Blob": "::Durin::FByteBuffer", "BulkData": "::Durin::FEditorBulkData",
}
FIELD_ONLY = {"Byte", "Blob", "BulkData"}
WRAPPERS = {"ObjectPtr": "TObjectPtr", "SoftObject": "TSoftObjectPtr", "WeakObject": "TWeakObjectPtr"}
CONTAINER_TEMPLATES = {"Array": "std::vector", "Map": "std::unordered_map"}
CONTAINERS = {name: kind for kind, name in CONTAINER_TEMPLATES.items()}
MAX_DEPTH = 4
VALUE_KINDS = {cpp.lstrip(":").removeprefix("Durin::"): kind for kind, cpp in CPP_TYPES.items()}


@dataclass(frozen=True)
class ValueType:
    kind: str
    target: str = ""
    arguments: tuple["ValueType", ...] = ()

    def walk(self):
        for child in self.arguments:
            yield from child.walk()
        yield self

    @property
    def cpp_target(self):
        return self.target if "::" in self.target else "::" + self.target

    def cpp(self, *, parser=False, field=False):
        if self.kind in CPP_TYPES:
            cpp = CPP_TYPES[self.kind]
            if parser and cpp.startswith(("::int", "::uint")):
                return "::Durin" + cpp
            return cpp[2:] if field and cpp.startswith("::Durin::") else cpp
        if self.kind == "Named":
            raise ValueError("Unresolved function type cannot be emitted")
        if self.arguments:
            template = CONTAINER_TEMPLATES[self.kind]
            return template + "<" + ", ".join(a.cpp(parser=parser, field=field) for a in self.arguments) + ">"
        target = self.cpp_target if field else "::" + self.target
        if self.kind in WRAPPERS:
            prefix = "Durin::" if field else "::Durin::"
            return f"{prefix}{WRAPPERS[self.kind]}<{target}>"
        return target + ("*" if self.kind == "Object" else "")

    def resolve(self, symbols, namespace, header, subject, *, classified=False):
        from durin_header_tool.resolver.reflection_resolver import resolve_symbol, symbol_resolution_diagnostic
        if self.arguments:
            return ValueType(self.kind, arguments=tuple(
                child.resolve(symbols, namespace, header, subject, classified=classified) for child in self.arguments))
        if not self.target:
            return self
        kinds = {"Named": ("struct", "enum"), "Struct": ("struct",), "Enum": ("enum",)}.get(self.kind, ("class",))
        # Fields already classified by the AST can carry an exact global key.
        if classified and self.target in symbols and symbols[self.target].Kind in kinds:
            return self
        resolution = resolve_symbol(self.target, symbols, declaring_namespace=namespace, kinds=kinds)
        if not resolution.resolved:
            raise ValueError(symbol_resolution_diagnostic(resolution, header, subject))
        target = resolution.qualified_name
        kind = symbols[target].Kind.title() if self.kind == "Named" else self.kind
        return ValueType(kind, target)
