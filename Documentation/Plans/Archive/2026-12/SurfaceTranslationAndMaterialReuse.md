# Surface Translation and Material Reuse Plan

Summary: Translate source surfaces, reuse compatible material parents and place shared meshes with component overrides.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P6 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md) passed Stage 1 on Win64 Release DurinEditor.

## Goal

Keep format interpretation in AssetForgeBuiltins, material expressions in
the shared recipes and component assignment in the placement transaction.
Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md).

## Implementation Stages

### Stage 0: Translate surfaces and bind instance materials

- [x] Translate FBX inputs and an explicit Bistro preset through shared scene
  planning. Verify FBX and glTF preview, publication and source-free reload.
- [x] Share a parameterized parent through ordinary output dependencies.
  Diagnose unmapped inputs and reject empty explicit matches.
- [x] Retain node slot bindings for combined expansion and split placement.
  Verify shared geometry, component overrides and undo. Build all editor
  modules for the placement interface change.

### Stage 1: Unify surface sampling and instance bindings

- [x] Share alpha sampling and translate independent maps without baking channels or emission.
- [x] Bind compatible parent inputs sparsely and honor FBX texture enablement.
- [x] Share slot mapping and resolve placements once per output.
- [x] Validate source-free reload, material rendering and placement.

## Evidence

UE 5.8 Interchange's UfbxMaterial translator, InterchangeGenericMaterialPipeline
and InterchangeActorHelper separate source interpretation, parent selection
and component assignment. Durin selects packed or separate-red sampling for
each shared PBR parent. GLTFMaterialFactory reads base alpha directly.
InterchangeGLTFMaterial skips default overrides. The Durin importer compares
against the selected parent's actual declarations. Source graphs remain the default. A shared parent
uses the same output dependency scheduling as texture and mesh production.

- PackedSurface.fbx and ImportedPbrContract.gltf passed preview, build,
  save, source removal, package unload and reload. The FBX test changes the
  preset on a live preview, shares one parent across two instances and checks
  one packed texture for all three channels. A third instance uses the same
  image through an independent red-channel binding. The disabled metalness
  map points at a missing file. Both fixtures resolve UV1.
- BistroUsesDDSAlphaWithoutDerivingAnImage supplies different RGBA values
  and checks that color and coverage share the same expression. The opaque
  FBX sample remains opaque. The Vulkan scene test checks transformed UVs
  and shared alpha sampling on the imported masked graph.
- SharedGeometry.fbx keeps two mesh resources and three placements. The
  nonempty source slots 0 and 2 map to component slots 0 and 1. The
  second occurrence of the shared mesh changes its first slot. Combined
  expansion resolves three materials across five sections. The placement
  test checks missing bindings, the untouched first component and undo/redo.
- Win64 Release DurinEditor coverage includes asset and scene import,
  viewport placement, editor workflows, textures, mesh build and materials,
  material editing, graph operations, compilation, runtime, packages and cook.
  Vulkan tests cover imported scenes, material scenes, thumbnails, sky,
  directional shadows and GBuffer. All 22 selected native targets passed
  together. The editor all build passed. MaterialCreationQualificationTests
  and MaterialQualificationTests were compiled only.

## Boundaries

A material can select one UV channel per texture. Inconsistent named UV
sets warn and use UV0. Normal scale and occlusion strength still require
derived pixels when non-unit, which precludes DDS for those transformations.
Custom parents own graph wiring. The importer cannot infer arbitrary channel
semantics from parameter names or migrate existing authored graphs.
No large Bistro import was performed. P7 owns combined workflow
qualification and comparison with P0.
