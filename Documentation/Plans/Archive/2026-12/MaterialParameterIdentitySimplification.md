# Material Parameter Identity Simplification Plan

Summary: Separate scalar, vector and texture overrides with the same global name through authoring, compilation, instance updates and rendering.

Last reviewed: 2026-12-30

Status: Archived
Completed: 2026-12-30

## Current Status

Completed on Win64 Debug with the changes over `75cf28e87`. Stages 2 and 3
share a validation and commit boundary because the new API and the removal
of name-only checks touch the same consumers. The
[material contract](../../../Runtime/Rendering/Materials/MaterialSystem.md#authored-assets-and-parameters)
owns the final rules. Existing typed records carry the selector through Cook.

- Editor and Game built `all`. The timing target MaterialQualificationTests
  compiled. Performance and native Metal execution were outside this run.
- Editor passed MaterialExpressionTests, MaterialCompilerTests,
  MaterialFunctionTests, MaterialGraphEditingTests, MaterialEditorInteractionTests,
  MaterialEditingPersistenceTests, MaterialEditingSessionTests,
  MaterialRuntimeTests, MaterialSceneTests, MaterialResourceTests,
  MaterialCookTests, MaterialThumbnailTests, WaterZoneTests, SkyBoxTests,
  AssetPackageReloadTests, SceneImportTests, MaterialSceneTexturesVulkanTests
  and MaterialRenderingVulkanTests. The dynamic batch uses a scalar and
  vector with the same folded name. Vulkan pixel checks cover inherited
  brightness and a local texture with the same name.
- MaterialPackageTests passed after directing its fixture deployment to
  the current materials directory. The old target copied unrelated data
  and left stale files in the test directory. All three deployed fixture
  hashes matched source. This test-only change leaves the other results valid.
- With `DURIN_MATERIAL_GAME_CORPUS_DIR` set to the absolute path of
  `Build/MPI/Cook1`, MaterialCookTests exported a nested function with a
  scalar and texture named HalfRoughness. MaterialCookGameDrawTests passed
  in separate Editor and Game processes with this corpus. Clearing the
  scalar left the texture override intact. Game also passed
  MaterialGamePreparationTests.

Stage 1 passed MaterialGraphEditingTests, MaterialRuntimeTests,
MaterialCompilerTests and MaterialExpressionTests on Win64 Debug Editor
with the changes over `b5c06ff43`. Stage 0 selected the contract at `a33f515c6`. Local UE 5.8.0 CL 53629095
uses type buckets in TryAddParameter and GetParameterOverrideValue.
FindOrAddNumericParameter checks type and parameter info alongside the default
offset. Durin already stores parameter vectors in four lanes. Its shorter
value types also serve constants and collections.

## Goal

Keep the global parameter info and serialized type tags. Use type and info
together for dynamic parameters. Retain GUIDs for editing and rename repair,
static switches on their own path and collection members keyed by GUID.
Texture dimension constrains compatibility within the texture type.
This supersedes the cross-type restriction in the
[ownership plan](MaterialFunctionParameterOwnership.md).

## Implementation Stages

### Stage 0: Select parameter semantics

- [x] Compare UE collection, instance and uniform lookup with Durin and
  distinguish material vector storage from expression widths.

### Stage 1: Unify vector declarations

- [x] Admit only scalar, four-lane vector and texture material declarations.
  Preserve zero extension at authoring and shorter collection values.

### Stage 2: Type parameter queries and bindings

- [x] Use typed queries throughout schema lookup, inheritance, local overrides,
  dynamic batches, reachability, MIR, uniform inputs and render updates.
  Derive write types from values. Keep the existing serialized representation.

### Stage 3: Allow independent parameter types

- [x] After Stage 2, remove name-only uniqueness from functions, editor,
  layouts and instance validation. Keep duplicate checks per type, GUID
  integrity and incompatible texture rejection. Verify independent overrides,
  clear and active bindings for colliding names.

### Stage 4: Qualify the contract

- [x] Document the [material contract](../../../Runtime/Rendering/Materials/MaterialSystem.md).
  Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  workflows. Build Win64 Debug Editor and Game to cover public API and
  editor stripping. Run affected native suites and replay cooked material
  data in Game to verify typed binding across serialization.
