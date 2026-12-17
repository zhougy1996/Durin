"""Previewable, fingerprint-checked transactions for Markdown structure changes."""

from __future__ import annotations

import hashlib
import os
import subprocess
import tempfile
from dataclasses import dataclass
from pathlib import Path
from typing import Callable

from . import DocToolError
from .markdown import rewrite_markdown
from .model import DiagnosticSeverity, DocumentKind, DocumentRef, infer_document_kind
from .validation import validate


@dataclass(frozen=True)
class FileChange:
    source: Path
    destination: Path
    content: bytes
    expected_source_hash: str


@dataclass(frozen=True)
class FileFingerprint:
    path: Path
    expected_hash: str


@dataclass(frozen=True)
class DocumentChangeSet:
    operation: str
    changes: tuple[FileChange, ...]
    preconditions: tuple[FileFingerprint, ...]

    @property
    def reference_files(self) -> tuple[Path, ...]:
        return tuple(
            change.destination
            for change in self.changes
            if change.source == change.destination
        )


def content_hash(content: bytes) -> str:
    return hashlib.sha256(content).hexdigest()


def repository_markdown_files(repository: Path) -> list[Path]:
    result = subprocess.run(
        [
            "git",
            "-c",
            f"safe.directory={repository.resolve().as_posix()}",
            "-C",
            str(repository),
            "ls-files",
            "--cached",
            "--others",
            "--exclude-standard",
            "-z",
            "--",
            "*.md",
        ],
        check=False,
        capture_output=True,
    )
    if result.returncode != 0:
        detail = (
            result.stderr.decode(errors="replace").strip()
            or "git ls-files failed"
        )
        raise DocToolError(
            f"could not discover repository Markdown files: {detail}"
        )
    candidates = (
        (repository / os.fsdecode(raw_path)).resolve()
        for raw_path in result.stdout.split(b"\0")
        if raw_path
    )
    return sorted(path for path in candidates if path.is_file())


def atomic_write(path: Path, content: bytes) -> None:
    path.parent.mkdir(parents=True, exist_ok=True)
    handle, temporary_name = tempfile.mkstemp(
        prefix=f".{path.name}.",
        dir=path.parent,
    )
    temporary = Path(temporary_name)
    try:
        with os.fdopen(handle, "wb") as stream:
            stream.write(content)
            stream.flush()
            os.fsync(stream.fileno())
        os.replace(temporary, path)
    finally:
        temporary.unlink(missing_ok=True)


def prepare_move(
    repository_root: Path,
    *,
    source: DocumentRef,
    destination: DocumentRef,
) -> DocumentChangeSet:
    repository_root = repository_root.resolve()
    absolute_source = (repository_root / source.path).resolve()
    absolute_destination = (repository_root / destination.path).resolve()
    documentation_root = (repository_root / "Documentation").resolve()
    for label, path in (
        ("source", absolute_source),
        ("destination", absolute_destination),
    ):
        try:
            path.relative_to(documentation_root)
        except ValueError as error:
            raise DocToolError(
                f"document {label} resolves outside Documentation"
            ) from error
    if not absolute_source.is_file():
        raise DocToolError(f'document does not exist: "{source.as_posix()}"')
    if absolute_destination.exists():
        raise DocToolError(
            f'document destination already exists: "{destination.as_posix()}"'
        )
    for ref in (source, destination):
        kind = infer_document_kind(ref.path)
        if kind in {
            DocumentKind.PLAN,
            DocumentKind.ROADMAP,
            DocumentKind.INVESTIGATION,
            DocumentKind.POLICY,
        }:
            raise DocToolError(
                f"{kind.value} documents must be moved through their "
                "owning workflow"
            )

    return prepare_file_moves(
        repository_root, {absolute_source: absolute_destination}, operation="move"
    )


def apply_move(repository_root: Path, change_set: DocumentChangeSet) -> None:
    def validate_after_change() -> None:
        validation = validate(repository_root, include_archive=True)
        errors = [
            diagnostic
            for diagnostic in validation.diagnostics
            if diagnostic.severity is DiagnosticSeverity.ERROR
        ]
        if errors:
            details = "\n- ".join(
                f"{diagnostic.path.as_posix()}: {diagnostic.message}"
                for diagnostic in errors
            )
            raise DocToolError(
                "document validation failed after applying changes:\n- "
                + details
            )

    apply_change_set(change_set, validator=validate_after_change)


def prepare_file_moves(
    repository: Path,
    moves: dict[Path, Path],
    *,
    operation: str,
    transform_moved: Callable[[Path, str], str] | None = None,
) -> DocumentChangeSet:
    """Scan once, including explicit sources even when Git ignores them."""
    documents = set(repository_markdown_files(repository))
    documents.update(moves)
    preconditions: list[FileFingerprint] = []
    changes: list[FileChange] = []
    for document in sorted(documents):
        try:
            original = document.read_bytes()
            text = original.decode("utf-8")
        except (OSError, UnicodeError) as error:
            raise DocToolError(
                f'could not read Markdown file "{document}": {error}'
            ) from error
        source_hash = content_hash(original)
        rewritten = rewrite_markdown(
            text, repository=repository, document=document, moves=moves
        )
        if document in moves and transform_moved is not None:
            rewritten = transform_moved(document, rewritten)
        if document not in moves and rewritten == text:
            # Even an untouched file could gain a reference after preview.
            preconditions.append(FileFingerprint(document, source_hash))
            continue
        changes.append(
            FileChange(
                source=document,
                destination=moves.get(document, document),
                content=rewritten.encode("utf-8"),
                expected_source_hash=source_hash,
            )
        )
    return DocumentChangeSet(operation, tuple(changes), tuple(preconditions))


def _read_verified(path: Path, expected_hash: str, role: str) -> bytes:
    if not path.is_file():
        raise DocToolError(f'{role} disappeared after preview: "{path}"')
    content = path.read_bytes()
    if content_hash(content) != expected_hash:
        raise DocToolError(f'{role} was modified after preview: "{path}"')
    return content


def apply_change_set(
    change_set: DocumentChangeSet,
    *,
    validator: Callable[[], None] | None = None,
) -> None:
    for item in change_set.preconditions:
        _read_verified(item.path, item.expected_hash, "document input")

    # Retain only the verified bytes needed to undo moves and in-place edits.
    snapshots: dict[Path, bytes | None] = {}
    for change in change_set.changes:
        snapshots[change.source] = _read_verified(
            change.source, change.expected_source_hash, "change source"
        )
        if change.source != change.destination:
            if change.destination.exists():
                raise DocToolError(
                    f'change destination appeared after preview: "{change.destination}"'
                )
            snapshots[change.destination] = None

    created_directories: set[Path] = set()
    try:
        for change in change_set.changes:
            candidate = change.destination.parent
            while not candidate.exists():
                created_directories.add(candidate)
                candidate = candidate.parent
            atomic_write(change.destination, change.content)
        for change in change_set.changes:
            if change.source != change.destination:
                change.source.unlink()
        if validator is not None:
            validator()
    except BaseException:
        for path, content in snapshots.items():
            if content is None:
                path.unlink(missing_ok=True)
            else:
                atomic_write(path, content)
        for directory in sorted(
            created_directories,
            key=lambda path: len(path.parts),
            reverse=True,
        ):
            try:
                directory.rmdir()
            except OSError:
                pass
        raise
