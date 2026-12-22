"""Lexical state owned by one immutable header source snapshot."""
from dataclasses import dataclass, field

from durin_header_tool.parser.cpp_source_scanner import CppSourceScanner


def decode_header(data: bytes) -> str:
    return data.decode("utf-8-sig").replace("\r\n", "\n").replace("\r", "\n")


@dataclass(frozen=True)
class HeaderSourceContext:
    source: str
    scanner: CppSourceScanner = field(init=False, repr=False, compare=False)

    def __post_init__(self):
        object.__setattr__(self, "scanner", CppSourceScanner(self.source))
