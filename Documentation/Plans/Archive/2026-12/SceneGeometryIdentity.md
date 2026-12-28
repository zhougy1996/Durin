# Scene Geometry Identity Plan

Summary: Preserve source geometry, material sections and transformed instances in scene imports.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

P5 of [Asset Production and Persistence](../../../Roadmaps/Archive/2026-12/AssetProductionAndPersistence.md) passed on Win64 Release DurinEditor.

## Goal

Keep one resource per source geometry in AssetForgeBuiltins. Use ufbx for FBX
and retain the glTF source mesh table. Reuse the shared document for split
and combined outputs. Follow [build](../../../Agents/BuildAndRun.md) and
[test](../../../Agents/Testing.md) guidance.

## Implementation Stages

### Stage 0: Preserve geometry partitions and instances

- [x] Reproduce identity loss with two same-name geometries on one node and
  a second instance of the first. Assimp 6.0.4 returned three meshes.
- [x] Translate source mesh references and material parts directly. Keep
  pivot compensation, units and explicit combined expansion.
- [x] Verify source and saved sections, slot bindings and instance placement.
  Build the editor to validate the new private parser dependency.

## Evidence

- UE 5.8 Interchange `UfbxMesh.cpp` (189, 253–257, 472) enumerates scene meshes
  and their nonempty material parts. Durin uses upstream ufbx 0.21.2 through
  [dependency preparation](../../../Development/Build/ThirdPartyBootstrap.md#direct-source).
  Both FBX entry points share translation. glTF keeps its mesh table.
- `FbxMaterialPartsBelongToSourceGeometryAcrossInstances` verifies two same-name
  resources, three mesh occurrences and five sections after explicit expansion.
  `FbxSplitSharesGeometryAndReloadsAuthoredSections` checks compensated placement
  and reloads the saved shared mesh with both source and render sections.
  Material declarations deliberately reverse slot order.
- The editor build and six native targets passed in `batch-2874e1ad60fc.xml`
  (AssetImportTests, SceneImportTests, TextureTests, StaticMeshTests,
  EditorAssetWorkflowTests and MaterialCookTests). SceneImportVulkanTests
  compiled only. No large scene or GPU run was performed.
- Placement requests carry a transform and asset but lack per-instance
  material bindings. The FBX translator rejects conflicting instance materials.
  Geometry identity is local to one document. General reimport remains outside
  this stage.
