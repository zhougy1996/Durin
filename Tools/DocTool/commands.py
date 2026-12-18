from __future__ import annotations

from durin_cli.specification import ArgumentSpec, CommandSpec, argument
from durin_cli.options import DRY_RUN

from .model import LIFECYCLE_SCOPES, DocumentKind, ValidationScope


OUTPUT = argument("--format", choices=("markdown", "json"), default="markdown", dest="output_format")
LIST_SCOPES = tuple(scope.value for scope in LIFECYCLE_SCOPES)
VALIDATION_SCOPES = tuple(scope.value for scope in ValidationScope)
DOCUMENT_KINDS = tuple(kind.value for kind in DocumentKind)

PLAN_LIST_ARGUMENTS = (
    argument("--scope", choices=LIST_SCOPES, default=ValidationScope.ACTIVE.value),
    argument("--query", help="filter by title or filename (required for archive)"),
)
PLAN_ARCHIVE_ARGUMENTS = (
    argument("month", help="completion month in YYYY-MM form"),
    DRY_RUN,
)


def command(name: str, summary: str, handler: str, *arguments: ArgumentSpec) -> CommandSpec:
    return CommandSpec(name, summary, f"DocTool.handler:{handler}", arguments=(*arguments, OUTPUT))


def lifecycle_command(name: str, summary: str) -> CommandSpec:
    plans = name == "plan"
    commands = [
        command(
            "list", f"list {'implementation plans' if plans else 'engineering roadmaps'}",
            "lifecycle", *PLAN_LIST_ARGUMENTS,
        ),
    ]
    if plans:
        commands.append(command(
            "context", "show compact implementation context for one plan", "lifecycle",
            argument("plan_query", metavar="QUERY"),
            argument("--scope", choices=(*LIST_SCOPES, ValidationScope.ALL.value), default=ValidationScope.ACTIVE.value),
        ))
    return CommandSpec(
        name, summary, default_subcommand="list",
        subcommands=(
            *commands,
            command(
                "archive", f"archive one {'completion' if plans else 'roadmap completion'} month",
                "archive", *PLAN_ARCHIVE_ARGUMENTS,
            ),
        ),
    )


DOCUMENT_ARCHIVE = argument("--include-archive", action="store_true", help="include archived plans and roadmaps")
DOCUMENT_KIND = argument("--kind", dest="kinds", choices=DOCUMENT_KINDS, action="append", help="restrict to a document kind (repeatable)")
DOCUMENT_FILTERS = (
    argument("--under", help="repository-relative Documentation path"),
    DOCUMENT_KIND,
    DOCUMENT_ARCHIVE,
)


def command_spec() -> CommandSpec:
    return CommandSpec(
        "doc", "discover, validate, and safely change documentation",
        default_subcommand="list",
        subcommands=(
            command("list", "list repository documentation", "list_documents", *DOCUMENT_FILTERS),
            command(
                "find", "find documentation by natural-language terms", "list_documents",
                argument("document_query", metavar="QUERY"),
                argument("--limit", dest="document_limit", type=int, choices=range(1, 101),
                         default=10, metavar="1..100", help="maximum ranked results (default: 10)"),
                *DOCUMENT_FILTERS,
            ),
            command(
                "refs", "show inbound and outbound document references", "references",
                argument("document_path", metavar="PATH"), DOCUMENT_ARCHIVE,
            ),
            command(
                "validate", "validate repository documentation", "validate",
                DOCUMENT_KIND,
                argument("--scope", choices=VALIDATION_SCOPES, default=ValidationScope.ALL.value,
                         help="active, completed and archive require --kind plan or --kind roadmap"),
                DOCUMENT_ARCHIVE,
            ),
            command(
                "move", "move a document and repair references, or preview with --dry-run", "move",
                argument("source_path", metavar="SOURCE"), argument("destination_path", metavar="DESTINATION"),
                DRY_RUN,
            ),
            lifecycle_command("plan", "manage implementation-plan lifecycle"),
            lifecycle_command("roadmap", "manage engineering-roadmap lifecycle"),
        ),
    )
