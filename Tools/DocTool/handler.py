"""DocTool command handlers shared by the standalone launchers."""

from __future__ import annotations

from argparse import Namespace
from dataclasses import dataclass
from pathlib import Path
from typing import Sequence, TextIO

from . import DocToolError, catalog, validation
from .archive import apply_lifecycle_archive, preview_lifecycle_archive
from .changes import apply_move, prepare_move
from .lifecycle import LIFECYCLES, filter_plans, load_catalog, render_plan_context
from .model import Diagnostic, DiagnosticSeverity, DocumentKind, DocumentRef
from .rendering import (
    render_archive, render_change_set, render_diagnostics, render_documents,
    render_listing, render_references,
)


@dataclass(frozen=True)
class CommandContext:
    repository_root: Path
    stdout: TextIO
    stderr: TextIO


def document_under(value: str | None) -> Path | None:
    if value is None:
        return None
    path = Path(value)
    if path.is_absolute() or ".." in path.parts:
        raise DocToolError("--under must be a repository-relative path")
    if not path.parts or path.parts[0] != "Documentation":
        raise DocToolError('--under must select a path inside "Documentation"')
    return path


def list_documents(args: Namespace, ctx: CommandContext) -> int:
    documents = catalog.list_documents(
        ctx.repository_root,
        under=document_under(args.under),
        kinds=tuple(DocumentKind(kind) for kind in args.kinds or ()),
        query=getattr(args, "document_query", None),
        include_archive=args.include_archive,
    )
    if args.doc_command == "find":
        documents = documents[:args.document_limit]
    if not documents and args.output_format == "markdown":
        raise DocToolError("no documentation files matched the request")
    print(render_documents(documents, output_format=args.output_format), file=ctx.stdout)
    return 0


def references(args: Namespace, ctx: CommandContext) -> int:
    result = catalog.document_references(
        ctx.repository_root,
        DocumentRef.parse(args.document_path), include_archive=args.include_archive,
    )
    print(render_references(result, output_format=args.output_format), file=ctx.stdout)
    return 0


def _report(diagnostics: Sequence[Diagnostic], count: int, output_format: str, stream: TextIO) -> int:
    print(render_diagnostics(diagnostics, output_format=output_format, document_count=count), file=stream)
    return int(any(item.severity is DiagnosticSeverity.ERROR for item in diagnostics))


def validate(args: Namespace, ctx: CommandContext) -> int:
    result = validation.validate(
        ctx.repository_root,
        scope=validation.ValidationScope(args.scope), include_archive=args.include_archive,
        kinds=tuple(DocumentKind(kind) for kind in args.kinds or ()),
    )
    return _report(result.diagnostics, result.document_count, args.output_format, ctx.stdout)


def move(args: Namespace, ctx: CommandContext) -> int:
    changes = prepare_move(
        ctx.repository_root,
        source=DocumentRef.parse(args.source_path),
        destination=DocumentRef.parse(args.destination_path),
    )
    if not args.dry_run:
        apply_move(ctx.repository_root, changes)
    print(render_change_set(
        changes, repository_root=ctx.repository_root,
        applied=not args.dry_run, output_format=args.output_format,
    ), file=ctx.stdout)
    return 0


def lifecycle(args: Namespace, ctx: CommandContext) -> int:
    action = args._command_spec.name
    label = args.doc_command
    config = LIFECYCLES[label]
    directory = config.directory(ctx.repository_root)
    scope = args.scope
    if action == "list" and scope == "archive" and not (args.query or "").strip():
        raise DocToolError("archive listings require --query <title-or-filename>")
    query = args.plan_query if action == "context" else args.query
    catalog = load_catalog(
        directory, config=config, scope=scope, context_query=query if action == "context" else None,
    )
    selected = catalog.select(scope)
    if catalog.diagnostics:
        return _report(catalog.diagnostics, len(selected), args.output_format, ctx.stderr)
    documents = filter_plans(selected, query)
    if not documents and (action == "context" or args.output_format == "markdown"):
        if query or action == "context":
            raise DocToolError(f"no {scope} {label}s match query {query!r}")
        if scope == "completed":
            print(f"No completed {label}s are awaiting archival.", file=ctx.stdout)
            return 0
        raise DocToolError(f"no {scope} {label}s found")
    if action == "context":
        if len(documents) != 1:
            choices = ", ".join(plan.title for plan in documents)
            raise DocToolError(f"plan query {query!r} is ambiguous: {choices}")
        output = render_plan_context(
            documents[0], repository_root=ctx.repository_root, output_format=args.output_format,
        )
    else:
        output = render_listing(
            documents, directory, scope=scope, output_format=args.output_format,
            document_label=label,
        )
    print(output, file=ctx.stdout)
    return 0


def archive(args: Namespace, ctx: CommandContext) -> int:
    config = LIFECYCLES[args.doc_command]
    execute = preview_lifecycle_archive if args.dry_run else apply_lifecycle_archive
    preview = execute(config.directory(ctx.repository_root), args.month, config)
    print(render_archive(
        preview, repository_root=ctx.repository_root,
        applied=not args.dry_run, label=config.document_label, output_format=args.output_format,
    ), file=ctx.stdout)
    return 0
