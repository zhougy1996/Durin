"""Plan and roadmap configuration, catalog loading, and plan execution context."""

from __future__ import annotations

import datetime as dt
import json
import re
from dataclasses import dataclass, replace
from enum import Enum
from pathlib import Path
from typing import Mapping, Sequence

from .markdown import visible_lines
from .model import Diagnostic, DiagnosticSeverity


SUMMARY_PATTERN = re.compile(r"^Summary: (?P<summary>.+)$")
REVIEWED_PATTERN = re.compile(r"^Last reviewed: (?P<date>\d{4}-\d{2}-\d{2})$")
STATUS_PATTERN = re.compile(r"^Status: (?P<status>Active|Completed|Archived)$")
COMPLETED_PATTERN = re.compile(r"^Completed:(?: (?P<date>\d{4}-\d{2}-\d{2}))?$")
CURRENT_STATUS_SECTION = "## Current Status"
COMMON_EXCLUDED_FILES = frozenset({"AGENTS.md"})


@dataclass(frozen=True)
class LifecycleConfig:
    directory_name: str
    title_suffix: str
    document_label: str
    excluded_files: frozenset[str]

    def directory(self, repository: Path) -> Path:
        return repository / "Documentation" / self.directory_name


PLAN_LIFECYCLE = LifecycleConfig(
    directory_name="Plans",
    title_suffix=" Plan",
    document_label="plan",
    excluded_files=COMMON_EXCLUDED_FILES,
)
ROADMAP_LIFECYCLE = LifecycleConfig(
    directory_name="Roadmaps",
    title_suffix=" Roadmap",
    document_label="roadmap",
    excluded_files=COMMON_EXCLUDED_FILES | {"README.md"},
)
LIFECYCLES = {config.document_label: config for config in (PLAN_LIFECYCLE, ROADMAP_LIFECYCLE)}


class PlanStatus(str, Enum):
    ACTIVE = "Active"
    COMPLETED = "Completed"
    ARCHIVED = "Archived"


@dataclass(frozen=True)
class Plan:
    path: Path
    title: str
    summary: str
    status: PlanStatus
    completed: dt.date | None
    context_lines: tuple[str, ...] = ()


@dataclass(frozen=True)
class PlanCatalog:
    active: tuple[Plan, ...]
    completed: tuple[Plan, ...]
    archived: tuple[Plan, ...]
    diagnostics: tuple[Diagnostic, ...]

    @property
    def errors(self) -> tuple[str, ...]:
        return tuple(f"{issue.path.as_posix()}: {issue.message}" for issue in self.diagnostics)

    def select(self, scope: str) -> list[Plan]:
        groups = {
            "active": self.active,
            "completed": self.completed,
            "archive": self.archived,
            "all": self.active + self.completed + self.archived,
        }
        return list(groups[scope])


def _valid_date(value: str, label: str, errors: list[str]) -> dt.date | None:
    try:
        return dt.date.fromisoformat(value)
    except ValueError:
        errors.append(f"{label} must contain a valid calendar date")
        return None


def _matches(path: Path, title: str, query: str) -> bool:
    needle = query.casefold()
    return needle in title.casefold() or needle in path.name.casefold()


def parse_plan(
    path: Path,
    *,
    text: str | None = None,
    default_status: PlanStatus = PlanStatus.ACTIVE,
    config: LifecycleConfig = PLAN_LIFECYCLE,
    context_query: str | None = None,
    scope: str = "all",
) -> tuple[Plan | None, list[str]]:
    """Read through Current Status, continuing only for matching plan context."""
    if text is not None:
        return _parse_header(path, text.splitlines(), config, default_status)
    try:
        with path.open(encoding="utf-8") as stream:
            lines = []
            for line in stream:
                lines.append(line.rstrip("\r\n"))
                if lines[-1] == CURRENT_STATUS_SECTION:
                    break
            plan, errors = _parse_header(path, lines, config, default_status)
            if (
                plan is not None and context_query is not None
                and (scope in {"all", "archive"} or plan.status.value.lower() == scope)
                and _matches(path, plan.title, context_query)
            ):
                lines.extend(stream.read().splitlines())
                plan = replace(plan, context_lines=tuple(lines))
            return plan, errors
    except (OSError, UnicodeError) as error:
        return None, [f"could not read UTF-8 {config.document_label}: {error}"]


def _parse_header(
    path: Path, lines: Sequence[str], config: LifecycleConfig, default_status: PlanStatus,
) -> tuple[Plan | None, list[str]]:
    title_suffix = config.title_suffix
    document_label = config.document_label
    errors: list[str] = []
    title_pattern = re.compile(
        rf"^# (?P<title>.+{re.escape(title_suffix)})$"
    )
    title_match = title_pattern.fullmatch(lines[0]) if lines else None
    if title_match is None:
        errors.append(
            f"first line must be '# <Feature>{title_suffix}'"
        )

    summary_match = SUMMARY_PATTERN.fullmatch(lines[2]) if len(lines) > 2 else None
    if len(lines) < 3 or lines[1] != "" or summary_match is None:
        errors.append("line 3 must be a non-empty 'Summary:' after one blank line")

    reviewed_match = REVIEWED_PATTERN.fullmatch(lines[4]) if len(lines) > 4 else None
    if len(lines) < 5 or lines[3] != "" or reviewed_match is None:
        errors.append("line 5 must be 'Last reviewed: YYYY-MM-DD' after one blank line")
    elif reviewed_match is not None:
        _valid_date(reviewed_match.group("date"), "Last reviewed", errors)

    try:
        current_status_index = lines.index(CURRENT_STATUS_SECTION)
    except ValueError:
        errors.append(f"missing required section '{CURRENT_STATUS_SECTION}'")
        header_lines: list[str] = []
    else:
        header_lines = lines[5:current_status_index]

    status_lines = [line for line in header_lines if line.startswith("Status:")]
    valid_status_matches = [
        match
        for line in status_lines
        if (match := STATUS_PATTERN.fullmatch(line)) is not None
    ]
    if any(STATUS_PATTERN.fullmatch(line) is None for line in status_lines):
        errors.append("Status must be Active, Completed, or Archived")
    if len(status_lines) > 1:
        errors.append("Status must appear at most once")
    status = (
        PlanStatus(valid_status_matches[0].group("status"))
        if len(status_lines) == 1 and valid_status_matches
        else default_status
    )

    completed_lines = [line for line in header_lines if line.startswith("Completed:")]
    if len(completed_lines) > 1:
        errors.append("Completed must appear at most once")
        completed_match = None
    elif completed_lines:
        completed_match = COMPLETED_PATTERN.fullmatch(completed_lines[0])
        if completed_match is None:
            errors.append("Completed must be empty or contain YYYY-MM-DD")
    else:
        completed_match = None

    completed: dt.date | None = None
    if completed_match is not None and completed_match.group("date"):
        completed = _valid_date(completed_match.group("date"), "Completed", errors)

    if (
        status_lines
        and status in {PlanStatus.COMPLETED, PlanStatus.ARCHIVED}
        and completed is None
    ):
        errors.append(
            f"{status.value} {document_label}s must include a Completed date"
        )
    if status is PlanStatus.ACTIVE and completed is not None:
        errors.append(
            f"Active {document_label}s must not include a Completed date"
        )

    if errors or title_match is None or summary_match is None:
        return None, errors
    return (
        Plan(
            path=path,
            title=title_match.group("title").removesuffix(title_suffix),
            summary=summary_match.group("summary"),
            status=status,
            completed=completed,
        ),
        [],
    )


def is_valid_archive_month(value: str) -> bool:
    try:
        return dt.datetime.strptime(value, "%Y-%m").strftime("%Y-%m") == value
    except ValueError:
        return False


def load_catalog(
    plans_directory: Path,
    *,
    config: LifecycleConfig = PLAN_LIFECYCLE,
    context_query: str | None = None,
    scope: str = "all",
    sources: Mapping[Path, str] | None = None,
) -> PlanCatalog:
    document_label = config.document_label
    plans_directory = plans_directory.resolve()
    repository = plans_directory.parent.parent
    archive = plans_directory / "Archive"
    if sources is None:
        paths = [] if scope == "archive" else list(plans_directory.glob("*.md"))
        if scope in {"archive", "all"}:
            paths.extend(archive.rglob("*.md"))
    else:
        paths = list(sources)

    diagnostics: list[Diagnostic] = []
    current: list[Plan] = []
    archived: list[Plan] = []
    seen_titles: dict[str, Path] = {}

    def report(path: Path, code: str, message: str) -> None:
        diagnostics.append(Diagnostic(
            code=f"doc.{document_label}.{code}", severity=DiagnosticSeverity.ERROR,
            path=path.relative_to(repository), message=message,
        ))

    # Report a duplicate against the archived copy when a current title is reused.
    for path in sorted(paths, key=lambda p: (p.is_relative_to(archive), p.as_posix().casefold())):
        in_archive = path.is_relative_to(archive)
        if path.name in (COMMON_EXCLUDED_FILES if in_archive else config.excluded_files):
            continue
        if in_archive and (path.parent.parent != archive or not is_valid_archive_month(path.parent.name)):
            report(path, "archive_layout", f"archived {document_label} must be directly inside an Archive/YYYY-MM directory")
            continue
        plan, errors = parse_plan(
            path,
            text=sources[path] if sources is not None else None,
            default_status=PlanStatus.ARCHIVED if in_archive else PlanStatus.ACTIVE,
            config=config,
            context_query=context_query,
            scope=scope,
        )
        for error in errors:
            report(path, "invalid", error)
        if plan is None:
            continue
        if in_archive:
            if plan.status is not PlanStatus.ARCHIVED:
                report(path, "archive_status", f"{document_label}s inside Archive must be Archived")
            if plan.completed and plan.completed.strftime("%Y-%m") != path.parent.name:
                report(path, "archive_month", "Completed date must match archive month")
        elif plan.status is PlanStatus.ARCHIVED:
            report(path, "archive_location", f"Archived {document_label}s must be moved into Archive")
        (archived if in_archive else current).append(plan)
        key = plan.title.casefold()
        if previous := seen_titles.get(key):
            report(path, "title_duplicate", f"duplicate title also used by {previous.relative_to(plans_directory).as_posix()}")
        else:
            seen_titles[key] = path

    sort_key = lambda plan: (plan.title.casefold(), plan.path.name.casefold())
    active = tuple(sorted(
        (plan for plan in current if plan.status is PlanStatus.ACTIVE),
        key=sort_key,
    ))
    completed = tuple(sorted(
        (plan for plan in current if plan.status is PlanStatus.COMPLETED),
        key=sort_key,
    ))
    archived_plans = tuple(sorted(archived, key=sort_key))
    return PlanCatalog(
        active=active,
        completed=completed,
        archived=archived_plans,
        diagnostics=tuple(diagnostics),
    )


def filter_plans(plans: Sequence[Plan], query: str | None) -> list[Plan]:
    if not query:
        return list(plans)
    return [plan for plan in plans if _matches(plan.path, plan.title, query)]


def _section_lines(lines: Sequence[str], heading: str) -> list[str]:
    try:
        start = lines.index(heading)
    except ValueError:
        return []
    end = next(
        (
            index
            for index in range(start + 1, len(lines))
            if lines[index].startswith("## ")
        ),
        len(lines),
    )
    return list(lines[start:end])


def _heading_block(lines: Sequence[str], start: int) -> list[str]:
    level = len(lines[start]) - len(lines[start].lstrip("#"))
    end = len(lines)
    for index in range(start + 1, len(lines)):
        match = re.match(r"^(?P<marks>#{1,6}) ", lines[index])
        if match is not None and len(match.group("marks")) <= level:
            end = index
            break
    return list(lines[start:end])


def _stage_context(lines: Sequence[str]) -> tuple[dict[str, str | int] | None, str | None]:
    """Stop at the end of the first open stage, falling back to the last stage."""
    stage_pattern = re.compile(r"^### Stage (\d+(?:\.\d+)*): (.+)$")
    stage = None
    latest_handoff = previous_handoff = None
    start, end = 0, None
    has_open_task = False
    for number, line in visible_lines(lines):
        index = number - 1
        heading = stage_pattern.fullmatch(line)
        if heading or line.startswith("## "):
            if stage and end is None:
                end = index
                if has_open_task:
                    break
            if heading:
                stage = heading
                start, end = index, None
                previous_handoff = latest_handoff
        elif re.match(r"^#{3,6} .*handoff", line, re.IGNORECASE):
            latest_handoff = index
        elif stage and end is None and re.match(r"^\s*- \[ \] ", line):
            has_open_task = True

    if stage is None:
        return None, None
    identifier, title = stage.groups()
    selected = {
        "number": identifier if "." in identifier else int(identifier),
        "title": title,
        "content": "\n".join(lines[start:end]).strip(),
    }
    handoff = None
    if previous_handoff is not None:
        handoff = "\n".join(_heading_block(lines, previous_handoff)).strip()
    return selected, handoff


def render_plan_context(
    plan: Plan,
    *,
    repository_root: Path,
    output_format: str,
) -> str:
    """Render the minimum standard context needed to continue one plan."""
    lines = plan.context_lines or plan.path.read_text(encoding="utf-8").splitlines()
    current_status = _section_lines(lines, CURRENT_STATUS_SECTION)
    related_code = _section_lines(lines, "## Related Code")
    header_end = lines.index(CURRENT_STATUS_SECTION) if current_status else len(lines)
    header = list(lines[:header_end])

    selected, previous_handoff = _stage_context(lines)
    relative_path = plan.path.relative_to(repository_root).as_posix()
    if output_format == "json":
        return json.dumps(
            {
                "schemaVersion": 1,
                "operation": "plan-context",
                "path": relative_path,
                "title": plan.title,
                "summary": plan.summary,
                "status": plan.status.value,
                "completed": plan.completed.isoformat() if plan.completed else None,
                "currentStatus": "\n".join(current_status[1:]).strip(),
                "selectedStage": selected,
                "previousHandoff": previous_handoff,
                "relatedCode": "\n".join(related_code[1:]).strip(),
            },
            indent=2,
        )

    output = ["\n".join(header).strip(), "\n".join(current_status).strip()]
    if selected is not None:
        output.append("## Selected Current Stage\n\n" + str(selected["content"]))
    if previous_handoff:
        output.append("## Previous Handoff Context\n\n" + previous_handoff)
    if related_code:
        output.append("\n".join(related_code).strip())
    return "\n\n".join(section for section in output if section)
