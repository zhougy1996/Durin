# World Partition HLOD Plan

Summary: Evaluate one opt-in layer of instanced distant scenery for streamed static meshes when a representative map needs it.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Deferred and unscheduled. This plan records a candidate implementation, with
no runtime changes or preparatory infrastructure due now. Start Stage 0 when
a real map loses important distant landmarks at its normal streaming range
or keeping those landmarks loaded exceeds a measured budget. No such
measurement is recorded here. Stop after Stage 0 if ordinary streaming and
mesh LOD meet the target.

## Goal

Keep selected static scenery visible beyond the gameplay streaming range
without keeping its source actors, collision and gameplay active. Compare
against both today's range and a larger range that shows the same scenery.
The first version targets repeated meshes on one cooked map. It may save
actor and registration work while retaining mesh and texture memory.

## Evidence and missing pieces

Reviewed Durin at `62b27fc999` and local UE 5.8 source. UE paths below are
relative to its Engine directory. `WP` denotes
`Source/Runtime/Engine/Private/WorldPartition` and `Plugin` denotes
`Plugins/Editor/WorldPartitionHLODUtilities/Source/Private/WorldPartition/HLOD`.

| UE reference | Durin baseline and remaining work |
| --- | --- |
| `Source/Runtime/Engine/Public/WorldPartition/HLOD/HLODLayer.h` | UE separates proxy range, grid and parent layer. Durin's Runtime Hash queries one main grid. Add one optional farther range for proxies. The [grid hierarchy](../Runtime/World/LevelSystem.md#hierarchical-grid-placement) describes placement size, not a proxy chain. |
| `Source/Editor/UnrealEd/Private/WorldPartition/WorldPartitionHLODsBuilder.cpp`, `Plugin/Builders/HLODBuilderInstancing.cpp` | UE separates selection and building, with instancing as one builder. Durin has spatial groups and `DInstancedStaticMeshComponent`. It lacks eligibility rules and an offline conversion from selected geometry to proxy content. |
| `Plugin/Utilities/WorldPartitionHLODUtilities.cpp`, `WP/RuntimeHashSet/WorldPartitionRuntimeHashSetStreamingGeneration.cpp` | UE records source-cell associations. Durin already has hash-local CellId and [generated package reuse](../Runtime/Assets/Build/Cooking.md#dependency-discovery-and-reuse). It needs a separately loadable proxy output and a way to find it from its source cell. |
| `WP/HLOD/HLODRuntimeSubsystem.cpp` (`OnCellShown`, `OnCellHidden`, `CanMakeInvisible`) | UE coordinates visibility and can wait for warmup. Durin has [level visibility publication](../Runtime/World/LevelSystem.md#incremental-streaming-work) and [streaming admission](../Runtime/World/LevelSystem.md#world-partition-streaming-sources), but no arbitration between two representations. |

## First implementation

- Keep the feature off by default. World Partition owns source selection,
  grouping and demand. Use one optional proxy per eligible source cell so
  partial coverage across several source cells needs no new masking system.
  Keep CellId scoped to the owning hash. Regenerate associations with the
  map. No cross-rename identity requirement.
- Cook builds visual-only instances for explicitly selected, stationary
  static meshes with compatible materials and rendering settings. Preserve
  world placement. Exclude unsupported content with a useful diagnostic.
  Leave source actors and hard-reference groups intact. Proxies contribute
  no gameplay, collision or source-actor references.
- Reuse Cook's generated package machinery with a distinct package path
  and soft reference for proxy content. Keep independent demand and reuse the World
  streaming lifecycle. Do not duplicate source state or introduce a second
  scheduler. Renderer consumes ordinary [instance and visibility updates](../Runtime/Rendering/Scene/StaticMeshBatchPublication.md#capture-and-update-rules).
- Defer mesh merging, simplification, material baking, nested layers,
  custom builders, dedicated editor tooling and live PIE generation.
  Existing [dynamic instancing](../Runtime/Rendering/Scene/GPUScene.md#cpu-dynamic-instancing)
  may already reduce draw submissions. Avoid promising fewer draws or lower
  GPU memory before profiling.

## Implementation Stages

### Stage 0: Establish the need and test the cheapest proxy

- [ ] Choose a representative sightline, camera route, hardware and target
  budget. Record missing scenery, resident actors, streaming cost, frame
  time and memory at both baseline ranges.
- [ ] Mock up the same distant scenery with existing instanced components.
  Check transforms, materials, shadows and the cost of retaining source
  assets. Include transition overlap in the estimate.
- [ ] Proceed only if this preserves the required view within the agreed
  budget where a simpler baseline falls short. Otherwise record the result
  and defer. If geometry or texture cost dominates, reconsider the proxy
  technique before committing to a builder.

### Stage 1: Produce one optional cooked proxy

- [ ] After Stage 0, select eligible geometry during existing partition
  generation. Build the proxy with the existing mesh and instance path.
  Publish through Cook without modifying the authored map. Check map cache
  compatibility if the serialized graph changes.
- [ ] On a small mixed fixture, show that the proxy can load without its
  source payload, and that unsupported actors remain available up close.
  Verify a relevant edit updates the proxy, removing eligibility drops stale
  output and an unchanged Cook can reuse valid content.

### Stage 2: Stream and switch representations

- [ ] After Stage 1, use indexed spatial queries for the farther range.
  Preserve explicit source intent, preload-only behavior and near-detail
  priority. Exercise overlapping sources and movement in both directions.
- [ ] Prefer visible detail. Keep a ready proxy available while detail is
  joining. On withdrawal, account for primitive visibility ending **before**
  `OnLevelHidden` during incremental removal. Base the handoff on actual
  visibility, not the requested target. Do not pin gameplay for a missing
  proxy. Cold resources may appear late.
- [ ] Show that ready representations do not remain double-drawn or leave
  a gap through incremental removal. Check shadows, rapid reversal, proxy
  load failure and eventual release when all sources leave. Keep the
  existing behavior for maps without proxies.

### Stage 3: Decide whether to ship

- [ ] Repeat the Stage 0 route in a non-editor game with cooked content.
  Compare visual coverage, streaming cost, frame time and memory against
  both baselines. Record the decision and remaining limitations before
  expanding beyond the pilot map.
- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
  workflows. Extend existing Cook, World and rendering tests only for new
  observable risks. Avoid exact frame counts, internal ordering and batch
  counts. Document the shipped behavior in the owning contracts.
