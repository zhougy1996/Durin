# Ocean Surface Plan

Summary: Add an Ocean Actor with distance-based mesh tiles and stitched LOD edges using the existing Gerstner waves and Single Layer Water material.

Last reviewed: 2026-12-10

Status: Active
Completed:

## Current Status

Implementation starts at Stage 0. Durin has a finite rectangular Water Surface Actor with a single grid, a reusable Water Waves asset, CPU surface sampling, and an above-water Win64 Vulkan deferred path. The current material evaluates waves from undisplaced component-local XY. [Finite Water Surfaces](../Runtime/World/WaterSurfaces.md) and [Single Layer Water](../Runtime/Rendering/Pipeline/GBuffer.md#single-layer-water) describe the reuse contracts.

## Goal

Place one Ocean Actor in Sandbox and move the camera from the shoreline out over the ocean. Nearby waves remain detailed, distant geometry is coarser, and the surface stays continuous across tile boundaries and LOD changes. Ship a saved demo level and a script that can recreate it.

The first release covers above-water views of a finite, horizontal ocean. Follow-up scopes include an infinite horizon mesh, spline shorelines and terrain carving, water-body merging, underwater rendering, and buoyancy gameplay.

## Selected Design

- Add `AOceanActor` in the Water plugin. It owns a tiled surface component with an authored footprint, sea level, Wave Source, and mesh LOD settings. Use a finite rectangle initially and keep the existing finite Water Surface Actor and its saved settings compatible. Store authored settings and asset references in the level. Component-owned render resources represent the tiles at runtime.
- Use a fixed lattice in ocean-local XY with power-of-two tile subdivisions. Select density by distance to the view, with bounded neighbor LOD differences of one level. Keep tile positions and the wave origin stable as the camera moves. Reuse regular-grid resources and index patterns across compatible tiles. Compute conservative bounds from the existing wave displacement envelope for culling.
- Feed the existing Gerstner material function with undisplaced ocean-local XY for every tile. Use the existing Wave Source, parameter packing, material clock, and Single Layer Water draw path. Evaluate CPU height and normals from the same ocean-local origin and clock, with footprint checks independent of render tile selection. Use the existing wave evaluator and displaced-XY inversion where applicable.
- Stitch a fine edge to a coarse edge by referencing only the shared edge samples in the fine tile's edge triangles. Apply the same rule to the two-edge corner cases. Resolve adjacent tile states together so both sides use compatible edges during an LOD change. This carries the same displaced boundary through water depth and shading.

## Implementation Stages

### Stage 0: Prove a shared wave surface across two tiles

- [ ] Render two equal-density adjacent tiles with `DefaultWater` and a shared Wave Source. Check that the generated mesh can carry ocean-local wave coordinates while each tile keeps appropriate local bounds. Compare shared-edge positions and normals at fixed times with the CPU evaluator.
- [ ] Confirm where the current render path can select per-view LOD and publish compatible water depth and shading draws. Record the supported view scope, chosen integration hook, demo footprint, tile spacing and CPU/GPU comparison tolerances. Base the near spacing on the shortest active wave and record the far LOD trade-off.
- [ ] Accept when the two tiles produce a continuous animated surface with the existing material and the proof identifies how render LOD will be selected without changing the wave domain.

### Stage 1: Add the Ocean Actor and tiled surface

Depends on Stage 0.

- [ ] Expose the actor in the editor and implement validated settings, asset resolution, mesh resource lifetime and surface queries. Regenerate resources on relevant settings or Wave Source changes. Save and reopen the actor with the same authored settings and asset references.
- [ ] Render a rectangular set of equal-density tiles and use displacement-aware culling. Check CPU queries on either side of a tile boundary and outside the footprint. Exercise resource replacement and removal with the actor registered.
- [ ] Accept when one actor renders and queries a continuous multi-tile surface after level reload and the existing finite water scene still behaves as before.

### Stage 2: Select mesh LOD and stitch tile boundaries

Depends on Stage 1.

- [ ] Select coarse and fine densities by view distance. Apply hysteresis or stable transition thresholds for small camera motion. Limit adjacent density differences to 2:1, and publish each tile's density and edge pattern together.
- [ ] Implement and verify stitched index patterns for each edge orientation and adjacent edge combinations. Cover shared displaced boundary segments, corner topology, triangle winding and valid indices. Verify culling near the viewport edge with displaced waves.
- [ ] Accept when fixed-time Vulkan captures show continuous coverage in the water depth and final color for equal-density edges, 2:1 edges, and stitched corners. Move the camera across LOD thresholds with waves animated and check for cracks and repeated switching. Record selected tile and triangle counts at near and far viewpoints to show that distant tiles use fewer triangles.

### Stage 3: Deliver the Ocean Demo and qualify the first release

Depends on Stage 2.

- [ ] Add `Engine/Content/Scripts/Examples/CreateOceanDemo.py` and save `Sandbox/Content/Levels/OceanDemo.dasset`. Follow the existing [water demo authoring workflow](../../Engine/Tests/Fixtures/WaterSurface/README.md). Generate the scene in an empty writable Level with Water enabled. Include a shoreline or pier, references near a tile edge and a four-tile corner, and near and high overview cameras. Size the footprint to show multiple LOD bands from the overview.
- [ ] Run the script in a fresh writable level, save and reopen the Sandbox demo, then traverse the view positions in a Win64 Vulkan Editor session. Run focused tile topology and surface-query coverage, the existing affected finite-water Vulkan coverage, and a bounded cooked Game run of the demo to verify actor registration and material and Wave Source availability. Select targets through [Build and Run](../Agents/BuildAndRun.md) and [Testing](../Agents/Testing.md).
- [ ] Accept when the saved and regenerated demos show the same authored setup, the camera traversal demonstrates a continuous wave surface at mixed LODs, and the cooked level resolves and renders the ocean. Record the tested revision, settings, test selections and captures, and move lasting usage guidance to the water surface documentation.
