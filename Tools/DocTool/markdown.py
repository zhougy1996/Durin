"""Single-line Markdown destinations shared by readers and file moves."""

from __future__ import annotations

import os
import re
from pathlib import Path
from typing import Iterable
from urllib.parse import quote, unquote

from .model import DocumentLink


_FENCE = re.compile(r"^\s*(`{3,}|~{3,})(.*)$")
# Consume code spans before looking for links inside them. Only the destination
# is replaceable, leaving the label, optional title and delimiters intact.
_TOKEN = re.compile(
    r"(?P<ticks>`+)(?!`).*?(?<!`)(?P=ticks)(?!`)"
    r"|(?:(?P<inline>!?\[[^\]]*\]\()|^\s*\[[^\]]+\]:)\s*"
    r"(?P<angle><)?(?P<target>(?(angle)[^>]+|(?:[^\s()<>]|\([^()\s]*\))+))"
    r"(?(angle)>)(?:[ \t]+(?:\"[^\"]*\"|'[^']*'|\([^)]*\)))?"
    r"(?(inline)\s*\)|(?=\s|$))"
    r"|\b[a-zA-Z][\w+.-]*://\S+"
)
_EXTERNAL = re.compile(r"(?:[a-zA-Z][a-zA-Z0-9+.-]*:|//)")


def visible_lines(lines: Iterable[str]) -> Iterable[tuple[int, str]]:
    fence = ""
    for number, line in enumerate(lines, 1):
        marker = _FENCE.match(line)
        if fence:
            if marker and marker[1].startswith(fence) and not marker[2].strip():
                fence = ""
        elif marker:
            fence = marker[1]
        else:
            yield number, line


def _path(target: str) -> str:
    return target.partition("#")[0].partition("?")[0]


def _resolve(repository: Path, document: Path, target: str) -> tuple[Path | None, bool]:
    external = bool(_EXTERNAL.match(target))
    resolved = None
    if not external:
        path = unquote(_path(target)).replace("\\", "/")
        if path and not path.startswith("/") and not Path(path).drive and "\0" not in path:
            candidate = (document.parent / path).resolve()
            if candidate.is_relative_to(repository):
                resolved = candidate.relative_to(repository)
    return resolved, external


def document_links(repository: Path, document: Path, text: str) -> Iterable[DocumentLink]:
    for number, line in visible_lines(text.splitlines()):
        for match in _TOKEN.finditer(line):
            if target := match["target"]:
                resolved, external = _resolve(repository, document, target)
                yield DocumentLink(target, number, resolved, external)


def rewrite_markdown(
    text: str, *, repository: Path, document: Path, moves: dict[Path, Path]
) -> str:
    if not moves:
        return text
    output = moves.get(document, document)
    # Repository paths in prose and standalone code literals are independent
    # of the containing file. Never run these replacements over a link or URL.
    paths = {}
    for source, destination in moves.items():
        old = source.relative_to(repository).as_posix()
        new = destination.relative_to(repository).as_posix()
        paths[old] = new
        paths[old.replace("/", "\\")] = new.replace("/", "\\")
    names = "|".join(map(re.escape, paths))
    tokens = re.compile(
        _TOKEN.pattern + rf"|(?<![\w./\\-])(?P<literal>{names})(?![\w/\\-]|\.\w)"
    )

    def replace(match: re.Match[str]) -> str:
        if match["literal"]:
            return paths[match[0]]
        if ticks := match["ticks"]:
            literal = match[0][len(ticks):-len(ticks)]
            return ticks + paths.get(literal, literal) + ticks
        target = match["target"]
        if not target:
            return match[0]
        resolved, _ = _resolve(repository, document, target)
        if resolved is None:
            return match[0]
        source = repository / resolved
        if source not in moves and output.parent == document.parent:
            return match[0]
        relative = os.path.relpath(moves.get(source, source), output.parent)
        encoded = quote(relative.replace(os.sep, "/"), safe="/ " if match["angle"] else "/")
        start = match.start("target") - match.start()
        return match[0][:start] + encoded + match[0][start + len(_path(target)):]

    lines = text.splitlines(keepends=True)
    for number, line in visible_lines(lines):
        lines[number - 1] = tokens.sub(replace, line)
    return "".join(lines)
