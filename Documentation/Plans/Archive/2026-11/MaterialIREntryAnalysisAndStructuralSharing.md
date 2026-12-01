# Material IR Entry Analysis and Structural Sharing Plan

Summary: Derive shader entry requirements and Slang emission from one analysis, then canonicalize equivalent pure expressions to one MIR value.

Last reviewed: 2026-11-30

Status: Archived
Completed: 2026-11-30

## Current Status

Stage 1 passed on Windows MSVC Debug, preset `Win64-Debug-DurinEditor`, at `461ee64c6` against baseline `2d32ad8f0`. All 142 MaterialCompilerTests and the MaterialShaderReloadTests retained-translation integration case passed. Six fixtures covered a masked WPO surface with a pixel texture and an interpolator, three water configurations and two post-process reads. The before/after comparison matched all 29 per-entry Slang files and all six serialized entry-contract snapshots, including reflected bindings. Raw comparisons are under `Build/MIRStage1Baseline` and `Build/MIRStage1Final`.

Stage 2 passed on the same preset with the stage changes based on `461ee64c6` (normalizer blob `3281122a0d94`). All 228 tests passed across MaterialCompilerTests (144), MaterialFunctionTests (31), MaterialCompileLifecycleTests (41), MaterialCookTests (11) and MaterialShaderReloadTests (1). The shared and duplicated multiply fixtures produce identical stage sources, input hashes and ShaderMap IDs, including reversed scalar broadcast and case-equivalent bindings. Both call paths survive cold translation and warm rebinding. Independent samples and interpolators remain distinct. The 4,096-node fixture normalizes to 150 values and rejects an oversized input.

The migration check reused the revision 21 derived-data directory at `Build/MIRStage2CacheReplay` with the same synthetic input on revision 22. The persistent-hit test observed one new producer followed by a cache hit without further production. Three fixed cooked identities changed with the algorithm revision; all three passed reopen and Cook replay.

## Goal

Make one analysis authoritative for each selected entry's dependencies and VS/PS interface. Once that behavior is verified, make normalized material identity independent of whether an author shares or duplicates eligible expressions. Scope covers the material compiler, its debug and cached translation consumers, and focused regression tests. Preshaders, dynamic control flow and scheduling whole-material debug source generation are separate work.

## Implementation Stages

### Stage 1: Unify MIR entry analysis

Start from the current normalized module and resolved shader selection. Capture baseline outputs for a multi-pass surface with WPO, a pixel-only resource and an explicit vertex interpolator before moving traversal logic.

- [x] Derive active roots, dependency-ordered node indices, entry resource/context requirements and the shared varying layout from the immutable module. Pixel dependency traversal stops at interpolators. The shared vertex entry evaluates their inputs for the selected pixel consumers. Compute slot order once for each linked interface.
- [x] Feed the analysis to both requirement construction and Slang emission. Remove the temporary node-only `ContextIR`, per-entry full-module copy and independent closure discovery in the emitter. Keep whole-material debug source available. Use the same analysis rules for cold compilation and stage requests reconstructed from retained translations. Keep cooked admission able to validate its stored contract without source MIR.

**Acceptance**

- [x] Compare baseline and refactored outputs for the same inputs and configuration. Entry selection, resource requirements, reflected bindings, varying types/slots and per-entry generated sources match. Exercise a coverage pass, a custom-output pass and post-process as well as the baseline surface. Confirm analysis is reused for requirements and emission by inspecting their call sites.
- [x] Run the stage selection, vertex evaluation and translation regression cases. In particular, a pixel-only edit reuses the vertex product, unrelated view reads do not enter coverage or vertex requirements, and an incomplete stage set fails admission. Verify a shared VS feeding two pixel passes agrees with both on varying slots when only one pass consumes an interpolator. Cover cold compilation, retained translation reuse and source-free cooked replay.
- [x] Record the tested revision, selected cases and comparison results here before starting Stage 2.

### Stage 2: Canonicalize equivalent pure expressions

Begin after Stage 1 passes. Implement sharing during reachable-node emission in `MIR::Normalize`, after operand ordering and before encoding canonical bytes. This gives authored and detached MIR the same rule.

- [x] Use an explicit eligibility list for numeric literals, numeric parameter references with the same binding, pure arithmetic, numeric constructors and swizzles. Other instructions retain their existing identity, including sampling and interpolation boundaries. A pure operator may reuse an identical child index across such a boundary. Preserve operand order for noncommutative operations and existing floating-point canonicalization.
- [x] Key eligible nodes by canonical instruction and payload, result semantics, scalar-broadcast mask and normalized child indices. Confirm full equality on hash matches. Preserve deterministic first emission and a mapping from every reachable input index to its canonical index. Keep storage bounded by input nodes and edges.
- [x] Retain all requesting node, pin and function-call locations that map to a shared value. Audit first-match diagnostic lookups and cached source rebinding. Keep source locations outside artifact identity. Verify the translation producer version invalidates pre-change cached products, updating the version if required.

**Acceptance**

- [x] Compile equivalent graphs that share or duplicate a parameter-driven multiply feeding two live properties. Require one normalized multiply, equal canonical bytes, material and ShaderMap identities, entry input hashes and generated stage sources. Reorder independent nodes and swap commutative operands with scalar broadcast. Results still agree.
- [x] Use valid counterexamples with different parameter bindings, literals, swizzles and reversed subtraction. Verify distinct results stay distinct. Verify independently authored samples and interpolators remain separate. Both authored origins of a merged expression must remain locatable on cold translation and cache reuse, including two different function-call paths.
- [x] Update the exact node-count expectations in `MaximumExpandedGraphPreservesCanonicalOrdering` and `SharedDagKeysRemainBoundedAtMaximumDepth` for sharing. Keep their maximum-size/depth inputs, reorder and identity checks. Verify inputs exceeding existing limits still fail before deduplication and canonical encoding stays bounded for legal inputs.
- [x] Rerun affected normalization, stage sharing, translation round-trip and cooked replay cases on the final implementation. Verify a pre-change cached translation is rebuilt and subsequent identical requests reuse the new artifact. Record tested revision, selections and outcomes, and update the owning material contracts before closing the plan.

Use the [build workflow](../../../Agents/BuildAndRun.md) and [native test workflow](../../../Agents/Testing.md) for target selection and evidence. Existing fixtures are in [MaterialCompilerTests.cpp](../../../../Engine/Tests/Native/EngineTests/Private/Materials/MaterialCompilerTests.cpp). The relevant runtime contracts are [shader stage selection and sharing](../../../Runtime/Rendering/Materials/MaterialShaderStages.md) and [material expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md).
