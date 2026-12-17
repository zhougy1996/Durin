# DocTool Command Interface

Summary: Find, validate, and move documentation and manage plans and roadmaps.

Last reviewed: 2026-12-17

## Launch DocTool

Run `.\DocTool.bat` on Windows or `./DocTool` on macOS and Linux.
The examples below use Windows paths. Both launchers use the checkout's
virtual environment when present and otherwise look for Python 3.10 or newer.
You can also run `python Tools/DocTool` from the repository root.
DocTool needs only the Python standard library and the repository's shared
CLI code. It does not require DevTool setup.

Run `.\DocTool.bat --help` for all commands or add `--help` after a command
group. DocTool, `plan`, and `roadmap` each default to `list`.
Every command defaults to Markdown. Use `--format markdown` to select it
explicitly or `--format json` for a structured result with `schemaVersion`.
JSON listings return an empty array when nothing matches. Validation returns
exit code 1 on errors and includes diagnostics in the JSON result.

## Discovery And Validation

`list`, `find`, and `validate` accept five values for `--kind`. Ordinary documents
and README files use `reference`. AGENTS.md files use `policy`. Other files in
`Investigations/`, `Plans/`, and `Roadmaps/` use `investigation`, `plan`, and
`roadmap` respectively. Use `--under` with `list` or `find` to narrow results
by directory, for example `--under Documentation/Editor/Guides`.

`find` matches each query term as a case-insensitive substring. Results that
match all terms in the title or path come first. Results that also need the
summary, modules, or keywords come next. Matches that need the body come last.
Within a group, more terms in the title or path rank higher. Ties are sorted
by repository-relative path. Use `--include-archive` to include archived plans
and roadmaps.

```powershell
.\DocTool.bat list --under Documentation\Runtime
.\DocTool.bat find "asset package" --kind reference
.\DocTool.bat refs Documentation\Runtime\Assets\Packages\AssetPackages.md
.\DocTool.bat plan context "<title-or-filename>"
.\DocTool.bat validate --scope changed
```

Use `validate` for all document kinds. Repeat `--kind` to combine filters.
The default scope checks current files. `--scope changed` selects Git changes,
including untracked files.
Use `--include-archive` for a full lifecycle check across current and archived
documents, including duplicate titles, archive layout and completion months.

```powershell
.\DocTool.bat validate --kind plan --kind roadmap --include-archive
.\DocTool.bat validate --kind plan --scope active --format json
```

The `active`, `completed`, and `archive` scopes require `--kind plan` or
`--kind roadmap`. The archive scope includes archived files automatically.
Validation reports go to standard output. Each diagnostic has a code,
severity, repository-relative path, message and optional line or target.
JSON reports use `operation` set to `validate`, a `documents` count and a
`diagnostics` array. Warnings alone leave the exit code at zero.

Validation checks mechanical repository rules.
Review ownership separately using `Documentation/AGENTS.md`.

## Document Changes

Create specialized documentation files directly from the minimal template in
the nearest `AGENTS.md`, then run the applicable validator. The `move`,
`plan archive`, and `roadmap archive` commands apply changes immediately.
Use `--dry-run` to preview without writing.

```powershell
.\DocTool.bat move Documentation\Runtime\Old.md Documentation\Runtime\New.md
.\DocTool.bat move Documentation\Runtime\Old.md Documentation\Runtime\New.md --dry-run
```

Mutations check file fingerprints and roll back on validation failure.
DocTool recognizes single-line links, images and reference definitions.
It ignores link examples in fenced code blocks and inline code. Moves and
archives rewrite local paths while preserving titles, queries and fragments.
They also update repository-relative paths in prose and standalone code
literals.

The success output records the validation performed. Repeat those checks only after further changes
or for an explicit audit.

## Lifecycle Commands

`plan list` and `roadmap list` default to `--scope active`. Use `--scope completed`
for pending archives. To search archived documents, specify `--scope archive`
and `--query "<title-or-filename>"`. Markdown results share one table across
months, with the archive month in each link.

`.\DocTool.bat plan list --format json` returns a `plans` array. Roadmap
listings use `roadmaps`. Each entry includes the repository-relative path,
title, summary, status, and completion date. Archive results include `moves`,
`referenceFiles`, and `applied`. Previews and empty batches set `applied` to
`false`.

`.\DocTool.bat plan context <query>` resolves exactly one plan and emits its metadata,
current status, selected stage, nearest preceding handoff, and Related Code.
DocTool selects the first stage with an unchecked task, or the last stage if
none remain open. JSON `selectedStage` contains `number`, `title`, and `content`,
or is `null` when the plan has no stages. Use `--scope` for
completed or archived plans and `--format json` for structured consumption.
Plan and roadmap lifecycle commands follow their nearest authoring rules.
The concise Agent workflow is [Agent Documentation Workflow](../../Agents/Documentation.md).
