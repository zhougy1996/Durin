# Material Parameter Architecture Refactor Plan

Summary: Separate authored declarations, instance overrides, editor visibility and compiled inputs, following UE 5.8 ownership boundaries.

Last reviewed: 2026-12-31

Status: Active
Completed:

## Current Status

Stage 6 is implemented over 6a6bf77bab. The user deferred builds and tests
for Stages 4 through 6. The last native validation covered Stage 3.
Rebuild Editor and Game and regenerate the corpus for DMSM v27. Verify
inheritance, deep proxy publication, editing, effective permutations, live
input selection and Cook replay before closing these stages.

Source checks found no remaining uses of the removed count limit, MIR
parameter opcode or redundant binding indices. A standalone model compared
5,000 binding orders and checked the four-byte load budget and 160-term
reduction. It did not execute engine code.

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

- [x] Reuse the shared inheritance chain, typed GUID and name repair, and
  pending numeric MID storage already present after Stage 3.
- [x] Resolve single queries from the nearest override before falling back to
  the base. Keep texture dimension checks. Enumerate only declared parameters
  with their effective values using one chain for the panel and static inputs.
- [x] Use cycle detection in place of the fixed parent limit. Cover parent
  edits, proxy creation and traversal, update ordering and editor observation.
- [x] Remove unrelated stale-record cleanup from panel edits. Preserve typed
  rename precedence and leave effective permutation invalidation to Stage 5.
- [ ] Verify inheritance, pending and stale values, texture compatibility,
  rename, reparenting, cycle rejection and independent same-name types.

### Stage 5: Derive static permutations from effective parameters

UE 5.8 UpdateStaticPermutation retains explicit overrides even when equal
to inherited values. Local resources can therefore share a shader map ID.
Durin keeps unmatched records for repair, so only declared switches select
an owner. Include switch names and defaults in the existing cooked declaration
stream now, ahead of Stage 7, so Game applies the same rule without a separate
ownership flag. Regenerate cooked packages after this change. Stage 4 native
validation remains deferred together with this stage.

- [x] Invalidate local resources from effective switches and canonical shader
  properties. Keep repair separate and release resources on lost ownership.
- [x] Use the same typed declaration stream for Cook and Game ownership.
  Remove the raw override accessor and per-expression compiler fallback.
- [ ] Verify function switches and inherited permutations, matching resource
  ownership and compile keys. Exclude static switches from MID and uniform writes.

### Stage 6: Derive program inputs from live MIR

UE 5.8 registers uniforms during MIR value analysis and resolves Preshader
locations during allocation. Durin already interns typed values and computes
the union of live nodes. Use those nodes directly and keep the external
layout for collection members. Compiler 36 and generator 45 invalidate
prior keys. DMSM v27 omits numeric input indices and texture resource
indices because array positions now select both.

- [x] Remove reverse checks against authored declarations, the sorted
  parameter copy, duplicate indices and the second lookup by name.
- [x] Apply collection and texture limits to active bindings. Bound loads
  by Preshader bytes and cooked declarations by archive capacity.
- [ ] Verify the two quality branches with 160 scalar declarations, texture
  and numeric bindings, invalid inputs and oversized payload rejection.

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
