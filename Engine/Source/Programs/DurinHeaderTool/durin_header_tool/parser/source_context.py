"""Lexical state owned by one immutable header source snapshot."""
from dataclasses import dataclass, field
from functools import cached_property

from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner


@dataclass(frozen=True)
class HeaderSourceContext:
    source: str
    scanner: CppSourceScanner = field(init=False, repr=False, compare=False)

    def __post_init__(self):
        object.__setattr__(self, "scanner", CppSourceScanner(self.source))

    @cached_property
    def lines(self) -> tuple[str, ...]:
        return tuple(self.source.splitlines())


def source_context_for(source: str, context: HeaderSourceContext | None = None) -> HeaderSourceContext:
    if context is None:
        return HeaderSourceContext(source)
    if context.source is not source and context.source != source:
        raise ValueError("header source context belongs to a different source snapshot")
    return context
