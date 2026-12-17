# Agent Documentation Workflow

## Discover Documents

When the owning document is unknown, search matching rows in
[Documentation](../README.md) or run `.\DocTool.bat find "<task terms>" --limit 5` using
the host DocTool launcher. When it is known, search its headings and task terms
before opening the relevant sections. Follow the bounded-reading policy in
[Documentation](../README.md#reading-reference-sections).

## Validate Changes

For content edits, start with changed-document validation:

```powershell
.\DocTool.bat validate --scope changed
```

For plan and roadmap lifecycle changes, follow the owning rules below and
include archives to check title uniqueness and archive placement.
Use `.\DocTool.bat validate --scope all` for a repository-wide documentation audit; add
`--include-archive` for an explicit historical audit.
Successful document mutations include a validation receipt; reuse it unless
later edits or an explicit audit require validation again.

Keep generated test reports, logs, inventories and raw timing samples under the
ignored `Build/` tree or in a CI artifact store, not `Documentation/Plans/Evidence/`.
Commit concise acceptance summaries with the tested revision, selection,
reproduction settings and remaining gates in the owning plan. Timing claims still
require retrievable raw samples; moving reports out of Git does not waive that gate.

## Apply Document Operations

Document move and monthly archive commands apply immediately and
validate transactionally. Pass `--dry-run` only when a preview is needed.
Create specialized files directly from the minimal template in the nearest
`AGENTS.md`, then run the applicable validator. Review the generated diff,
including every reported referencing file after structural operations.

Read only the rules for the operation being performed:

- [Plan completion and archive](../Plans/AGENTS.md#archive-workflow)
- [Roadmap lifecycle and archive](../Roadmaps/AGENTS.md#lifecycle)
- [Move commands and transaction behavior](../Development/Tooling/DocTool.md)

## Read the Owning Rules

Before editing, read [Documentation Rules](../AGENTS.md) and the nearest
directory `AGENTS.md`.
For documentation command changes or diagnosis, start with
[DocTool command interface](../Development/Tooling/DocTool.md).
Read [Build And Run](../Development/Build/BuildAndRun.md) only if the issue also
involves setup, build ownership, or recovery.
