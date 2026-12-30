# UE 5.8 World Partition Object Model Plan

Summary: Give Runtime Hash ownership of generated cells, separate level streaming from spatial data and define the PIE and cooked object graphs.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

All four stages are complete. World owns the transient
participating streamers and advances all level transitions. Runtime Hash
still owns the generated catalog. With no cross-pass tracking left in Policy,
Durin uses a private per-pass `FWorldPartitionStreamingPolicy` and removes the
reflected policy object. The World activation count survives repeated passes
within a tick. Load allowance and source sampling belong to one pass.

Stage 4 audited Engine and Sandbox against the pre-migration API in the
parent of `8285c73318`. No mixed-array callers, saved actor ID lists, legacy
readers or second persistent demand owner remain. PIE and Cook share cell
binding. World validates both streamer types through the same ownership
and source checks. Cell ID and hierarchy remain in the map layout. The
[Level System](../../../Runtime/World/LevelSystem.md) and
[Cooking](../../../Runtime/Assets/Build/Cooking.md) contracts cover the final graph.

On `c50bf0fab` plus Stage 4, Win64-Debug-DurinEditor passed `WorldTests`,
`EditorHostToolTests`, `AssetPackageTests`, `CookFunctionalTests`,
`WorldPartitionQualificationTests` and `WorldPartitionLifecycleQualificationTests`.
Win64-Debug-DurinGame passed the temporary `AssetPackageTests` consumer
`FPackageAssetTests.StageFourGame` against the fresh two-cell incremental Cook.
Both payloads stayed unresolved through GC and streamed at their expected
locations. The local consumer was removed. GPU qualification was outside
the migration gates. No required coverage remains open.

Stage 3 passed on `8b42d5195` plus the Stage 3 tests. Win64-Debug-DurinEditor
passed `WorldTests`, `EditorHostToolTests`, `AssetPackageTests`, `CookFunctionalTests`
and `WorldPartitionLifecycleQualificationTests`. The tests cover separate PIE
sessions and reloads, invalid streamer ownership, interruption during cell
capture, cancellation during parent capture and GC before demand. An ordinary
map with a simulated version 9 cache entry was recaptured. A two-cell map
reused both payloads on a warm Cook and one after a spatial actor moved
within its cell. Spatial qualification passed on `5c1d8a60bf` plus the earlier
test cleanup. Its inputs did not change.

A temporary `AssetPackageTests` case on Win64-Debug-DurinGame loaded that
last Cook output with editor code and editor-only data disabled. After GC
both soft references remained unresolved. Moving the pawn streamed the
edited actor at X=8 and the unchanged actor at X=805. The local fixture
path and consumer were removed after verification.

Stage 2 validation used `050b7b442` plus the Stage 2 changes on
Win64-Debug-DurinEditor. `WorldTests`, `WorldPartitionLifecycleQualificationTests`,
`AssetPackageTests`, `EditorHostToolTests` and
`StaticMeshRenderPreparationVulkanTests` passed. The mixed World test withdrew
or retired cold requests before pumping completions, verified independent
consumer survival, checked source changes from a direct placement callback
and forced GC before and after eviction. Existing tests cover work checkpoints,
renewed priority, per-tick admission and 4096-cell lifecycle transitions.

Map Cook serializer version 10 covers both ordinary and partitioned maps
because both used the old placement field. Cell payloads retain version 9.

Stage 1 validation used `14b8e3c08` plus the Stage 1 changes on Win64-Debug-DurinEditor.
`WorldTests`, `EditorHostToolTests`, `AssetPackageTests`, `CookFunctionalTests`,
`WorldPartitionQualificationTests`, `WorldPartitionLifecycleQualificationTests`
and `StaticMeshRenderPreparationVulkanTests` passed. Coverage includes
independent ID scopes, same-size Cook regeneration, nested map rejection,
mixed demand, spatial query comparison and 4096-cell PIE retirement.
`DirectionalShadowBaselineVulkanTests` compiled after fixture migration.
GPU qualification was not run.

Continue the [level scene integration work](UE58LevelSceneIntegration.md)
without reopening its completed gates. Preserve [incremental streaming work](../../../Runtime/World/LevelSystem.md#incremental-streaming-work),
[source demand and admission](../../../Runtime/World/LevelSystem.md#world-partition-streaming-sources)
and [actor reference grouping](../../../Runtime/World/LevelSystem.md#world-partition-actor-references).
The Level System document tracks the implemented object graph.

## Goal

Let a World load its spatial catalog without loading cell payloads. A cell
survives withdrawal, can be queried while unloaded and can stream a fresh
Level on renewed demand. Ordinary placements work independently of partition
configuration. Keep one execution state machine and one owner of cell demand.

Replace the mixed graph in one migration. Remove the old class, mixed-array
API, saved layout and dependent tests. Regenerate affected assets and Cook
outputs. Do not add aliases, dual readers, fallback scans or compatibility
writers. Renderer visibility keys, nested map support and the grid algorithm
are outside this redesign.

## Reference and selected model

Checked against local UE 5.8.2 (CL 56702186). Paths below are relative to
`Engine/Source/Runtime/Engine`.

| UE source | Decision for Durin |
| --- | --- |
| `Private/WorldPartition/HLOD/HLODRuntimeSubsystem.cpp`, `Private/WorldPartition/WorldPartitionRuntimeCellData.cpp` | UE uses cell GUIDs for HLOD associations and hierarchy for priority. Durin has neither consumer today. Keep the current map layout during isolation testing. Test grouping through streamed content and bounds. |
| `Private/WorldPartition/WorldPartitionSubsystem.cpp`, `Private/WorldPartition/WorldPartitionStreamingPolicy.cpp` | UE counts pending loads and shares the remaining allowance across activation and preload. Preserve Durin's admission limits without assuming a completion frame. |
| `Public/WorldPartition/RuntimeHashSet/WorldPartitionRuntimeHashSet.h`, `RuntimeStreamingData` | Store generated cells in Runtime Hash. Build the spatial index from its own catalog. |
| `Public/WorldPartition/WorldPartitionRuntimeLevelStreamingCell.h`, `LevelStreaming` | A cell holds a reflected strong reference to a separate streaming object. |
| `Private/WorldPartition/WorldPartitionRuntimeLevelStreamingCell.cpp`, `PrepareCellForCook`, `GetOrCreateLevelStreaming`, `GetCurrentState` | Precreate ordinary cooked streamers, bind to the owning World and derive actual state from the streamer. UE permits lazy editor creation. Durin keeps eager PIE snapshots for unsaved content and isolated reloads. |
| `Private/WorldPartition/WorldPartitionLevelStreamingDynamic.cpp`, `Load`, `Activate`, `Deactivate`, `Unload` | Separate World participation from cell lifetime. Hidden residency survives deactivation. |
| `Private/World.cpp`, `UWorld::Serialize`, `UWorld::UpdateLevelStreaming` | UE explicitly filters saved streaming entries. Durin separates typed authored placements from transient execution membership and lets World advance both kinds of streamers. |

### Ownership and identity

The following edges are reflected strong references. Brackets indicate a
collection. Outer and execution membership are specified separately.

```text
DWorld
  LevelPlacements[] -> DLevelPlacement : DLevelStreaming
  WorldPartition -> DWorldPartition
    RuntimeHash -> DWorldPartitionRuntimeHash
      RuntimeCells[] -> DWorldPartitionRuntimeCell : DObject
        LevelStreaming -> DWorldPartitionLevelStreaming : DLevelStreaming
```

- Runtime Hash is the Outer of its cells. Both streaming types have the host
  World as Outer. Use distinct object names within that World. Validate the
  cell-to-streamer reference across these Outer branches after duplication
  and package load. Outer alone does not provide GC reachability.
- A cell owns its generated `CellId`, bounds and hierarchy level. Identify it
  within its hash using the deterministic generation key including hierarchy.
  Keep `InstanceId` on authored placements, unique within the placement list.
  Equal values across these domains are valid. Actor GUIDs and renderer Level
  object keys retain their existing purposes.
- Publish a complete catalog after validation. Rebuild or discard the derived
  index when replacing the catalog, including equal-size replacements. Query
  cells directly. No World array offset identifies a cell.
- Keep `WorldAsset`, `SetWorldAsset`, cancellation, residency, instancing and
  actual transition state in `DLevelStreaming`. Only the WP subclass handles
  PIE snapshot resolution, generated source binding, full visibility and
  cell-specific collection requests. Keep editor placement transactions on
  the authored path. Remove concrete cell casts from the base.
- Store each source path once on the streamer. Derive cell state from it.
  Add a weak back-reference only if a concrete callback requires one. Use
  one concrete runtime cell type until another content implementation exists.

### Demand and execution

Streaming Policy merges sources, sets each cell's target and orders eligible
work. Keep the target once on the WP streamer with Policy as its sole writer.
World advances ordinary placements and participating WP streamers through
the same state machine. Policy supplies ordered work and start permissions
to that pass. It never advances ordinary placements or runs a second pass
over the same transitions.

Use one transient World work set for participating WP streamers. Register on
demand, retain hidden residents and continue tracking cancellation, removal
and pending cleanup after the last source disappears. Retire membership when
no demand or outstanding work remains. Reuse the cell and streamer on reload.
Do not scan every generated cell each frame or persist this work set.

Preserve outstanding load accounting per pass, activation starts per tick,
priority on renewed demand and World time budgets. Ordinary placements use
no WP quota. World shutdown must drain or cancel work before releasing the
catalog, including failed loads and callbacks during teardown.

## Object graphs and persistence

### Authored map and PIE

```text
Editor .dmap -> World -> PersistentLevel -> authored actors
                     -> LevelPlacements[]
                     -> WorldPartition -> RuntimeHash settings

Play World -> PersistentLevel -> copied resident actors
           -> copied LevelPlacements[]
           -> copied WorldPartition -> RuntimeHash -> generated cells
              each cell -> WP streamer -> PlayCellSource -> snapshot actors
                                       -> InstanceWorld -> live actors when loaded
```

Save only authored data in the editor map. Run the same grouping and cell
description logic for PIE and Cook. Keep hard-reference groups intact and
reject incompatible spatial and resident references. Filter streamed roots
from the persistent PIE copy. Build the catalog on the private Play World
and duplicate each group with one identity map. Publish only after validation.
The transient snapshot captures unsaved changes without retaining editor
actors. Each load duplicates that snapshot into a fresh instance. A failed
PIE build must leave the source and published Worlds untouched.

### Cook and runtime load

```text
Cooked .dmap -> World -> PersistentLevel -> resident actors
                      -> LevelPlacements[]
                      -> WorldPartition -> RuntimeHash -> RuntimeCells[]
                         each cell -> WP streamer --soft WorldAsset--> generated .dasset

Generated .dasset (CookGenerated) -> DWorld -> PersistentLevel -> cell actor group
```

Prepare each streamer's soft path from the generated export before capturing
the parent map. Scope generated data to the cooking hash and filter streamed
actors during capture. Leave authored placements untouched. Restore the source
graph and invalidate temporary indexes on success, cancellation and failure.
Keep generated packages out of travel destinations and preserve the
[Cook package rules](../../../Runtime/Assets/Build/Cooking.md).

On cold load, resolve reflected cell and streamer references within the map,
validate their owning World and rebuild the index. Resolve the payload only
on demand. Reject missing or foreign streamers and malformed generated paths.
Enforce the existing nested streaming restriction for partitioned sources
even with zero direct placements. Plain generated payload Worlds remain valid.

Never persist PIE snapshots, live instances, requests, residency, targets,
transition state, Policy, work sets or spatial indexes. Keep ordered actor
GUIDs in generation and Cook fingerprint inputs. Remove the saved `ActorIds`
array after migrating diagnostic and test consumers. Invalidate the parent
Cook cache for the new graph and track payload changes independently.

## Implementation Stages

Stages 1–3 describe one migration. Stage 1 switches producers, consumers and
serialization together. Stages 2 and 3 finish scheduling and persistence
verification on that graph. Each stage must leave working paths with no
temporary legacy graph.

### Stage 1: Separate runtime cells from level streaming

- [x] Trace shared API consumers across Engine and Sandbox source and tests.
  Introduce the typed placement list, hash-owned cells and WP streamer.
  Migrate generation, PIE, Cook, graph validation, startup, debug views,
  spatial queries and execution entry points together.
- [x] Remove the mixed array, `Direct`, `EntryCount`, World offsets, global
  ID collision check and cell inheritance. Switch the parent Cook cache key
  with the saved graph so stale entries cannot bypass the migration.
  Verify independent IDs, hierarchy distinctions, equal-size regeneration
  and direct placements appended without disturbing spatial queries.
- [x] Demonstrate direct-only, partition-only and mixed Worlds can start,
  stream and shut down. Remove the empty-placement early return for WP.
  Ensure nested maps still fail and ordinary cell payloads still load.

### Stage 2: Unify World streaming progression

- [x] On the Stage 1 graph, move admission into the World update pass with
  Policy supplying priority and start permissions. Replace persistent Policy
  tracking with the World work set. Verify each admitted transition has one
  execution owner.
- [x] Exercise preload, activation, withdrawal, renewed priority, cancellation
  with shared requests and shutdown during loading or partial removal.
  Verify hidden residency and release after unloading under GC.
- [x] Prove ordinary streaming remains independent of WP limits. Use observable
  events and explicit work checkpoints for intermediate states. Avoid tiny
  time budgets, fixed completion order and exact frame counts.

### Stage 3: Verify PIE and cooked graph isolation

- [x] Verify grouping and attachment remapping on streamed PIE instances
  independently of snapshot construction, catalog order and preview tessellation.
- [x] On the Stage 2 execution path, verify unsaved edits, grouped reference
  remapping, independent play sessions and fresh reloads. Reject editor or
  host actor leaks and verify failed generation cannot publish partial data.
- [x] Round-trip authored and cooked maps. Inspect saved references and Outer
  bindings, force GC before demand and verify payloads stay unloaded until
  requested. Check malformed graphs and Cook rollback after partial cell
  generation and during parent capture, including cancellation.
- [x] Verify cold Cook, warm reuse, invalidation of old parent graph outputs,
  changed cell content and generated package registry flags. Exercise cooked
  loading without editor-only objects or PIE fallback.

### Stage 4: Close migration and document contracts

- [x] After Stages 1–3, audit Engine and Sandbox for legacy symbols, fallback
  readers, duplicate state and tests tied to the mixed graph. Replace structural
  assumptions with coverage of ownership, isolation and observable behavior.
- [x] Update Level System and Cooking contracts, record tested revisions,
  presets, target results and remaining gaps here, then close only passed gates.

## Validation

Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
workflows. Select affected consumers from the workspace audit. Use editor
`WorldTests` for progression, `EditorHostToolTests` for placement and PIE,
`AssetPackageTests` for Cook and serialization, and
`WorldPartitionLifecycleQualificationTests` for large catalog retirement.
Include a non-editor game consumer loading the cooked fixture to catch
editor-only dependencies. Reuse passing results for unchanged inputs.
Record any unavailable coverage before claiming acceptance.
