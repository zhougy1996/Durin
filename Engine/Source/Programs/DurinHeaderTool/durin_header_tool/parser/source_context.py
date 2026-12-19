"""Lexical state owned by one immutable header source snapshot."""
from dataclasses import dataclass, field

from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner


@dataclass(frozen=True)
class HeaderSourceContext:
    source: str
    scanner: CppSourceScanner = field(init=False, repr=False, compare=False)

    def __post_init__(self):
        object.__setattr__(self, "scanner", CppSourceScanner(self.source))
