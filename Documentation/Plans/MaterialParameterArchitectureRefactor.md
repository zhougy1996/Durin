# Material Parameter Architecture Refactor Plan

Summary: Separate authored declarations, instance overrides, editor visibility and compiled inputs, following UE 5.8 ownership boundaries.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stage 3 is complete on the Win64 Debug changes over 94c9f7e4ad.
Stage 4 is next. Queries still walk the instance hierarchy per declaration
and typed writes require matching declarations. Resource sharing and
render-thread publication remain in the resource and proxy plan.

The builder publishes typed declarations and dependency stamps together.
Failed callers retain the dependencies needed for repair and expose no
partial declarations. Static compiler inputs now resolve by typed name,
including switches inside functions. Static declarations stay out of the
dynamic Cook records. A new material and a reloaded graph without dependencies
now use the same dependency key after a repeated Cook exposed a cache miss.

Editor passed MaterialExpressionTests, MaterialCompilerTests, MaterialFunctionTests,
MaterialRuntimeTests, MaterialResourceTests, MaterialSceneTests, MaterialCookTests,
MaterialPackageTests, MaterialEditingSessionTests, MaterialGraphEditingTests,
MaterialEditorInteractionTests, MaterialEditingPersistenceTests, AssetEditorDataTests,
AssetPackageReloadTests, SceneImportTests, MaterialRenderingVulkanTests,
WaterZoneTests and ThumbnailVulkanTests. Coverage includes repeated calls,
conflict recovery, typed defaults, rename, undo, reload and a function switch
sharing its name with a scalar. Game passed AssetEditorDataTests,
MaterialGamePreparationTests and MaterialCookGameDrawTests using the same
run's exported corpus. Both presets built all non-test targets after the
shared header changes. MaterialQualificationTests built without timing runs.

## Goal

Expressions own authored defaults. A material's cached expression data owns
the typed declarations projected from its graph and nested functions. Instances
own local overrides. MaterialInterface resolves inheritance. Only the editor
chooses visibility and only the compiler selects active program inputs.

Follow UE 5.8 MaterialParameters, MaterialCachedData, MaterialInstance and
MaterialExpressionsToMIR for these responsibilities. Preserve Durin's proxy
default updates, typed global names, texture compatibility and package safety.
Keep collection layout and per-world values separate. Defer layers and function
instances until there is a consumer. Replace each previous path in its owning
stage without parallel registries, fallback analyzers or test-only APIs.

## Implementation Stages

### Stage 1: Decouple parameter edits from compiled usage

- [x] Delete authored MIR reachability and prepared-map gates for instance
  writes, copy, interpolation and orphan detection. Remove tests that enforce them.
- [x] Use typed declarations for import and instance rows. Keep function source
  information during declaration collection. Show inactive declarations.
- [x] Verify disconnected and unprepared edits, genuine orphan removal,
  function edits, import and rendering. Keep missing declaration handling
  until Stage 4 separates override queries from declaration enumeration.

### Stage 2: Unify parameter types and metadata

- [x] After Stage 1, expose typed values and metadata through the expression
  interface. Include StaticSwitch and distinguish dynamic write capabilities
  from expression widths and collection fields. Preserve serialized type tags.
- [x] Remove redundant type fields and competing query payloads as callers
  migrate. Distinguish literal bool and named parameter behavior while
  retaining existing named assets. Verify edits and asset round trips.

### Stage 3: Give cached expression data ownership of declarations

Removing root-only lookup also moves the name-based static compiler input,
stale override filtering and removal of the 32-switch ceiling here from
Stage 5. Function expressions with distinct GUIDs must select the same
branch for one typed name. Stage 5 retains bulk resolution and permutation
invalidation after the inheritance work.

- [x] After Stage 2, collect all types, provenance, references and dependencies
  from root and function expressions through one builder. Use it for candidates
  and publication. Remove ParameterSchema, static lookup tables and graph rescans.
- [x] Merge by type and parameter info in deterministic traversal order. Report
  conflicting defaults without requiring identical GUIDs or presentation.
  Preserve node integrity, dimension safety and explicit build diagnostics.
- [x] Verify repeated functions, rename, undo, reload and conflicting caller
  recovery. Separate UI, uniform default and structural invalidation.

### Stage 4: Resolve overrides through material inheritance

- [ ] After Stage 3, gather base, declaration cache and ordered instances once
  per query or batch. Share typed rebinding and cycle detection. Retire
  duplicated walks and arbitrary chain limits once proxy traversal is safe.
- [ ] Resolve individual values override-first, enumerate from declarations
  and apply nearest enabled overrides. Allow pending MID values by typed name
  where storage is self-contained. Require compatible texture bindings.
- [ ] Verify inherited, stale, disabled and renamed values, reparenting, and
  independent same-name types without coupling queries to shader properties.

### Stage 5: Derive static permutations from effective parameters

- [ ] After Stage 4, use bulk typed enumeration for the effective static
  inputs introduced in Stage 3. Invalidate permutations from effective
  changes and keep asset repair separate from compilation.
- [ ] Verify function switches and inherited permutations, matching resource
  ownership and compile keys. Exclude static switches from MID and uniform writes.

### Stage 6: Derive program inputs from live MIR

- [ ] After Stage 5, remove redundant ordinary parameter lists and reverse
  consistency checks where MIR already supplies binding identity and shape.
- [ ] Move capacity checks to actual layout and archive consumers. Verify
  inactive declarations do not exhaust active input limits and invalid live
  bindings or oversized payloads still fail safely.

### Stage 7: Qualify cooked and editor consumers

- [ ] After Stage 6, serialize the runtime projection and referenced assets
  from the published cache. Remove remaining duplicate collection rules.
- [ ] Verify nested texture defaults, overrides, game replay and rendered output.
  Review retained tests for observable behavior and update owning documents.
  Validate Editor and Game builds across all targets for the resulting shared
  header and cooked ABI changes, plus affected native suites and Vulkan coverage.

Use the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. Reuse passing results when inputs are unchanged. Record evidence
and remaining gates with each stage.
