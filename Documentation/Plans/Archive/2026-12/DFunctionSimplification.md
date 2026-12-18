# DFUNCTION Simplification Plan

Summary: Simplify native function binding, inheritance and type handling across DHT and CoreDObject while preserving typed invocation and runtime defaults.

Last reviewed: 2026-12-18

Status: Archived
Completed: 2026-12-18

## Current Status

**Stage 0.** At `4e1b633d7`, Win64-Debug-DurinEditor passed all three
named targets, DHT (603 passed, two skipped) and the default lexical benchmark.
Core and Python passed again with direct-call and keyword assertions.
`Build/DFunction/baseline` holds generated fixtures and module outputs.
Engine, Sandbox and RoadWeaver source, plugins and tests showed no production
reannotations. Only generated bindings use the traits. Keep the fixture's
ordinary Overloaded siblings. Scale and EchoState rename Value, Transform,
EchoSoft and EchoWeak rename Output. Restore base names for reflection.
NativeDefault changes 17 to 29 or omits it, while the unannotated 43 already
inherits 17. Keep direct calls unchanged. Python VirtualValue keeps Value and
ScriptCallable. Make MaskedValue private to native callers throughout the test
hierarchy to avoid exposing its override. Replace the handwritten editor Run
opt-out with registration rejection, retaining ordinary virtual action tests.
Core and editor fixtures own handwritten cases including child-first linking.
Root consumers are Details and delayed actions. Default consumers are Core
tests, buffer initialization on request and Python binding/help.

**Stage 1.** On 3ff2bbbef plus Stage 1, DHT passed 603 with two skips and
CoreObjectTests passed on the same preset. MSVC accepted the positive and
negative member-pointer probes. The regenerated Core fixture lost precisely
247 trait lines. Captured exports were unchanged.

**Stage 2.** On d39d72dc0 plus Stage 2, all three native targets passed and
DHT passed 602 with two skips. The producer/consumer test now changes the
base signature under a warm unannotated override and observes rejection.
Inline namespaces and incomplete AST virtual flags required source fallback.
Python accepts Value and rejects Renamed. Core verifies inherited identity
and direct 58 versus reflected 34. Handwritten linking follows in Stage 3.

**Stage 3.** All three native targets passed on 3a6b4c617 plus Stage 3,
including failed batches, child-first registration, editor action identity,
Undo and Python dispatch. Signature comparison remains independent of linking.
The Stage 3 snapshot and default lexical report are in `Build/DFunction`.

**Stage 4.** On cac6b7024 plus Stage 4, all three native targets and the
additional LevelEditor consumer built successfully on Win64-Debug-DurinEditor.
All three targets passed. DHT passed 610 with two Windows symlink skips.
Run the repository Python with `-m pytest Engine/Source/Programs/DurinHeaderTool/tests`
and a fresh `--basetemp` under Build. The shared type matrix includes explicit
global shadowing, wrappers, pointers and nested maps. The three-round lexical
benchmark matched generated header, source and dependency SHA-256 digests
for the default selection and every production DFUNCTION header.
Stage 3 and Stage 4 test-target snapshots matched byte for byte. LevelEditor
had stale bindings and four modules had old v12 exports before its separate
build. Replaying Stage 3 from Git against all eight built modules (145 headers)
matched final v13 exports byte for byte. LevelEditor lost only 26 trait lines.
Reports and snapshots are under `Build/DFunction`.

**Stage 5.** Completed on 76e846924. Stage 4 receipts cover final code,
fixtures, toolchain and settings. Only this record changed afterward.
Against 4e1b633d7, Engine/Source has 529 added and 605 removed lines.
All six production binding sources differ only by removed trait checks.
Fixture differences include relocated generated-body lines, removed derived
bindings and defaults, and native-only MaskedValue exposure. All three projects
are free of the retired APIs. DHT diagnoses repeated declarations with both
locations and migration advice. Handwritten duplicates now fail by name.
Generation, runtime, editor and Python contracts were updated. External
headers that repeat DFUNCTION require migration. Windows symlink creation
was unavailable for two unrelated DHT cases. No timing improvement is claimed.

**Default scope decision.** Keep typed defaults for all functions. Core tests
use `GetParameterDefaultValue` and explicit `ApplyDefaults` on non-script
descriptors. No other direct typed getter consumer was found. Runtime storage
and validation are independent of editor builds. Python uses
`GetParameterDefault` for help and omission checks and applies only reflected
defaults before input conversion. Native-only expressions retain provenance
and remain required in Python. Restricting this to ScriptCallable would save
generated records, expression strings, typed storage and link validation on
non-script declarations but break native metadata queries and explicit buffer
initialization. The six current production default tables are already on script
entry points. Any restriction needs separate approval. The cold/warm phase
test confirms 7 to 123 updates only the owner's table while changing int to
float invalidates the derived consumer and rejects its incompatible override.

## Goal

Let the C++ compiler select the exact native method, let a reflected virtual
function have one declaring descriptor, and share value type semantics between
fields and functions. Reduce duplicate checks while retaining actionable
diagnostics and the existing parameter storage and invocation ABI.

### Selected decisions and compatibility

- Keep the explicitly typed member pointer, generated friend access and
  ordinary C++ virtual dispatch. Remove redundant checks on the already
  selected pointer type after demonstrating equivalent compiler coverage.
- **Breaking authoring change.** A reflected ancestor owns the function name,
  parameter names, metadata and defaults. A compatible native override uses
  ordinary C++ without another `DFUNCTION`. A virtual method whose ancestors
  have no reflected declaration may still introduce reflection. A distinct
  reflected action needs its own name.
- Keep overload selection in the declaring class, inherited hiding and final
  checks, local-only lookup, deterministic inherited enumeration and atomic
  publication of validated descriptors. Keep handwritten registration subject
  to the same inherited-name rule.
- Preserve `ProcessEvent`, typed buffers, explicit `ApplyDefaults`, native-only
  provenance and non-editor default availability. A native override may change
  a C++ default for direct calls. Reflected calls use the declaring descriptor.
- Preserve export schema v13, private export state v4 and module digest
  invalidation. Retain the cross-module signature evidence for unannotated
  overrides. Keep default expressions local to the declaring module.

## Implementation Stages

### Stage 0: Characterize binding and inventory consumers

- [x] Record the tested revision, preset and baseline results. Search source
      and tests for every project in `Durin.dworkspace`, including plugins,
      generated fixtures and handwritten registrations. Inventory annotated
      overrides, same-name overloads, trait users, super/root lookups and
      default consumers. Classify each override by differences in exposure,
      editor actions, parameter names and defaults.
- [x] Capture representative generated bindings and exports for overloads,
      const and noexcept methods, non-public methods, inherited calls, return
      values, references and nested containers. Include cross-module and
      derived-before-base registration cases. Store artifacts under `Build/`.
- [x] Pin the existing behavior in tests, including the annotated overrides in
      `FunctionReflectionTestTypes.h`, effective editor actions and Python
      keyword calls. Distinguish intentional Stage 2 changes from invariants.
- [x] Establish a passing baseline for the DHT suite and the three native
      targets below. Record the migration for each affected caller before
      changing its semantics. Escalate unresolved user-visible behavior choices.

### Stage 1: Remove redundant native method traits

Depends on Stage 0. Keep this stage independent of inheritance policy.

- [x] In `reflection_function_writer.py`, retain the exact member-pointer
      `static_cast` and invocation through that pointer. Remove the generated
      trait alias and assertions that restate the selected type. Remove
      `TNativeFunctionTraits` in `FunctionParameters.h` after migrating all users.
- [x] Prove overload selection and rejection of mismatched argument types,
      reference passing, arity, return type and method constness with compiler
      checks. Exercise noexcept and const-return cases. Keep any check that
      catches an independently demonstrated mismatch.
- [x] Run DHT and CoreObjectTests. Verify the generated diff is confined to
      redundant binding checks, exports are stable and generated fixtures
      still compile and dispatch to the intended overload.

### Stage 2: Enforce one reflected declaration per virtual function

Depends on Stage 1. Migrate declarations and their call sites with the rule.

- [x] In DHT, detect repeated annotations against the complete ancestor
      export chain after symbol resolution. Report both declarations and
      suggest removing the derived annotation for a compatible override.
      Keep export discovery viable when the base is unavailable locally.
- [x] Retain checks for incompatible unannotated hiding, non-virtual collisions
      and final methods. Preserve one reflected overload alongside ordinary
      overloads on the declaring class. Remove export logic used exclusively
      to infer virtual flags for repeated reflected declarations.
- [x] Migrate affected headers and generated fixtures. Preserve intentional
      distinct actions with explicitly named entry points where needed. Review
      derived-only `ScriptCallable`, `CallInEditor`, script names and keyword
      changes so migration does not silently broaden access.
- [x] Test direct, transitive and cross-module cases, including a warm cache
      followed by a base signature change. Prove a child has no local copy,
      lookup returns the inherited descriptor, and invocation reaches the
      derived implementation. Verify native and reflected default selection
      separately. Run DHT and the affected native targets.

### Stage 3: Simplify CoreDObject linking and migrate descriptor consumers

Depends on Stage 2. Change runtime registration and editor consumers together.

- [x] In `DClass::LinkFunctions`, reject a second local descriptor for an
      inherited name, including handwritten descriptors. Preserve parent-first
      validation, cycle detection, failure diagnostics and rollback of
      publication. Keep the existing lookup and enumeration cost bounds.
- [x] Replace function-root traversal with the declaring descriptor's owner
      and name. Migrate `DetailLayoutBuilder`, `EditorFunctionAction` and all
      discovered consumers before retiring redundant super/root APIs and
      override-only link errors. Preserve shared struct inheritance machinery
      and independently used signature comparison APIs.
- [x] Verify deterministic order, local-only lookup, duplicate rejection,
      failed batches, shutdown and descriptor lifetime. Exercise editor button
      deduplication, delayed request identity, stale target rejection and Undo.
      Verify Python dispatch, reflected names and omitted arguments.
- [x] Run all three native targets. Update the runtime, editor and Python
      contracts in the same change as their observable behavior.

### Stage 4: Share reflected value types across properties and functions

Depends on Stage 3. This stage preserves external behavior.

- [x] Replace parallel internal type trees and recursive signature dictionaries
      with one immutable value type carrying kind, referenced identity and
      children. Keep unresolved named types confined to export resolution.
      Encode and decode the existing JSON shape at the export boundary.
- [x] Share template decomposition, identity resolution and canonical C++
      spelling. Preserve raw pointer versus object wrapper identity, explicit
      global names, namespace lookup and container depth and key rules.
      Keep field annotations, fixed extents and layout separate from parameter
      passing, output roles, return-only void and function defaults.
- [x] Migrate both parsers, resolver, writers, synthetic declarations and
      diagnostic tooling. Delete superseded mappings and traversals once all
      consumers use the shared representation.
- [x] Compare against Stage 3 with a matrix of shared and context-specific
      types, invalid diagnostics and nested references. Require unchanged
      exports, generated C++ and benchmark dependency digests on unchanged
      inputs. Run DHT and the affected native targets.

### Stage 5: Verify integration and review default argument scope

Depends on Stage 4. The default argument review is a decision record.

- [x] Trace actual use of `GetParameterDefaultValue`, `ApplyDefaults`, Python
      help and omitted inputs, including non-script and non-editor callers.
      Record costs and compatibility impact of limiting reflection to
      `ScriptCallable`. Retain the current typed default contract in this
      plan. Any restriction requires a separately approved migration.
- [x] Confirm cold and warm producer/consumer behavior. Default-only edits
      that preserve the public summary update the owner's default table and
      leave consumer caches reusable. Signature changes invalidate dependents.
- [x] Verify removal of retired APIs across the workspace. Compare production
      code, generated bindings and diagnostics with Stage 0, listing intended
      differences. Record final validation, remaining risks and documentation
      updates before closing this plan.

## Validation and references

Follow [Build and run](../../../Agents/BuildAndRun.md) and
[Testing](../../../Agents/Testing.md). Use the host preset and combine compatible
native targets. Tests build their dependencies. Build additional uncovered
consumers identified by Stage 0. Reuse passing receipts for unchanged inputs.

| Selection | Required evidence |
|---|---|
| DHT Python suite and lexical benchmark | Parsing, generation, export and cache behavior, reproducible output comparisons |
| `CoreObjectTests` | Native bindings, class linking, storage, defaults and virtual dispatch |
| `EditorObjectTests` | Inherited actions, delayed execution and transactions |
| `PythonReflectionIntegrationTests` | Script visibility, keyword arguments, defaults and actual invocation |

Final acceptance covers the DHT suite, benchmark comparisons and all three
native targets on final relevant inputs. Keep each stage buildable. Update
Current Status, checklists and the applicable owning contracts with each stage:

- [Reflection generation](../../../Development/Tooling/ReflectionGeneration.md)
- [Native function reflection](../../../Runtime/ObjectSystem/FunctionReflection.md)
- [Editor function actions](../../../Editor/Architecture/PropertyEditing/EditorFunctionActions.md)
- [Python adapter](../../../Editor/Architecture/Tools/PythonTools.md)
