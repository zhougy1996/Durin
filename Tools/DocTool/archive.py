"""Transactional monthly archival for completed lifecycle documents."""

from __future__ import annotations

import re
from dataclasses import dataclass
from pathlib import Path

from . import DocToolError
from .changes import DocumentChangeSet, apply_change_set, prepare_file_moves
from .model import Diagnostic, DiagnosticSeverity
from .lifecycle import LifecycleConfig, is_valid_archive_month, load_catalog
from .validation import validate


class ArchiveError(DocToolError):
    pass


@dataclass(frozen=True)
class Move:
    source: Path
    destination: Path


@dataclass(frozen=True)
class ArchivePreview:
    month: str
    moves: tuple[Move, ...]
    reference_files: tuple[Path, ...]


def _prepare(
    documents_directory: Path,
    month: str,
    *,
    config: LifecycleConfig,
) -> tuple[ArchivePreview, DocumentChangeSet | None]:
    if not is_valid_archive_month(month):
        raise ArchiveError("month must be a valid YYYY-MM value")
    catalog = load_catalog(documents_directory, config=config)
    document_kind = config.document_label
    if catalog.errors:
        raise ArchiveError(
            f"{document_kind} validation failed:\n- "
            + "\n- ".join(catalog.errors)
        )
    selected = [
        plan
        for plan in catalog.completed
        if plan.completed is not None and plan.completed.strftime("%Y-%m") == month
    ]
    if not selected:
        return ArchivePreview(month, (), ()), None

    repository = documents_directory.parent.parent.resolve()
    archive_directory = documents_directory / "Archive" / month
    moves = tuple(
        Move(plan.path, archive_directory / plan.path.name) for plan in selected
    )
    conflicts = [move.destination for move in moves if move.destination.exists()]
    if conflicts:
        display = "\n- ".join(
            path.relative_to(repository).as_posix() for path in conflicts
        )
        raise ArchiveError(f"archive destination already exists:\n- {display}")

    move_map = {
        move.source.resolve(): move.destination.resolve() for move in moves
    }
    try:
        changes = prepare_file_moves(
            repository, move_map, operation="archive", transform_moved=_mark_archived
        )
    except DocToolError as error:
        raise ArchiveError(str(error)) from error
    return ArchivePreview(month, moves, changes.reference_files), changes


def _mark_archived(document: Path, text: str) -> str:
    rewritten, replacements = re.subn(
        r"^Status: Completed(?P<line_ending>\r?)$",
        lambda match: "Status: Archived" + match.group("line_ending"),
        text,
        count=1,
        flags=re.MULTILINE,
    )
    if replacements != 1:
        raise DocToolError(
            f'completed status was not found exactly once in "{document}"'
        )
    return rewritten


def preview_lifecycle_archive(
    documents_directory: Path,
    month: str,
    config: LifecycleConfig,
) -> ArchivePreview:
    preview, _ = _prepare(
        documents_directory.resolve(),
        month,
        config=config,
    )
    return preview


def _diagnostic_identity(diagnostic: Diagnostic) -> tuple[object, ...]:
    return (
        diagnostic.code,
        diagnostic.path,
        diagnostic.line,
        diagnostic.target,
        diagnostic.message,
    )


def _validate_archive(repository: Path, baseline_diagnostics: tuple[Diagnostic, ...]) -> None:
    baseline_identities = {
        _diagnostic_identity(diagnostic)
        for diagnostic in baseline_diagnostics
    }
    document_regressions = [
        diagnostic
        for diagnostic in validate(repository, include_archive=True).diagnostics
        if (
            diagnostic.severity is DiagnosticSeverity.ERROR
            or _diagnostic_identity(diagnostic) not in baseline_identities
        )
    ]
    if document_regressions:
        details = "\n- ".join(
            f"{diagnostic.severity.value}: "
            f"{diagnostic.path.as_posix()}: {diagnostic.message}"
            for diagnostic in document_regressions
        )
        raise ArchiveError(
            "documentation validation regressed after archive:\n- " + details
        )


def apply_lifecycle_archive(
    documents_directory: Path,
    month: str,
    config: LifecycleConfig,
) -> ArchivePreview:
    documents_directory = documents_directory.resolve()
    repository = documents_directory.parent.parent
    preview, change_set = _prepare(
        documents_directory,
        month,
        config=config,
    )
    if change_set is None:
        return preview
    baseline_diagnostics = validate(repository, include_archive=True).diagnostics
    apply_change_set(
        change_set,
        validator=lambda: _validate_archive(repository, baseline_diagnostics),
    )
    return preview
