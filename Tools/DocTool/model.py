"""Transport-independent models for repository documentation operations."""

from __future__ import annotations

from dataclasses import dataclass
from enum import Enum
from pathlib import Path


class DocumentKind(str, Enum):
    REFERENCE = "reference"
    POLICY = "policy"
    INVESTIGATION = "investigation"
    PLAN = "plan"
    ROADMAP = "roadmap"


class DiagnosticSeverity(str, Enum):
    ERROR = "error"
    WARNING = "warning"


@dataclass(frozen=True)
class DocumentRef:
    path: Path

    @classmethod
    def parse(cls, value: str | Path) -> "DocumentRef":
        path = Path(value)
        if path.is_absolute():
            raise ValueError("document paths must be repository-relative")
        normalized = Path(*path.parts)
        if not normalized.parts or normalized.parts[0] != "Documentation":
            raise ValueError('document paths must be inside "Documentation"')
        if ".." in normalized.parts:
            raise ValueError("document paths must not leave Documentation")
        if normalized.suffix.casefold() != ".md":
            raise ValueError("document paths must use the .md extension")
        return cls(normalized)

    def as_posix(self) -> str:
        return self.path.as_posix()


@dataclass(frozen=True)
class DocumentLink:
    target: str
    line: int
    resolved_path: Path | None
    external: bool = False


@dataclass(frozen=True)
class Document:
    ref: DocumentRef
    kind: DocumentKind
    title: str
    links: tuple[DocumentLink, ...]
    summary: str = ""
    modules: tuple[str, ...] = ()
    keywords: tuple[str, ...] = ()
    search_text: str = ""


@dataclass(frozen=True)
class DocumentReferences:
    document: Document
    inbound: tuple[tuple[Document, int], ...]
    outbound: tuple[tuple[DocumentRef | None, int, str], ...]


@dataclass(frozen=True)
class Diagnostic:
    code: str
    severity: DiagnosticSeverity
    message: str
    path: Path
    line: int | None = None
    target: str | None = None


@dataclass(frozen=True)
class ValidationResult:
    document_count: int
    diagnostics: tuple[Diagnostic, ...]


@dataclass(frozen=True)
class DocumentCatalog:
    repository_root: Path
    documents: tuple[Document, ...]
    diagnostics: tuple[Diagnostic, ...]

    def find(self, ref: DocumentRef) -> Document | None:
        key = ref.as_posix().casefold()
        return next(
            (
                document
                for document in self.documents
                if document.ref.as_posix().casefold() == key
            ),
            None,
        )


def infer_document_kind(path: Path) -> DocumentKind:
    name = path.name.casefold()
    if name == "agents.md":
        return DocumentKind.POLICY
    if name == "readme.md":
        return DocumentKind.REFERENCE
    if path.is_relative_to("Documentation/Plans"):
        return DocumentKind.PLAN
    if path.is_relative_to("Documentation/Roadmaps"):
        return DocumentKind.ROADMAP
    if path.is_relative_to("Documentation/Investigations"):
        return DocumentKind.INVESTIGATION
    return DocumentKind.REFERENCE
