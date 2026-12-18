"""Stable Markdown and JSON rendering for documentation results."""

from __future__ import annotations

import json
from pathlib import Path
from typing import Sequence

from .archive import ArchivePreview
from .changes import DocumentChangeSet
from .model import Diagnostic, Document, DocumentReferences
from .lifecycle import Plan


def markdown_cell(value: str) -> str:
    return value.replace("\\", "\\\\").replace("|", "\\|")


def render_documents(
    documents: Sequence[Document],
    *,
    output_format: str,
) -> str:
    if output_format == "json":
        return json.dumps(
            {
                "schemaVersion": 1,
                "documents": [
                    {
                        "path": document.path.as_posix(),
                        "title": document.title,
                        "kind": document.kind.value,
                        **(
                            {"summary": document.summary}
                            if document.summary
                            else {}
                        ),
                        **(
                            {"modules": list(document.modules)}
                            if document.modules
                            else {}
                        ),
                    }
                    for document in documents
                ],
            },
            indent=2,
        )
    lines = [
        "| Document | Kind | Summary | Modules |",
        "| --- | --- | --- | --- |",
    ]
    lines.extend(
        f"| [{markdown_cell(document.title)}]({document.path.as_posix()}) | "
        f"{document.kind.value} | {markdown_cell(document.summary)} | "
        f"{markdown_cell(', '.join(document.modules))} |"
        for document in documents
    )
    return "\n".join(lines)


def render_diagnostics(
    diagnostics: Sequence[Diagnostic],
    *,
    output_format: str,
    document_count: int,
) -> str:
    if output_format == "json":
        return json.dumps(
            {
                "schemaVersion": 1,
                "operation": "validate",
                "documents": document_count,
                "diagnostics": [
                    {
                        "code": diagnostic.code,
                        "severity": diagnostic.severity.value,
                        "path": diagnostic.path.as_posix(),
                        **(
                            {"line": diagnostic.line}
                            if diagnostic.line is not None
                            else {}
                        ),
                        **(
                            {"target": diagnostic.target}
                            if diagnostic.target is not None
                            else {}
                        ),
                        "message": diagnostic.message,
                    }
                    for diagnostic in diagnostics
                ],
            },
            indent=2,
        )
    if not diagnostics:
        return f"Validated {document_count} documentation file(s)."
    return "\n".join(
        f"{diagnostic.severity.value} [{diagnostic.code}]: {diagnostic.path.as_posix()}"
        f"{f':{diagnostic.line}' if diagnostic.line is not None else ''}: "
        f"{diagnostic.message}"
        f"{f' ({diagnostic.target})' if diagnostic.target else ''}"
        for diagnostic in diagnostics
    )


def render_references(
    references: DocumentReferences,
    *,
    output_format: str,
) -> str:
    if output_format == "json":
        return json.dumps(
            {
                "schemaVersion": 1,
                "document": references.document.path.as_posix(),
                "inbound": [
                    {
                        "path": document.path.as_posix(),
                        "line": line,
                    }
                    for document, line in references.inbound
                ],
                "outbound": [
                    {
                        "path": path.as_posix() if path is not None else None,
                        "line": line,
                        "target": target,
                    }
                    for path, line, target in references.outbound
                ],
            },
            indent=2,
        )
    lines = [f"References for {references.document.path.as_posix()}:", "Inbound:"]
    lines.extend(
        f"  {document.path.as_posix()}:{line}"
        for document, line in references.inbound
    )
    if not references.inbound:
        lines.append("  none")
    lines.append("Outbound:")
    lines.extend(
        f"  {(path.as_posix() if path is not None else target)}:{line}"
        for path, line, target in references.outbound
    )
    if not references.outbound:
        lines.append("  none")
    return "\n".join(lines)


def render_change_set(
    change_set: DocumentChangeSet,
    *,
    repository_root: Path,
    applied: bool,
    output_format: str,
) -> str:
    def relative(path: Path) -> str:
        return path.relative_to(repository_root).as_posix()

    if output_format == "json":
        return json.dumps(
            {
                "schemaVersion": 1,
                "operation": change_set.operation,
                "applied": applied,
                **(
                    {
                        "validation": {
                            "scope": "all",
                            "includeArchive": True,
                            "lifecycles": ["plan", "roadmap"],
                            "status": "passed",
                        }
                    }
                    if applied
                    else {}
                ),
                "changes": [
                    {
                        "source": relative(change.source),
                        "destination": relative(change.destination),
                    }
                    for change in change_set.changes
                ],
            },
            indent=2,
        )
    action = "Applied" if applied else "Would apply"
    lines = [f"{action} document {change_set.operation}:"]
    for change in change_set.changes:
        source = relative(change.source)
        destination = relative(change.destination)
        lines.append(
            f"  {source} -> {destination}"
            if source != destination
            else f"  {destination}"
        )
    if applied:
        lines.append(
            "Validated all documentation, including archives, plans, and roadmaps."
        )
    else:
        lines.append("Dry-run only; remove --dry-run to perform the change.")
    return "\n".join(lines)


def render_listing(
    plans: Sequence[Plan], plans_directory: Path, *, scope: str, output_format: str,
    document_label: str = "plan",
) -> str:
    if output_format == "json":
        repository = plans_directory.parent.parent
        return json.dumps({
            "schemaVersion": 1,
            "scope": scope,
            f"{document_label}s": [
                {
                    "path": plan.path.relative_to(repository).as_posix(),
                    "title": plan.title,
                    "summary": plan.summary,
                    "status": plan.status.value,
                    "completed": plan.completed.isoformat() if plan.completed else None,
                }
                for plan in plans
            ],
        }, indent=2)

    lines = [f"| {document_label.title()} | Primary Scope |", "| --- | --- |"]
    for plan in plans:
        link = plan.path.relative_to(plans_directory).as_posix()
        lines.append(f"| [{markdown_cell(plan.title)}]({link}) | {markdown_cell(plan.summary)} |")
    return "\n".join(lines)


def render_archive(
    preview: ArchivePreview, *, repository_root: Path, applied: bool, label: str, output_format: str,
) -> str:
    if output_format == "json":
        return json.dumps({
            "schemaVersion": 1,
            "operation": f"{label}-archive",
            "month": preview.month,
            "applied": applied and bool(preview.moves),
            "moves": [
                {
                    "source": move.source.relative_to(repository_root).as_posix(),
                    "destination": move.destination.relative_to(repository_root).as_posix(),
                }
                for move in preview.moves
            ],
            "referenceFiles": [path.relative_to(repository_root).as_posix() for path in preview.reference_files],
        }, indent=2)
    if not preview.moves:
        return f"No completed {label}s are awaiting archival for {preview.month}."
    action = "Archived" if applied else "Would archive"
    lines = [
        f"{action}: {move.source.relative_to(repository_root).as_posix()} -> "
        f"{move.destination.relative_to(repository_root).as_posix()}"
        for move in preview.moves
    ]
    verb = "Updated" if applied else "Would update"
    lines.append(f"{verb} {len(preview.reference_files)} referencing Markdown file(s).")
    lines.extend(f"  {path.relative_to(repository_root).as_posix()}" for path in preview.reference_files)
    lines.append(
        f"Archive applied and all {label}s validated."
        if applied
        else "Dry-run only; remove --dry-run to perform the archive."
    )
    return "\n".join(lines)
