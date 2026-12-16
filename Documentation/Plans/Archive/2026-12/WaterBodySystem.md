# Water Body System Plan

Summary: Replace the finite Water Surface with typed ocean, lake, and river bodies, shared world queries, and zone-managed rendering.

Last reviewed: 2026-12-11

Status: Archived
Completed: 2026-12-11

## Current Status

This plan supersedes the Ocean Surface Plan. Stages 0 and 1 delivered the [CPU water body contract](../../../Runtime/World/WaterSurfaces.md) and retired the old rectangle actor and component, grid builder, default wave preset, Sandbox demo, Python examples, and standalone Surface fixture. The world travel and Launch tests dropped their dependencies on the old demo. The renderer's procedural Vulkan tests remain available for independent rendering coverage.

Stage 3 replaces the previous material packages with `WaterZoneSurface` and `WaterZoneGerstner` for the [Single Layer Water shading path](../../../Runtime/Rendering/Pipeline/GBuffer.md#single-layer-water). The Sandbox level references `CoastalSwell` on the ocean and `LakeRipples` on the lake. The higher-priority river slopes through the coastline and owns its overlap with the ocean.

Win64 Debug DurinEditor on `eb452f559` with Stages 0 and 1 applied passed `WorldTests` case `FWaterBodyWorldTests.QueriesOceanLakeAndRiverWithoutRendering`. The fixed-time sample covers an ocean exclusion and a point 1 km from the origin, lake and river priority and tie resolution, sloping river flow, body removal, and wave invariance under ocean footprint edits.

The same inputs passed `FWorldTests.TravelBetweenCheckedInSingleLevelWorldMaps`, all four cases in `WaterSurfaceRenderingVulkanTests`, and the `Water` target build in Win64 Debug DurinGame. Cooked gameplay coverage is part of the new demo gate.

Stage 2 passed on `689c2bd91` with the zone implementation applied in Win64 Debug DurinEditor on an NVIDIA GeForce GTX 1060 6GB with Vulkan 1.4.312. `WaterZoneVulkanTests` captured the actual water depth at 0.75 seconds with a zone centered at world XY (100000, -200000). The maximum measured CPU/GPU height difference rounded to 0.008 mm against the 1 mm limit. The initial fine and coarse meshes had 3,228 and 2,048 triangles. The mixed view selected four fine and seven coarse tile/body draws and sampled the animated ocean over a mixed-detail edge. Reversing the relative registration order preserved river mouth ownership. Over-budget coverage and zone destruction left the CPU queries available. The final inputs also passed the headless water query case, four Single Layer Water Vulkan regressions, the targeted Water material graph Cook regression, and the Win64 Debug DurinGame `Water` build.

Stage 3 validation on `0a1aa56fb` with the Stage 3 changes used Win64 Debug DurinEditor and DurinGame on an NVIDIA GeForce GTX 1060 6GB with Vulkan 1.4.312. The saved level reopened with all 18 actors and matched a fresh script run at ocean, lake, upstream, and river-mouth samples at 0.75 s and 2.5 s. The Cook dependency explanation resolved the zone material through the level's serialized `WaterMaterial` soft reference. The two wave spectra were retained by their water bodies. The standalone Game committed the demo map and ran 24 ready ticks using the Cook output. The Game Vulkan gate checked both water passes, read back water's color contribution at all four sample points, verified the river's priority at the mouth, and exercised water queries after zone removal.

Cook the Sandbox demo with the Win64 Debug Sandbox Game receipt and the explicit roots `/Game/Levels/WaterBodiesDemo` and `/Engine/Materials/DefaultMaterial`. Set `DURIN_WATER_DEMO_COOK_DIR` to that output and run `DevTool.bat test CookedWaterBodiesDemoVulkanTests --mode qualification --preset Win64-Debug-DurinGame`. For the standalone smoke, temporarily select the demo as Sandbox's `Game.DefaultLevel` and run the Game preset with `--cook-root=<absolute-cook-directory> --exit-after-ticks=24 --startup-diagnostics`.

After the superseded assets were removed, a non-incremental Cook published all 15 selected packages with zero failures. The same Game Vulkan gate passed on that output. The focused Editor regressions passed for the material-function Cook and round trip, graph persistence, shader reload, thumbnail capture, Water Zone Vulkan, and headless water queries. The Water Zone regression measured a maximum height difference of 0.008 mm.

## Goal

Author an ocean, a lake, and a sloping river in one Sandbox level. Gameplay samples water in world space with or without a render scene. A Water Zone renders the three bodies with shared tile selection and LOD, continuous edges, and deterministic ownership where a river meets another body. Save, reopen, and Cook the level with newly authored water assets. Initial rendering targets above-water Win64 Vulkan deferred views.

## Selected Design

- **Water bodies.** Add separate Ocean, Lake, and River actor types backed by a common non-mesh Water Body component contract. A body describes coverage, the base surface, material selection, and optional waves or flow. The ocean uses a level surface with an authored extent and shoreline exclusions. The lake uses a closed boundary and constant elevation. The river uses an open spline with width, elevation, and downstream speed along it. Each shape provides its own coverage and base-surface evaluation.
- **World queries.** A world Water Subsystem registers bodies and exposes a world-position query. Body sampling exposes a base and displaced surface position and normal, plus a flow vector and physical depth when available. Coverage and overlap resolution operate on body data even when a zone is absent, inactive, or changing render LOD. Start with explicit body priorities and a stable tie break. Use the same ownership rule for rendering and gameplay where bodies meet at the same surface. Keep signed immersion, physical bottom depth, and the renderer's background depth distinct.
- **Water motion.** Use optional world-anchored Gerstner displacement for level bodies. Keep wavelength and amplitude in world units. A river gets its base height and current from its spline and can render fine surface detail from the flow field. CPU queries and GPU displacement consume the same wave parameters and world water time snapshot. Keep the analytic inversion of horizontal wave displacement where used. Select a precision-preserving world coordinate representation and test it separately from mesh seams.
- **Water zones.** One zone owns render coverage, tile generation, LOD, and GPU publication for the bodies it renders. Clip the shared world lattice to polygon edges and river planes and apply the same body order as queries. Publish two per-view static mesh LODs, with 2:1 interior density and a shared fine lattice on each tile edge. Body edits invalidate coverage. Resolve each tile's wave lanes from a shared CPU record per body and publish them through the existing primitive and instance bindings. Both depth and shading use `WaterZoneSurface` and its `WaterZoneGerstner` function. Consider a GPU body-indexed buffer when qualifying larger zones and measuring duplicated uploads.
- **Reference boundary.** Follow UE 5.8's separation of `UWaterBodyComponent`, `UWaterSubsystem`, `AWaterZone` and `UWaterMeshComponent`. Use the source contracts in `WaterBodyComponent.cpp`, `WaterMeshComponent.cpp`, `WaterViewExtension.cpp` and `GerstnerWaveFunctions.ush` as reference. Scope the first implementation to one zone, level bodies and sloping rivers. Terrain carving, underwater rendering, buoyancy, and world streaming are follow-up work.

## Implementation Stages

### Stage 0: Freeze water body and rendering contracts

- [x] Inventory old surface types, Python examples, shipped levels, assets, Cook roots, and native fixtures across the workspace. Assign each consumer a replacement or removal in the cutover. Preserve the existing wave, query and rendering evidence that informs replacement tests.
- [x] Record the CPU coverage, body priority, world phase and query time rules. Use inclusive polygon edges, dry ocean exclusion edges, and highest priority with a lexical object-path tie break. Sample the river along a piecewise-linear spline in XY. Treat the world clock as one explicit sample time per query.
- [x] Accept when the three CPU shape contracts and cutover inventory are recorded. Identify the affected Editor, Game, and project targets through the [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md) workflows. Resolve GPU binding and qualify tile ownership in Stage 2.

### Stage 1: Implement the body registry and world queries

- [x] Add the typed body data and world registry. Implement ocean and lake coverage, exclusion handling, river spline cross-sections, base-surface sampling, and deterministic query selection. Add optional Gerstner sampling for level bodies and flow queries for rivers.
- [x] Verify registration, removal and edits, dry points and holes, sloping river height and flow, stable overlap results, and finite world-anchored wave samples. Run these checks with no render scene or Water Zone. Confirm the same world point keeps its wave phase under horizontal footprint edits at fixed time.
- [x] Accept when all three body types can be queried independently of render resources and editor state.

### Stage 2: Render registered bodies through a shared Water Zone

- [x] Use double-precision phase at the zone origin, Float32 zone-relative XY and the renderer's material seconds across water depth and shading. Both query and material use four Gerstner inverse steps. Validate the fixed-time ocean, lake, and river fixture at a large XY offset, with a 1 mm height tolerance.
- [x] Clip body coverage into the shared zone lattice and publish coherent per-body wave lanes through the existing draw binding. Use the same geometry and clock for water depth and shading. Retain the fine lattice at mixed LOD edges and corners. Apply the query's body ordering when overlapping coverage is clipped.
- [x] Compare CPU sample heights against Vulkan depth for shared edges and fixed world points before and after tile LOD changes. Check large-coordinate phase, sloping river rendering, and alternating registration order at a river mouth. Record tile and triangle counts from near and far viewpoints and verify that gameplay samples survive zone removal or render budget rejection.
- [x] Accept when one zone renders the three body types, the ocean reduces distant mesh density, the seams remain continuous, and render ownership matches the query at the authored junctions.

### Stage 3: Replace the retained water assets and deliver the new demo

- [x] Author the new materials and wave assets, `CreateWaterBodiesDemo.py`, and `WaterBodiesDemo.dasset` with a lake, a section of coast, and a sloping river meeting one of the larger bodies. Include near-bank and overhead cameras. Migrate the Water Zone default material, material graph bindings, and test fixtures off `DefaultWater` and `GerstnerWaves`. Update Cook roots and the owning runtime documentation, then remove the superseded assets.
- [x] Regenerate and reopen the saved Sandbox demo, run focused CPU and Vulkan coverage, and Cook and run the new level in Game. The Game gate verifies body and zone registration, asset reachability, and binding of cooked depth and shading draws. Record the tested revisions, results, and repro settings in this plan.
- [x] Accept when the demo uses only the replacement water body system, the regenerated and saved levels produce equivalent results, and the cooked level renders and answers gameplay queries across all three body types.
