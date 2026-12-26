# UE 5.8 PSO Precache Owner Registry Removal Plan

Summary: Remove persistent component registration and global PSO wakeups while preserving one completion per waiting component set.

Last reviewed: 2026-12-26

Status: Archived
Completed: 2026-12-26

## Current Status

Implementation based on Durin `56ef7be40` and local UE 5.8.2 CL 56702186.
This plan supersedes the global refresh and live policy guarantees in the
[optimization plan](UE58PSOPrecacheOptimizationOnly.md).

Engine, plugin and Sandbox call sites were checked. Normal views and
standalone scenes use World end-of-frame updates. World ticks reach the
same boundary through sky lighting even when paused. Preview setup and
thumbnail capture flush the World before inspecting scene membership.
No Engine or Launch tick needs a separate PSO pump.

Host policy follows the initial Engine world type. Tests select a host
at setup. Only registered delayed components subscribe to pending work.
Each drain takes a private batch under the manager lock. A nested drain
cannot see that batch. Delivery checks the component's own render world,
including when another world triggered the drain.

## Validation

Tested `56ef7be40` plus this change on Windows MSVC Debug.

- `Win64-Debug-DurinEditor` passed all 19 selected native targets, including
  the six Stage 5 targets and material, mesh, import, Water, thumbnail,
  editor workflow and launch consumers. `MeshPSOPrecacheVulkanTests` passed
  again with the additional unregistered PostLoad check.
- ManualRetry retired a held request during collection. A second world
  delivered the wait. The published primitive retained its scene membership,
  the unregistered component kept its retired ID and neither recollected.
  HitProxy changes also preserved IDs. Shader reload used the existing
  Renderer recovery suite. Nested delivery during proxy creation was
  reviewed structurally without a dedicated injection hook.
- `Win64-Debug-DurinGame` passed `MaterialGamePreparationTests`. Both
  presets built `Launch`. `VolumetricCloudVulkanTests`,
  `MeshPSOPrecacheVulkanQualificationTests` and `MaterialCookGameDrawTests`
  received compile coverage only. No GPU qualification or cooked replay ran.
- Changed documents, the plan catalog including archives and Git whitespace
  checks passed. Historical link warnings remain outside this change.

## Goal

Component registration and structural edits drive warming. Renderer cache
invalidation retires requests and releases references. Published proxies
stay visible. A later draw may pay a cold compilation cost. Only components
waiting for outstanding Required work need a completion notification.
Do not replace the registry with an object scan or another owner list.

UE references under `Runtime/Engine` include `Public/PSOPrecacheComponent.h:130`
(weak completion task), `Private/LevelTick.cpp:919` (World handoff),
`Private/Components/ActorComponent.cpp:403` (recreation triggers warming)
and `Private/PSOPrecache.cpp:18` (read-only component policy).

## Implementation Stages

### Stage 0: Verify completion and publication boundaries

- [x] Trace Engine, plugin and Sandbox callers. Identify the GT delivery
  points for normal, paused, standalone and thumbnail worlds. Record any
  additional dependency before changing the design.

| Obstacle | Resolution |
| --- | --- |
| Durin RHI observations lack UE GraphEvent prerequisites. | Keep transient `Waiters`, `Remaining` and `Completed`. Verify retirement signals the last dependency exactly once. |
| `RecreateRenderState` resets IDs and can restart a retired wait. | Resume a withheld proxy through `CreateRenderState` with its current set. Let an already queued structural update own replacement. |
| A completion can outlive unregister or replacement, even after queue extraction. | Resolve weak keys on GT and recheck registration, proxy absence and current pending work before publication. |

### Stage 1: A — Remove persistent component registration

- [x] After Stage 0, migrate A–C together. Delete `GPrecacheComponentOwners`,
  `UntrackPSOPrecache` and all insertion, copying and cleanup paths.
  Empty, settled and AlwaysCreate sets leave no manager subscription.

### Stage 2: B — Decouple renderer invalidation from proxy recreation

- [x] Delete `RefreshOwners` and the global dirty pass. Preserve versioned
  retirement, cached reference accounting, shared compilation, priority
  promotion and Renderer draw-cache invalidation. Exercise ManualRetry,
  shader reload and HitProxy-only changes separately. Verify no blanket
  proxy recreation or recollection, including for unregistered PostLoad
  objects. A genuine binding change still updates affected primitives.

### Stage 3: C — Scope policy to the host and test setup

- [x] Keep Automatic host defaults. Restrict overrides to fixture setup
  and teardown. Remove live policy broadcasts and historical ID clearing.
  Run enabled and disabled cases independently, including material fallback,
  recovery and first scene demand.

### Stage 4: D — Dispatch only completed waits

- [x] After A–C, exchange the manager's completed keys under lock and
  dispatch outside it. Remove `GPendingPrecacheComponents`, the refresh
  return flag, physics-world filtering and cross-world requeueing.
  Consolidate tick and preview callers around one GT drain. Remove the
  global processing guard once reentrant delivery is covered.
- [x] Verify duplicate IDs, shared peers, partial failure, invalidation
  during a wait, replacement before delivery, unregister, shutdown and
  two worlds. No idle polling of components or repeated completion.

### Stage 5: E — Replace registry contracts and validate

- [x] Remove `GetPendingPSOPrecacheComponentCount` and dormant wake assertions.
  Check proxy publication, collection counts and actual drawing. Update
  [load preparation](../../../Runtime/Rendering/Pipeline/LoadPreparation.md) and
  [test guidance](../../../Development/Build/NativeTestAuthoring.md).
- [x] Follow the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Cover RendererSceneContractTests, MeshPSOPrecacheVulkanTests,
  RendererResourceReloadVulkanTests, StaticMeshRenderPreparationVulkanTests,
  WorldTests and ThumbnailVulkanTests plus affected consumers. Record tested
  revision, presets, results and gaps here. Validate changed documents and
  the plan catalog including archives.
