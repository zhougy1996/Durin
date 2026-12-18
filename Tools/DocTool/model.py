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


class ValidationScope(str, Enum):
    ALL = "all"
    CHANGED = "changed"
    ACTIVE = "active"
    COMPLETED = "completed"
    ARCHIVE = "archive"


LIFECYCLE_SCOPES = (ValidationScope.ACTIVE, ValidationScope.COMPLETED, ValidationScope.ARCHIVE)


class DiagnosticSeverity(str, Enum):
    ERROR = "error"
    WARNING = "warning"


@dataclass(frozen=True)
class DocumentLink:
    target: str
    line: int
    resolved_path: Path | None
    external: bool = False


@dataclass(frozen=True)
class Document:
    path: Path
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
    outbound: tuple[tuple[Path | None, int, str], ...]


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

    def find(self, path: Path) -> Document | None:
        key = path.as_posix().casefold()
        return next(
            (
                document
                for document in self.documents
                if document.path.as_posix().casefold() == key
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
