"""Scoped validation of documentation, lifecycle metadata, and local links."""

from __future__ import annotations

import re
from collections.abc import Iterator
from pathlib import Path

from . import DocToolError
from .catalog import is_archived, load_document_catalog
from .git import git_records
from .lifecycle import LIFECYCLES, load_catalog
from .model import (
    LIFECYCLE_SCOPES, Diagnostic, DiagnosticSeverity, Document, DocumentCatalog,
    DocumentKind, ValidationResult, ValidationScope,
)


def check_document_path(path: Path, *, allow_directory: bool = False) -> None:
    if path.anchor or ".." in path.parts:
        raise DocToolError("document paths must be repository-relative without '..'")
    if not path.parts or path.parts[0] != "Documentation":
        raise DocToolError('document paths must be inside "Documentation"')
    if not allow_directory and path.suffix.casefold() != ".md":
        raise DocToolError("document paths must use the .md extension")


def validate(
    repository_root: Path,
    *,
    scope: ValidationScope = ValidationScope.ALL,
    include_archive: bool = False,
    kinds: tuple[DocumentKind, ...] = (),
) -> ValidationResult:
    if scope in LIFECYCLE_SCOPES:
        if not kinds or any(kind.value not in LIFECYCLES for kind in kinds):
            raise DocToolError(f"--scope {scope.value} requires --kind plan or --kind roadmap")
        if include_archive and scope is not ValidationScope.ARCHIVE:
            raise DocToolError(f"--include-archive cannot be used with --scope {scope.value}")
        include_archive = scope is ValidationScope.ARCHIVE

    changed = _changed_document_paths(repository_root) if scope is ValidationScope.CHANGED else None
    catalog = load_document_catalog(
        repository_root, include_archive=include_archive, changed=changed, kinds=kinds,
    )
    return _validate_catalog(catalog, scope)


def _validate_catalog(catalog: DocumentCatalog, scope: ValidationScope) -> ValidationResult:
    diagnostics = list(catalog.diagnostics)
    diagnostics.extend(
        Diagnostic(
            code="doc.title.missing",
            severity=DiagnosticSeverity.ERROR,
            message="document must contain a level-one Markdown title",
            path=doc.path,
        )
        for doc in catalog.documents if not doc.title
    )
    if catalog.diagnostics:
        diagnostics.sort(key=lambda issue: issue.path.as_posix().casefold())
    selected: set[Path] = set()
    for config in LIFECYCLES.values():
        sources = {
            catalog.repository_root / doc.path: doc.search_text
            for doc in catalog.documents if doc.kind.value == config.document_label
        }
        if not sources:
            continue
        lifecycle = load_catalog(config.directory(catalog.repository_root), config=config, sources=sources)
        diagnostics.extend(lifecycle.diagnostics)
        if scope in {ValidationScope.ACTIVE, ValidationScope.COMPLETED}:
            selected.update(p.path.relative_to(catalog.repository_root) for p in lifecycle.select(scope.value))

    documents = catalog.documents
    if scope is ValidationScope.ARCHIVE:
        # Current titles participate in uniqueness checks, but only archived files are audited.
        documents = tuple(doc for doc in documents if is_archived(doc.path))
        diagnostics = [issue for issue in diagnostics if is_archived(issue.path) or issue.code == "doc.root.missing"]
    elif scope in {ValidationScope.ACTIVE, ValidationScope.COMPLETED}:
        documents = tuple(doc for doc in documents if doc.path in selected)

    for document in documents:
        diagnostics.extend(_link_diagnostics(catalog.repository_root, document))
        if document.kind is DocumentKind.INVESTIGATION:
            diagnostics.extend(_investigation_diagnostics(document))
    return ValidationResult(len(documents), tuple(diagnostics))


def _link_diagnostics(repository: Path, document: Document) -> Iterator[Diagnostic]:
    path = document.path
    for link in document.links:
        if link.external or link.target.startswith(("#", "?")):
            continue
        if link.resolved_path is None:
            yield Diagnostic(
                code="doc.link.outside_repository",
                severity=DiagnosticSeverity.ERROR,
                message="local link resolves outside the repository",
                path=path, line=link.line, target=link.target,
            )
        elif not (repository / link.resolved_path).exists():
            yield Diagnostic(
                code="doc.link.missing",
                severity=DiagnosticSeverity.WARNING if is_archived(path) else DiagnosticSeverity.ERROR,
                message="referenced local path does not exist",
                path=path, line=link.line, target=link.target,
            )


def _investigation_diagnostics(document: Document) -> Iterator[Diagnostic]:
    text = document.search_text
    if not re.search(r"^\*\*Status:\*\*\s+\S+", text, re.MULTILINE):
        yield Diagnostic(
            code="doc.investigation.status_missing",
            severity=DiagnosticSeverity.ERROR,
            message="investigation must declare a bold Status field",
            path=document.path,
        )
    if not re.search(r"^\*\*Last reviewed:\*\*\s+\d{4}-\d{2}-\d{2}$", text, re.MULTILINE):
        yield Diagnostic(
            code="doc.investigation.reviewed_missing",
            severity=DiagnosticSeverity.ERROR,
            message="investigation must declare a Last reviewed date",
            path=document.path,
        )


def _changed_document_paths(repository_root: Path) -> set[Path]:
    entries = git_records(
        repository_root, "status", "--porcelain=v1", "--untracked-files=all", "--", "Documentation",
        purpose="changed documents",
    )
    paths: set[Path] = set()
    for entry in entries:
        status = entry[:2]
        paths.add(Path(entry[3:]))
        # With -z, renames and copies store the original path in the next record.
        if "R" in status or "C" in status:
            paths.add(Path(next(entries, "")))
    return {path for path in paths if path.suffix.casefold() == ".md"}
