# DAST 17 Package Summary Plan

Summary: Move persistent package flags into the fixed summary and migrate the checked-in corpus to one DAST v17 baseline.

Last reviewed: 2026-12-20

Status: Archived
Completed: 2026-12-20

## Current Status

Inventory at `952bbc537` found 39 v16 main files (33 assets including three
cooked texture fixtures, six maps) and eight raw bulk companions. Only the six
maps carry the v16 package flag field. The workspace was clean.

Stage 0 passed on `82ef0a68a` plus the migration changes. The temporary
offline pass used the v16 reader to verify the input graphs and the v17
reader and writer to verify all 39 output closures. Each new main image
round-tripped byte for byte. Imports through end of file and all eight bulk
companions matched the originals. Removed the converter and v16 decoder.

Win64-Debug-DurinEditor built all production targets. All 25 selected native
targets passed after removing the converter. Coverage included summary
integrity, rejection of v16 and unknown flag bits, Registry projection,
all three cooked texture fixtures, package persistence, Cook, editor workflows,
World Partition and both projects. The CTest receipt is
`20261220-021448-990801-39240-ctest.log`.

Fresh identity audits reported v17 with ready object and reference inventories
for RoadWeaver (15 packages) and Sandbox (33, including shared content).
Both editors and both staged Debug games exited normally after 30 ticks.
Checked all 44 exported packages, including 29 generated map cells, for
the expected summary flags and absence of old wire tags. Other platforms
and Release builds were outside this verification.

## Goal

Write the persistent mask as a little-endian uint32 at byte 44. Keep the
preceding offsets in place, start Names at byte 112 and cover flags with
the header hash. Keep a single source of truth in the summary. Reject v16
and invalid masks on all readers. Preserve ordinary tags and bulk bytes.
Follow the [baseline policy](../../../Runtime/ObjectSystem/Versioning.md#early-development-compatibility).

## Implementation Stages

### Stage 0: Move package flags into the v17 summary and migrate the corpus

- [x] Use an offline conversion scoped to the inventory. Verify old graphs,
  new round trips, references and external bulk. Remove conversion code.
- [x] Update readers, writers, projections and Cook reuse. Exercise version,
  mask, hash and Registry boundaries. Refresh the owning documentation.
- [x] [Build](../../../Agents/BuildAndRun.md) all non-test targets for the shared
  summary ABI. [Test](../../../Agents/Testing.md) package and asset consumers,
  cooked textures, World Partition and project startup across the workspace.
  Verify a fresh staged game and both project catalogs after restart.
