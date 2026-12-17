"""Scoped validation of documentation, lifecycle metadata, and local links."""

from __future__ import annotations

import re
import subprocess
from collections.abc import Iterator
from enum import Enum
from pathlib import Path

from . import DocToolError
from .catalog import is_archived, load_document_catalog
from .lifecycle import LIFECYCLES, load_catalog
from .model import Diagnostic, DiagnosticSeverity, Document, DocumentCatalog, DocumentKind, ValidationResult


class ValidationScope(str, Enum):
    ALL = "all"
    CHANGED = "changed"
    ACTIVE = "active"
    COMPLETED = "completed"
    ARCHIVE = "archive"


def validate(
    repository_root: Path,
    *,
    scope: ValidationScope = ValidationScope.ALL,
    include_archive: bool = False,
    kinds: tuple[DocumentKind, ...] = (),
) -> ValidationResult:
    lifecycle_scope = scope not in {ValidationScope.ALL, ValidationScope.CHANGED}
    if lifecycle_scope:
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
            path=doc.ref.path,
        )
        for doc in catalog.documents if not doc.title
    )
    if catalog.diagnostics:
        diagnostics.sort(key=lambda issue: issue.path.as_posix().casefold())
    selected: set[Path] = set()
    for config in LIFECYCLES.values():
        sources = {
            catalog.repository_root / doc.ref.path: doc.search_text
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
        documents = tuple(doc for doc in documents if is_archived(doc.ref.path))
        diagnostics = [issue for issue in diagnostics if is_archived(issue.path) or issue.code == "doc.root.missing"]
    elif scope in {ValidationScope.ACTIVE, ValidationScope.COMPLETED}:
        documents = tuple(doc for doc in documents if doc.ref.path in selected)

    for document in documents:
        diagnostics.extend(_link_diagnostics(catalog.repository_root, document))
        if document.kind is DocumentKind.INVESTIGATION:
            diagnostics.extend(_investigation_diagnostics(document))
    return ValidationResult(len(documents), tuple(diagnostics))


def _link_diagnostics(repository: Path, document: Document) -> Iterator[Diagnostic]:
    path = document.ref.path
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
            path=document.ref.path,
        )
    if not re.search(r"^\*\*Last reviewed:\*\*\s+\d{4}-\d{2}-\d{2}$", text, re.MULTILINE):
        yield Diagnostic(
            code="doc.investigation.reviewed_missing",
            severity=DiagnosticSeverity.ERROR,
            message="investigation must declare a Last reviewed date",
            path=document.ref.path,
        )


def _changed_document_paths(repository_root: Path) -> set[Path]:
    result = subprocess.run(
        [
            "git",
            "-c",
            f"safe.directory={repository_root.resolve().as_posix()}",
            "-C",
            str(repository_root),
            "status",
            "--porcelain=v1",
            "--untracked-files=all",
            "-z",
            "--",
            "Documentation",
        ],
        check=False,
        capture_output=True,
    )
    if result.returncode != 0:
        detail = (
            result.stderr.decode(errors="replace").strip()
            or "git status failed"
        )
        raise DocToolError(
            f"could not discover changed documents: {detail}"
        )
    paths: set[Path] = set()
    entries = result.stdout.split(b"\0")
    index = 0
    while index < len(entries):
        entry = entries[index]
        index += 1
        if not entry:
            continue
        decoded = entry.decode(errors="replace")
        status = decoded[:2]
        path_values = [decoded[3:]]
        if "R" in status or "C" in status:
            if index < len(entries):
                path_values.append(
                    entries[index].decode(errors="replace")
                )
                index += 1
        for path_text in path_values:
            path = Path(path_text)
            if path.suffix.casefold() == ".md":
                paths.add(path)
    return paths
