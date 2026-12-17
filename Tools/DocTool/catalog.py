"""Document discovery, search, and reference lookup."""

from __future__ import annotations

import os
import re
from pathlib import Path
from typing import Iterable, Literal, Sequence

from . import DocToolError
from .markdown import document_links
from .model import (
    Diagnostic,
    DiagnosticSeverity,
    Document,
    DocumentCatalog,
    DocumentKind,
    DocumentRef,
    DocumentReferences,
    infer_document_kind,
)


TITLE_PATTERN = re.compile(r"^# (?P<title>.+?)\s*$")
SUMMARY_PATTERN = re.compile(r"^Summary:\s*(?P<value>.+?)\s*$", re.MULTILINE)
MODULES_PATTERN = re.compile(r"^Modules:\s*(?P<value>.+?)\s*$", re.MULTILINE)
KEYWORDS_PATTERN = re.compile(r"^Keywords:\s*(?P<value>.+?)\s*$", re.MULTILINE)
SEARCH_TOKEN_PATTERN = re.compile(r"[^\W_]+", re.UNICODE)


def _read_header(path: Path) -> str:
    """Listings need only the metadata before the first section and the title."""
    lines = []
    has_title = False
    with path.open(encoding="utf-8") as stream:
        for line in stream:
            if has_title and line.startswith("## "):
                break
            has_title = has_title or bool(TITLE_PATTERN.fullmatch(line.rstrip("\n")))
            lines.append(line)
    return "".join(lines)


def _parse_document(
    repository_root: Path,
    relative_path: Path,
    mode: Literal["list", "find", "full"],
) -> tuple[Document | None, Diagnostic | None]:
    absolute_path = repository_root / relative_path
    try:
        text = _read_header(absolute_path) if mode == "list" else absolute_path.read_text(encoding="utf-8")
    except (OSError, UnicodeError) as error:
        return None, Diagnostic(
            code="doc.read.failed",
            severity=DiagnosticSeverity.ERROR,
            message=f"could not read UTF-8 Markdown: {error}",
            path=relative_path,
        )
    title = ""
    for line in text.splitlines():
        if match := TITLE_PATTERN.fullmatch(line):
            title = match.group("title")
            break
    links = tuple(document_links(repository_root, absolute_path, text)) if mode == "full" else ()
    metadata_text = text.partition("\n## ")[0]
    summary_match = SUMMARY_PATTERN.search(metadata_text)
    modules_match = MODULES_PATTERN.search(metadata_text)
    keywords_match = KEYWORDS_PATTERN.search(metadata_text)
    return (
        Document(
            ref=DocumentRef(relative_path),
            kind=infer_document_kind(relative_path),
            title=title,
            links=links,
            summary=summary_match.group("value").strip() if summary_match else "",
            modules=(
                tuple(
                    module.strip()
                    for module in modules_match.group("value").split(",")
                    if module.strip()
                )
                if modules_match
                else ()
            ),
            keywords=(
                tuple(SEARCH_TOKEN_PATTERN.findall(keywords_match.group("value")))
                if keywords_match
                else ()
            ),
            search_text=text if mode != "list" else "",
        ),
        None,
    )


def _search_rank(document: Document, terms: set[str]) -> tuple[int, int] | None:
    """Prefer earlier fields, then fewer terms missing from the title and path."""
    heading = f"{document.title} {document.ref.as_posix()}".casefold()
    missing = {term for term in terms if term not in heading}
    if not missing:
        return (0, 0)
    metadata = " ".join((document.summary, *document.modules, *document.keywords)).casefold()
    if all(term in metadata for term in missing):
        return (1, len(missing))
    text = document.search_text.casefold()
    if all(term in text for term in missing):
        return (2, len(missing))
    return None


def is_archived(path: Path) -> bool:
    return path.is_relative_to("Documentation/Plans/Archive") or path.is_relative_to("Documentation/Roadmaps/Archive")


def _visible(path: Path, include_archive: bool) -> bool:
    return (
        path.parts[:1] == ("Documentation",)
        and ".." not in path.parts
        and not path.is_relative_to("Documentation/Local")
        and (include_archive or not is_archived(path))
    )


def _document_paths(root: Path, under: Path, include_archive: bool) -> Iterable[Path]:
    if not _visible(under, include_archive):
        return
    start = root / under
    if not start.resolve().is_relative_to(root / "Documentation"):
        return
    if start.is_file():
        if start.match("*.md"):
            yield under
        return
    for directory, children, files in os.walk(start):
        relative = Path(directory).relative_to(root)
        children[:] = [name for name in children if _visible(relative / name, include_archive)]
        for name in files:
            if Path(name).match("*.md"):
                yield relative / name


def list_documents(
    repository_root: Path,
    *,
    under: Path | None = None,
    kinds: Sequence[DocumentKind] = (),
    query: str | None = None,
    include_archive: bool = False,
) -> tuple[Document, ...]:
    repository_root = repository_root.resolve()
    terms = set(SEARCH_TOKEN_PATTERN.findall(query.casefold())) if query is not None else set()
    if query is not None and not terms:
        return ()
    paths = _document_paths(repository_root, under or Path("Documentation"), include_archive)
    ranked = []
    for path in paths:
        if kinds and infer_document_kind(path) not in kinds:
            continue
        document, _ = _parse_document(repository_root, path, "find" if terms else "list")
        if document is None:
            continue
        rank = _search_rank(document, terms) if terms else (0, 0)
        if rank is not None:
            ranked.append((rank, document))
    ranked.sort(key=lambda item: (item[0], item[1].ref.as_posix().casefold()))
    return tuple(document for _, document in ranked)


def load_document_catalog(
    repository_root: Path,
    *,
    include_archive: bool = False,
    changed: set[Path] | None = None,
    kinds: Sequence[DocumentKind] = (),
) -> DocumentCatalog:
    repository_root = repository_root.resolve()
    documents: list[Document] = []
    diagnostics: list[Diagnostic] = []
    if not (repository_root / "Documentation").is_dir():
        diagnostics.append(Diagnostic(
            code="doc.root.missing",
            severity=DiagnosticSeverity.ERROR,
            message='repository does not contain a "Documentation" directory',
            path=Path("Documentation"),
        ))
        return DocumentCatalog(repository_root, (), tuple(diagnostics))

    if changed is None:
        paths = _document_paths(repository_root, Path("Documentation"), include_archive)
    else:
        paths = {
            path for path in changed
            if _visible(path, include_archive) and (repository_root / path).is_file()
            and (repository_root / path).resolve().is_relative_to(repository_root / "Documentation")
        }

    for path in sorted(paths, key=lambda item: item.as_posix().casefold()):
        if kinds and infer_document_kind(path) not in kinds:
            continue
        document, issue = _parse_document(repository_root, path, "full")
        if issue is not None:
            diagnostics.append(issue)
        if document is not None:
            documents.append(document)
    return DocumentCatalog(repository_root, tuple(documents), tuple(diagnostics))


def document_references(
    repository_root: Path,
    ref: DocumentRef,
    *,
    include_archive: bool = False,
) -> DocumentReferences:
    catalog = load_document_catalog(repository_root, include_archive=include_archive)
    document = catalog.find(ref)
    if document is None:
        raise DocToolError(f'document was not found: "{ref.as_posix()}"')
    inbound: list[tuple[Document, int]] = []
    for candidate in catalog.documents:
        for link in candidate.links:
            if link.resolved_path == ref.path:
                inbound.append((candidate, link.line))
    outbound = tuple(
        (
            DocumentRef(link.resolved_path)
            if link.resolved_path is not None
            and link.resolved_path.parts
            and link.resolved_path.parts[0] == "Documentation"
            and link.resolved_path.suffix.casefold() == ".md"
            else None,
            link.line,
            link.target,
        )
        for link in document.links
        if not link.external
    )
    return DocumentReferences(document, tuple(inbound), outbound)
