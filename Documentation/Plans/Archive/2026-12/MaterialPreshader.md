# Material Preshader Plan

Summary: Compile parameter-dependent MIR subgraphs into one CPU program per material ShaderMap and expose only its required numeric outputs to GPU shaders.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All seven stages completed on 2026-12-27. Final changes and qualification over `5bc7642a7`.

### Stage 7 audit

Traced Engine, plugins, Sandbox, native tests and inspection. Selected MIR,
entry walks and value-to-output ranges end at translation. A ShaderMap
retains declarations, a bounded program, output widths, texture bindings
and optional live count. No per-entry numeric list, instance MIR, alternate
interpreter or reader for obsolete cooked maps remains. The unit fixtures
build direct records to test layout and rejection independently. End-to-end
cases use the production compiler. Compiler tests now check stage membership
and outputs in place of operator spelling and retired uniform names.

- Numeric path: an authored HalfRoughness edit resolves against each
  published configuration. High runs arithmetic on the proxy, writes the
  gain and roughness and publishes a packed range. Game darkness and
  restoration check the computed color. A Low-only gain affects the pinned
  preview independently.
- Texture path: the inherited TintTexture override resolves the leaf asset
  and sampler into a typed resource. Game samples it through the same
  program as the parent where static selection permits. Texture publication
  refreshes references without repeating numeric work. Replacement, fallback,
  fences and retained draws are covered separately.
- Diagnostics separate numeric loads, texture-sampler pairs, instructions,
  float4 outputs, total GPU bytes and temporary bytes. Replaced the aggregate
  active count and redundant sampler count. Validation and execution still
  use the same operand walk. A 512-byte local arena serves small evaluations
  and falls back to heap storage for larger bounded arrays. No persistent
  scratch or extra cache. No wire or code generation change. Compiler 35,
  generator 44, adapter 28, pass 42, binding 9, layout 7 and Cook 14 remain
  current.

### Stage 7 qualification

MSVC Win64 Debug Editor and Game, Vulkan, i7-14700KF and RTX 3090
driver 616.64. Built Sandbox, SandboxPluginBuild, DurinAssetTool and
SandboxGameReceipt. The matrix plus graph editing, editing persistence,
package, static mesh material and scene import coverage passed all 791
cases in 25 Editor targets. Dispatch replay recorded 432 rows. Game
passed all 10 cases using fresh `Build/PS7Cook`. No skips. Reran all 154
compiler cases after removing source-spelling checks. Logs and replay
data in `Build/PS7-{Editor,Game,Compiler}.log` and `Build/PS7Dispatch.csv`.
Metal remains unmeasured on Windows. No backend format or shared Metal
fixture changed in this stage.

For job isolation run the MaterialCompilerTests case
`FMaterialShaderStageTests.PixelEditsHitWarmVertexCacheAndRequiredSetsAdmitAtomically`
twice with `DURIN_MATERIAL_STAGE_DDC` pointing to the same initially absent
absolute directory. See `Build/PS7stage{1,2}.log` for per-entry traces.
All six initial requests built on the backend in process one and hit DDC in
process two. A resident map submitted zero requests. A pixel edit rebuilt
FragmentMain and GeometryFragmentMain on cold cache and loaded them from
DDC in process two. VertexMain, SplineVertexMain, ShadowFragmentMain and
HitProxyFragmentMain hit memory both times. Clearing only the map cache
gave six memory hits. Reload, failure and recovery passed separately.

### Stage 7 cost comparison

Same alternating values and independent references as Stage 1. Run
`FMaterialQualificationTests.NumericUniformRefresh` with a different
absolute `DURIN_MATERIAL_REFRESH_CSV` path for each process. There are no
draws in this workload. Each sample edits once per instance, requests a
dirty refresh then a clean read and submits zero shader jobs. Translation
of the captured input is timed separately. Two consecutive processes,
eight warm-ups, 100 samples per case, median/p95 µs at indices 50/95.
Baseline refresh medians come from the complete Stage 1 table below.

| Workload | Stage 1 refresh medians | Final game thread | Final render refresh | Final clean repeat |
| --- | --- | --- | --- | --- |
| Direct | 3.3, 3.6 | 173/230.8, 172.5/224 | 9.8/14.2, 9.8/13 | 0.2/0.3, 0.2/0.3 |
| 32 adds, shared output | 2.3, 2.5 | 169.5/208.9, 170.8/213.5 | 20.5/24.9, 20.6/28.2 | 0.2/0.3, 0.2/0.3 |
| Two edits batched | 3.1, 3 | 216.1/257.2, 219.6/320.8 | 19.9/26.4, 21.3/31 | 0.2/0.3, 0.3/0.4 |
| Chain × 32 total | 38.9, 36 | 4340.5/4641.8, 4326.7/4789.5 | 361.3/406.8, 358.5/428.3 | 2/2.4, 2/2.3 |
| Texture replacement | 2.5, 5.3 | 209.3/276.7, 217/285.6 | 4.3/5.6, 4.7/7.1 | 0.2/0.3, 0.2/0.3 |

| Workload | Numeric loads / instructions / output slots | Payload / numeric scratch B | Estimated map / proxy B | Slang B |
| --- | --- | --- | --- | --- |
| Direct | 1 / 0 / 1 | 32 / 0 | 148870 / 368 | 3210 |
| Chain | 2 / 32 / 1 | 32 / 16 | 149943 / 464 | 3208 |
| Texture | 0 / 0 / 0 | 16 / 0 | 151176 / 376 | 3319 |

Proxy figures sum the object, live input records, payload and texture entries.
They exclude heap overhead, spare capacity, shared map, UObject and RHI
allocations. The Windows sampler cannot count CPU allocations. Small
programs fit the local arena. The full map and proxy estimates exclude that
temporary storage. Stage 1 chain payload was 48 B, map 150998 B, Slang
4143 B. Stage 4 needed 528 B numeric scratch. Final chain translation
measured 2020.6/2377.4 and 2044.1/2304.5 µs. Stage 1 lacks this timer.
Separate warm recompilation with `FMaterialQualificationTests.WarmInputTiming`
measured 889/1322 and 891/1465 µs on the large graph and 1014/1431 and
1006/1516 µs on nested functions, with no new shader jobs.

Independent repeats reproduced direct refresh medians of 11 and 9.6 µs,
chain 21.9 and 21 µs and 32-instance totals 358.9 and 369.6 µs. Accept the
extra CPU cost for typed validation, finite arithmetic, cross-quality
resolution and atomic publication. The original chain ran in the shader.
Direct loads pay the same validation and snapshot setup. Large animated
populations merit profiling before further optimization. Retain one checked
path for direct and computed programs. Texture-only updates can reuse
numeric storage. Clean draws avoid interpreter and upload work.

For Vulkan, run MaterialSceneTexturesVulkanTests with
`DURIN_MATERIAL_NUMERIC_TIMING=1`. Each sample evaluates once, creates one
uniform range and runs one 4×4 RGBA16F fullscreen draw from an 8×8 source.
Readback is outside the query. Payload fell from 64 to 32 B. Timings use
the same units and sampling as above.

| Run pair | CPU evaluation | Range creation | GPU pass |
| --- | --- | --- | --- |
| Stage 1 | 6/11.1, 5.7/10.1 | 3.2/3.6, 3.2/3.5 | 7.584/8.480, 7.744/8.960 |
| Final | 12.8/18.4, 12.9/18.1 | 3.1/3.4, 3.1/3.4 | 8.128/8.736, 8.192/9.6 |
| Noisy repeat | 42.5/101.2, 132.6/179.5 | 3.4/8, 9.2/15 | 8.672/11.072, 10.176/11.968 |
| Quiet-window recheck | 12.6/21.4, 13/18.8 | 3.1/4.1, 3.2/3.5 | 8.16/9.472, 8.064/9.408 |

The noisy repeat coincided with a busy host. Subsequent checks observed
86% CPU utilization and other Vulkan tests. Waited for no competing test,
compiler, linker or editor processes and GPU board power below 70 W before
the last pair. The initial range creation and evaluation times reproduced.
Exclusive GPU access throughout each process could not be verified.
Treat all timings as diagnostic. No latency threshold or GPU speedup claim.

Local raw data and logs under `Build/` use prefixes `PS7cpu`, `PS7repeatcpu`,
`PS7gpu`, `PS7repeatgpu`, `PS7checkgpu` and `PS7warm` with suffixes
`1` and `2` and extensions `.csv` and `.log`. Preserve warm CSVs with
`DURIN_TEST_KEEP_WORK=1`. Each steady-state series contained indices 0–99.

Stage 6 completed on 2026-12-27 in `5bc7642a7`.

### Stage 6 implementation

A proxy owns one numeric snapshot and independent immutable texture
bindings. The snapshot's aliasing layout reference keeps its exact map
alive. Comparing the address distinguishes maps with identical ABI and
removes the second map owner from the cache. Resource invalidation drops
bindings and hides the published range. A texture edit or upload can reuse
the numeric payload. Numeric invalidation, owner replacement with a new
map and failed evaluation discard the result. Existing draw references,
RHI release and the comparison against the last published layout survive.

A single edit resolves a typed input for each configured proxy. Multiple
changed names publish one replacement per proxy so scene depth checks
cannot observe an intermediate batch. The existing deferred set coalesces
requests until demand. Synchronous depth classification remains a consumer.
Finite inputs can overflow computed expressions, so only direct loads can
use the sparse depth shortcut. Unchanged inputs skip invalidation. MID
writes and orphan checks consider prepared maps across quality and feature
levels, without requesting compilation.

PostProcessSettings already selects compatible programs by map ID and
interpolates resolved inputs before evaluating the destination MID. Keep
that path. The fade fixture checks the actual output when amount and red
both reach 0.5. The product must be 0.25. Parent recompile tests resolve
overrides by identity without requiring any particular index movement.

Reviewed Cook counts, byte bounds, checksum, target and schema checks,
map validation, compatible inputs, required stages and retained capacity
accounting. Program encoding, producer semantics and GPU contracts are
unchanged. Keep compiler 35, generator 44, adapter 28, pass 42, binding
schema 9, layout 7 and cooked map schema 14. CPU edits can select a new
map with identical GPU jobs. Evaluated bytes never cross that boundary.

### Stage 6 validation

Changes over `a038e662f`, Windows MSVC Debug with Vulkan. The first Cook fixture constrained the
instruction count and rejected a legal broadcast. The revised replay checks
the computed operation and reads back pixels across edits. The obsolete
schema fixture uses an object archive and a valid checksum to reach the
loader's schema check.

- Built Sandbox, DurinAssetTool and SandboxPluginBuild. All 657 cases
  across 21 Editor targets passed, including 432 dispatch replay rows
  (`Build/PS6FinalDispatch.csv`). Tests cover deferred coalescing, clean
  reuse, texture-only rebinding, overflow and recovery, pinned previews,
  parent changes, nonlinear blending, malformed instructions, fences,
  reload, static selection and zero shader jobs during dynamic edits.
- Reran all 154 compiler cases after switching the cache test to authored
  graphs on one material. The add and multiply maps differed, all required
  second-map jobs hit memory, and one cache produced 0.75, 0.125 and 0.75
  across the map switches. Existing source and binding cases checked
  affected stage invalidation.
- Exported `Build/PS6FinalCook`, built SandboxGameReceipt and passed all
  10 Game preparation and draw cases. The inherited texture leaf retained
  its sampler. One MID changed a Low-only gain and High's computed color,
  then restored both Vulkan readbacks without ShaderBuild or MIR. Stale
  schema, absent data, missing stages and corrupt stage cases passed.
- No skips. Logs in `Build/PS6Final-{Editor,Compiler,Game}.log`. macOS
  and Metal were not run. Final cost and migration review remain in Stage 7.

Stage 5 completed on 2026-12-27 in `a038e662f`.

### Stage 5 implementation

One float offset and width identify a value within a float4. The compiler
packs the union of shader outputs widest first, preserving dependency
order within each width. The occupied prefixes determine the padded
payload size. Slang and the interpreter use the same ranges. Contiguous
views share storage where possible. A lone projection can load just the
required input lanes. Permutations and projections that would expose
unneeded internal lanes retain explicit operations.

All loads and constants start live together. Alias reads count against
their storage owner. Instructions gather operands before reusing dead
ranges. Outputs stay pinned. Admission checks initialized ranges, owners,
output coverage and byte limits. Whole-value slots and caller-specified
output counts are gone. Compiler 35, generator 44, pass 42 and cooked map
schema 14 invalidate prior products. Recook packages. Binding schema 9,
layout 7 and adapter 28 retain the existing float4 buffer protocol.

### Stage 5 measurements and validation

Windows MSVC Debug, same host and sample protocol as Stage 1. Stage 4
(`a7dbb53fc`) and Stage 5 timed translation of the same captured input
separately from dynamic edits. Stage 1 lacks that timer. Generated source
size below describes compiler output only. Times are median/p95 µs for
two processes with eight warm-ups and 100 samples each.

| 32-add chain | Stage 1 | Stage 4 | Stage 5 |
| --- | --- | --- | --- |
| Payload / scratch bytes | 48 / 0 | 32 / 528 | 32 / 16 |
| CPU instructions | 0 | 32 | 32 |
| Slang / estimated retained map bytes | 4143 / 150998 | 3208 / 149570 | 3208 / 149943 |
| Translation | unavailable | 4934/5511, 4749/5187 | 2099/2421, 2106/2501 |
| Game thread edit | 131/161, 132/165 | 720/912, 670/825 | 176/238, 193/289 |
| Render refresh | 2.3/6.4, 2.5/6.6 | 73.7/95.8, 66.7/87.2 | 20.9/28.3, 22.3/34.8 |
| Refresh × 32 instances | 38.9/54.2, 36/44.1 | 509/542, 243/512 | 376/436, 380/452 |

The scratch figure counts numeric storage only. Typed operands and
occupancy metadata add 373 retained bytes to the Stage 4 chain map.
Stage 1 did the arithmetic on GPU. Refresh now includes interpreter and
range checks per dirty instance. Direct loads still use zero scratch and
instructions but also pay validation costs (Stage 5 refresh 10/16.1 and
9.4/17.1 versus Stage 1 3.3/6.4 and 3.6/6.5). Clean chain repeats stayed
at 0.2/0.3 or below in Stage 5. Profile validation and temporary allocation
before adding any fast path. Allocation sampling was unavailable.

Stage 4 texture-only refresh medians also varied from 58.2 to 11.5 µs.
Two further Stage 5 runs reproduced chain refresh medians of 19.8 and
21.5 µs and 32-instance totals of 377 and 386 µs. The shared host and
baseline variance preclude attributing a speedup or slowdown to packing.
Local raw data in `Build/PS5{before,after,repeat}{1,2}.csv` includes the
batched edits, texture controls and clean repeats.

The Vulkan triple product used 32 payload bytes versus 64 in Stage 1.
CPU evaluation measured 14.3/26.7 and 15.3/31.3 µs, range creation
3/3.4 and 3.1/3.8 µs, GPU pass 8.256/9.344 and 8.256/9.056 µs.
Repeat GPU medians rose to 8.64 and 9.6 µs. These are diagnostic samples
without exclusive GPU access (`Build/PS5{gpu,repeatgpu}{1,2}.csv`).

- Built Sandbox, DurinAssetTool and SandboxPluginBuild. All 656 cases in
  21 Editor targets passed. All 154 compiler cases passed on rerun with
  one added test for unchanged stage source and virtual path across CPU
  opcode changes. Dispatch replay recorded 432 rows in `Build/PS5Dispatch.csv`.
- Verified four scalars in 32 bytes including the header, mixed widths,
  aliases, permutations, fan-out, VS/PS sharing, byte limits, invalid
  reads and deterministic recompilation. Vulkan read back a packed RGB
  and scalar result. Metal fixture expectations changed but require macOS.
- Built SandboxGameReceipt and passed all 10 Game cases against fresh
  `Build/PS5Cook` output. No skips. Local logs in
  `Build/PS5-{Editor,Compiler,Game}.log`.

Stage 4 completed on 2026-12-27 in `a7dbb53fc`.

### Stage 4 implementation

The original selected MIR walk still checks stage, domain, function and
interpolator legality. It preserves the live-value count and resolves only
live inputs. The editor compiler then classifies that dependency order as
shader work, literal-only work or supported parameter-dependent computation.
A shared arithmetic table maps operators to runtime opcodes in both directions.

Starting at each entry's roots and vertex crossings, the shader walk stops
at parameter-dependent outputs. The union of those outputs determines the
layout. A reverse dependency pass marks internal CPU operands. Output slots
come first, so an output used by another CPU operation needs no copy. One
load serves repeated references to an input. Whole-slot scratch allocation
and float4 outputs remain until Stage 5.

Generated entry sources and inspection share the translation-only output
mapping. Binding metadata and Slang name the same output slots. Shader maps
and cooked entries keep resource indices and collection dependencies.
Per-entry parameter ID lists and their archive and memory costs are gone.
Compiled input declarations own numeric and texture indices. The test-only
direct-load builder no longer dictates production storage.

Compiler 34, generator 43, pass 41, binding schema 9 and cooked schema 13
invalidate old products. Regenerate cooked packages. Layout version 7
retains the header, float4 slot size and dimension ordering. Adapter 28
retains the same backend protocol.

### Stage 4 validation

Changes over `d1d696d65`, Windows MSVC Debug with Vulkan.

- Built Sandbox, DurinAssetTool and SandboxPluginBuild. All 654 cases in
  21 Win64-Debug-DurinEditor targets passed without skips
  (`Build/PS4-Editor.log`). The strengthened mask and shared literal case
  passed in a final rerun of all 151 compiler cases
  (`Build/PS4-Compiler.log`). Dispatch replay recorded 432 rows in
  `Build/PS4FinalDispatch.csv`. No timing comparison was made.
- The texture example loaded three numeric inputs, ran multiply and add
  once and exported one vector. Inspection kept the sample and final GPU
  multiply. Tests covered shared WPO and pixel results, a GPU sine boundary,
  collection reads, dead parameters and masked coverage. The first synthetic
  collection fixture lacked a default payload. Supplying the declared bytes
  fixed publication without weakening collection validation.
- CPU and Vulkan post-process checks matched the Stage 1 alternating scales
  and scalar triple product. Direct loads used no scratch or instructions.
  The shared 32-add chain produced one output. Dynamic edit workloads
  submitted no shader jobs. Split, queued and inspection paths were checked
  against the compiled program.
- Built SandboxGameReceipt on Win64-Debug-DurinGame. All 10 preparation
  and draw cases passed without skips (`Build/PS4-Game.log`). A fresh
  `Build/PS4FinalCook` corpus added a roughness sum with a repeated input.
  Editor and Game verified a single load and one add. Game verified both
  operands reference the loaded slot and replayed Vulkan draws.
- macOS and Metal execution were unavailable on Windows.

Stage 3 completed on 2026-12-27 in `d1d696d65`.

### Stage 3 implementation

The ShaderMap owns one `FMaterialPreshader` inside its uniform expression
set. A slot is a float4. The layout defines the output prefix after the
reserved header. Higher slots address temporary CPU storage. Numeric loads,
constants and instructions each write one slot. A single walk checks
structural admission without input values and executes with resolved
inputs. It enforces initialized reads, valid lanes, matching widths, arity
and single assignment. The number of writes must equal the number of slots.
Arithmetic shares the Stage 1 float kernel. The numeric operator definition
now lives outside MIR. No graph or editor service is needed at runtime.

At Stage 3 the compiler produced only direct loads with zero instructions
and zero scratch. Stage 4 added automatic extraction. Hand-authored programs exercise
the interpreter, including reads from an earlier output. Scratch lifetime
ends with each evaluation. A non-finite result discards the pending snapshot.
CPU cache validity follows the evaluated ShaderMap and input invalidation.
RHI publication has a separate success flag. A stale range cannot be acquired
again, while prior readers retain their references.

Admission allows 128 material inputs, 1,024 constants, 4,096 instructions,
4,096 scratch slots and at most 16 KiB of uniform data including the header,
subject to target limits. The four counts and numeric records together must
fit 64 KiB. The cooked reader checks this aggregate before allocation.
Compiler revision 33 and cooked map schema 12 require regenerated products.
Slang, adapter, layout, pass and binding contracts are unchanged.

### Stage 3 validation

Windows MSVC Debug, Vulkan, changes over `c7654f217`.

- Win64-Debug-DurinEditor built Sandbox, DurinAssetTool and SandboxPluginBuild.
  All 652 cases in 21 targets passed without skips (`Build/PS3-Editor.log`).
  Dispatch replay produced 432 rows in `Build/PS3Dispatch.csv`. No timing
  comparison was made.
- Runtime tests exercised simultaneous instances, deterministic padding,
  splat, swizzle, make, scalar-weight interpolation, cross and dot. Tests
  switched programs under equal layouts, overflowed a late instruction,
  retried corrected values and verified retained snapshots. Vulkan coverage
  checked direct loads on a real proxy and retained ranges after invalidation.
- The canonical reader rejected all 105 truncated prefixes of a computed
  program and oversized counts. Structural tests corrupted loads, constants,
  instructions and slot assignments. A full record round trip passed.
- Win64-Debug-DurinGame built SandboxGameReceipt. MaterialGamePreparationTests
  and MaterialCookGameDrawTests passed all 10 cases without skips
  (`Build/PS3-Game.log`) using the fresh `Build/PS3Cook` corpus. This
  exercises compiler-produced direct loads. Stage 4 added computed graph draws. macOS and Metal were unavailable on Windows.

Stage 2 completed on 2026-12-27 in `c7654f217`.

### Stage 2 implementation

`FUniformExpressionSet` owns separate numeric and texture declarations.
The compiler lowers each live numeric input to one direct load with an
explicit destination in float components after the header. Each texture
input selects a dimensioned resource slot. Evaluation requires all numeric
inputs, accepts zero and leaves omitted textures at typed fallback. Sampler
selection follows the resolved texture. Collection fields retain their own
GUID layout and validation.

Full publication and deltas resolve input indices by declaration. The proxy
checks the key, type and index before accepting an edit. Rebinding after a
parent change resolves the override again. GPU layout identity describes
payload size and ordered resource dimensions. It cannot establish input
compatibility, so Stage 2 also removed the cross-map post-process shortcut
scheduled for Stage 3. Mixing requires the same valid ShaderMap ID.

Compilation and cooked admission check the declarations, complete load
destinations, resource assignments and physical limits together. Compiler
revision 32, pass contract 40, binding schema 8, render layout 7 and cooked
map schema 11 invalidate stale products. Rebuild cooked packages. Generator
42 and adapter 28 retain the same Slang interface and backend protocol.
Statistics count declarations separately from payload bytes. Retained size
includes the declaration and load tables.

### Stage 2 validation

Changes over `867295e1f` on Windows MSVC Debug with Vulkan. The initial
shadow baseline failed when the fixture republished a wall map with empty
inputs. It now publishes the source instance's resource and parameters
together. A proxy test starts from valid data and checks that stale,
out-of-range and mistyped deltas leave the evaluated result unchanged.

- Win64-Debug-DurinEditor passed 648 cases across 21 targets with no skips
  (`Build/PS2-EditorFinal.log`). Coverage includes independent input and
  output reordering, missing and zero inputs, resource fallback, invalid
  loads, rebinding, shadow recovery, graph editing, compilation, Cook and
  Vulkan draws. Dispatch replay recorded 432 rows in `PS2DispatchFinal.csv`.
  Sandbox, DurinAssetTool, SandboxPluginBuild and the shadow performance
  target built. No performance comparison was made.
- Win64-Debug-DurinGame built SandboxGameReceipt. MaterialGamePreparationTests
  and MaterialCookGameDrawTests passed all 10 cases with no skips
  (`Build/PS2-Game.log`). Replay used the fresh `Build/PS2CookFinal` corpus.
- Metal fixtures now evaluate typed inputs. macOS build and Metal execution
  remain unverified on Windows.

### Stage 1 baseline

Stage 1 completed on 2026-12-27 in `867295e1f`. The implementation and
measurements below are changes over `4a864001d` on the MIR pipeline from
`df6d1ebee`. Stage 1 enabled no runtime instructions.

### Stage 1 numerical contract

Engine-private `MaterialNumericOperations.h` describes shape, fold eligibility
and uniform eligibility once per arithmetic opcode. `MaterialProgramSignatures.cpp`
uses that shape for input validation. The shared evaluator consumes validated
float lanes without accessing MIR. `MaterialValueBuilder.cpp` owns literal
discovery, legal stages, simplification, diagnostics and interning. Moving
arithmetic did not widen folding. In particular, ordinary literal Add and
Multiply did not previously fold in this emitter. Keep the 4,096 node,
16,384 link, 64 MIR depth and 16 function call depth limits independent of
eventual CPU instruction count.

| First uniform subset | Inputs and result | Reference policy |
| --- | --- | --- |
| Numeric parameter, literal | float1–4, same width | Finite inputs. Literals alone do not request a runtime load. |
| Make, splat, swizzle | 2–4 scalars, one scalar or one vector respectively | Existing MIR signatures own construction and valid component selection. Splat repeats the source lane. |
| Negate, one-minus, absolute, saturate | One float1–4, same width | Componentwise, saturate clamps to [0, 1]. Preserve signed zero where arithmetic defines it. |
| Add, subtract, multiply, minimum, maximum | Two equal float1–4, same width | Expand broadcasts explicitly before arithmetic. |
| Lerp | Two equal float1–4, scalar or matching weight | Expand scalar weight, compute A + weight × (B − A) per lane. |
| Dot, cross | Two matching float1–4 to scalar, or two float3 to float3 | Accumulate dot in lane order. Cross preserves handedness. Both also fold. |

Only validated finite inputs may enter the kernel. Check every computed
output for finiteness before publication. Invalid literal math retains
source diagnostics. The proxy must reject failed results until corrected.
Stage 3 added the interpreter and its publication gate. Keep other dynamic
operators on GPU. Round folds with floor(x + 0.5), while Slang uses round.
Scalar normalize retains the existing unit simplification where legal.
Float3 normalization uses the GPU safe-length guard. Pow folds to zero at
or below 2.980233e-8. Neither those rules nor literal fmod support authorize
dynamic CPU evaluation. Reference tests use exact binary fractions for
lane operations, reductions, half ties and threshold probes. Vulkan RGBA16F
readback uses 0.002 absolute tolerance per channel. Replaced the aggregate
intrinsic spelling checklist with numeric references, retaining deterministic
generation, real compilation, validation and invalid-domain diagnostics.

### Stage 1 ownership audit

- Surface `NumericUniformRefresh` builds a scalar or a 32-add chain feeding
  roughness and metallic. `PostProcessFadeTestSupport.h` authors
  Input0.rgb + Amount × Tint.rgb for emissive. Both pass through the value
  builder, selected roots and `MaterialProgramCompiler`. Active parameters
  currently produce one sorted field each in `MaterialCompiledLayout`.
  `MaterialProgramGenerator` reads numeric Value slots and emits arithmetic.
  Scene reads and texture samples stay on GPU.
- `MaterialExpressionSnapshot`, `MaterialCompilationOutput`,
  `MaterialShaderCompilation`, `MaterialShaderMap` and `MaterialCookedProgram`
  cover capture, entry dependencies, admission, owner compatibility, size
  accounting and cooked sequences. Replace positional reconstruction and
  equality together. Current limits include 128 declarations/references,
  256 serialized render fields, 64 resources, a 16-byte header and a 16 KiB
  payload ceiling subject to target buffer, sampler and stage limits.
- `MaterialInterface`, `MaterialInstance` and `MaterialUpdateContext` resolve
  and publish indices. `MaterialRenderProxy` validates writes and invalidates
  the cache. `MaterialRenderRepresentation` packs inputs. `MaterialRenderTypes`
  and Renderer `SurfaceMaterial` publish the buffer and texture/sampler
  table. `MaterialBindingSchema` and `MaterialShader` validate bindings.
  `MeshPassProcessor` and `PostProcessPasses` consume cached ranges.
  `PostProcessMaterial` separately binds scene inputs. Preserve collection
  layout and world lifetime in `MaterialParameterCollection`,
  `MaterialCollectionBinding` and Renderer `Scene`.
- Stage 2 fixture migrations include `ProxyPublicationAndResolveBaseline`,
  `MaterialUniformTestSupport.h`, representation, instance, graph persistence,
  lifecycle, rendering, directional shadow and Metal consumers. Stage 2 moved
  the distinct-ID rejection forward from Stage 3. Stage 4 removed the
  entry parameter ID lists. No new public API or derived format in Stage 1.
  Compiler 31, generator 42, adapter 28, key v5, pass 39, bindings 7 and
  cooked schema 10 remained valid through Stage 1.

### Stage 1 measurements and validation

MSVC Win64-Debug-DurinEditor, i7-14700KF, RTX 3090 driver 616.64, Vulkan.
Before extracting arithmetic, two separate processes per case ran eight
warm-ups and 100 samples. Values below are median/p95 microseconds at
sorted indices 50 and 95. Each sample alternates inputs, flushes outside
the measured regions and immediately repeats the render-thread evaluation
with clean inputs. Game-thread time includes resolving and enqueuing edits.
No ShaderBuild events occurred during the edit loops.

| Workload | Inputs / payload bytes | Game thread, runs 1 and 2 | Render refresh, runs 1 and 2 | Clean repeat, runs 1 and 2 |
| --- | --- | --- | --- | --- |
| Direct scalar | 1 / 32 | 136.7/171.9, 139/166.9 | 3.3/6.4, 3.6/6.5 | 0.1/0.2, 0.1/0.2 |
| Shared chain | 2 / 48 | 130.9/161.4, 132.1/164.7 | 2.3/6.4, 2.5/6.6 | 0.1/0.2, 0.1/0.2 |
| Two edits batched | 2 / 48 | 179.7/377.2, 180.7/260 | 3.1/8.7, 3/7.3 | 0.1/0.4, 0.1/0.4 |
| Chain × 32 instances, total | 2 / 48 each | 4112.9/4446.5, 4133.2/4464.1 | 38.9/54.2, 36/44.1 | 1.1/1.2, 1.1/1.2 |
| Texture replacement | 1 / 16 | 168/223.3, 181.5/232.8 | 2.5/6.8, 5.3/6.9 | 0.1/0.2, 0.1/0.2 |

Direct, chain and texture cases respectively generated 3,227, 4,143 and
3,319 Slang bytes. Estimated retained map bytes in the first run were
149,100, 150,998 and 151,348. No program scratch, opcodes or output packing
exist yet. Windows allocation sampling was unavailable. Clean CPU evaluation
is measured separately from actual draw cost.

With `DURIN_MATERIAL_NUMERIC_TIMING=1`, `MaterialSceneTexturesVulkanTests`
uses an 8×8 scene source and a single 4×4 fullscreen draw. Three inputs
occupy 64 bytes. One evaluation and one uniform range creation per sample
took 6/11.1 and 3.2/3.6 µs in run 1, 5.7/10.1 and 3.2/3.5 in run 2.
GPU timestamps around graph execution measured 7.584/8.480 and 7.744/8.960
µs. Readback is outside the query. The CPU upload metric measures range
creation only. GPU readbacks verify the alternating 0.5/0.875 scales and,
in final coverage, parameterized cross and dot against the scalar triple
product. The latter case is outside the timed corpus.

Local evidence in `Build/PS1-{cpu,gpu}{1,2}.csv` and matching logs.
Two interrupted stdout lines were rejoined at the thread shutdown messages.
The final CPU fixture writes CSV directly. All sample indices were checked.
Final isolated rechecks in `PS1-new*.csv` and `PS1-repeat*.csv` showed
variable CPU scheduling costs even after repeating without dispatch replay.
Repeat GPU medians were 7.968 and 7.712 µs. Use these as diagnostic data
only. Exclusive host access was not established. Repeat under controlled
conditions before making a performance claim in Stage 7.

`Build/PS1-final.log` records 313 passes across `MaterialCompilerTests`,
`MaterialFunctionTests`, `MaterialRuntimeTests`, `MaterialRenderingVulkanTests`,
`MaterialSceneTexturesVulkanTests`, `MaterialSceneVulkanTests`,
`PostProcessVulkanTests` and `MaterialQualificationTests`. One opt-in dispatch
case skipped there. The final compiler and both affected rendering targets
passed all 167 cases including that replay (`PS1-recheck.log` and 432 rows
in `PS1Dispatch.csv`). The changed qualification case passed twice per
recheck. Other cases retain the same production and fixture inputs.
314 distinct cases passed. Game, Metal and full Cook replay remain outside
this stage.

## Goal

Move calculations that depend only on numeric material parameters and
literals out of vertex and pixel shaders. Evaluate them when an instance
needs fresh uniforms. Preserve dynamic edits, default resolution, resource
lifetime, fallback, stage legality and rendered results in Editor and Game.

For `Sample(UV) * (Tint * Intensity + Bias)`, given three numeric parameters
and no other uses, load three inputs, compute one shared result and expose
one vector to the GPU. Sampling and the final multiply stay on the GPU.
For `Tint` alone, load directly into output storage with zero arithmetic or
copy instructions. A literal-only expression needs no parameter load.

## Architecture and scope

Use UE 5.8.2 MIR and Preshader2 as the reference. In UE's Engine module,
`MaterialIREmitter.cpp` marks eligible operators, `MaterialIRValueAnalyzer.cpp`
identifies outputs and temporaries, `MaterialIRPreshader.cpp` assigns storage,
`MaterialIRToHLSLTranslator.cpp` reads the outputs and
`MaterialUniformExpressions.cpp` loads inputs and runs `Preshader2.cpp`.
Keep Durin's immutable module and use translation-local analysis indexed
by MIR value. The following names describe responsibilities.

| Owner | Data and lifetime |
| --- | --- |
| Engine material compiler | Validate MIR and selected stage use, classify live values, find CPU/GPU boundaries, lower one shared instruction stream, and assign output locations. Discard MIR mappings, use counts and virtual registers after translation. |
| Engine material runtime | Store one immutable program in `FMaterialCompilationOutput::UniformExpressionSet` on the ShaderMap. Own numeric declarations, loads, literals, typed instructions, storage bounds, GPU layout, resource bindings and collection schemas. Cook this same product. |
| Material interface and instances | Resolve inherited defaults and overrides on the game thread. Publish typed numeric and texture inputs for the selected map. Keep per-owner values and asset references out of shared program data. |
| Render proxy | Own render-thread inputs and the per-proxy evaluation cache. Evaluate into bounded scratch and output storage, resolve resources and publish the RHI buffer using the existing deferred update lifecycle. Draws retain published ranges. |
| Renderer, RHI and ShaderBuild | Consume the GPU binding contract and generated shaders. Keep CPU instruction interpretation in Engine. ShaderBuild caches GPU jobs by their actual inputs. |

Use separate numeric input indices, resource indices, scratch addresses and
output component offsets. Keep one physical description of the output region.
A load targets an output or scratch location. A value needed by both CPU
and GPU can be read from its output. Constants can be instruction operands.
Use a linear, typed register program with bounded operands and no control
flow. Start with float through float4. Use deterministic component packing
within float4 slots and reuse dead scratch space. Keep the existing reserved
header separate from numeric outputs.

Exclude texture sampling, derivatives, scene reads, custom data, primitive,
view, time and world collection values from CPU evaluation. Collections retain
their independently published buffers. Defer texture metadata operations,
LWC, cross-slot aliases, a compact vertex-only buffer, bytecode compression,
JIT and parallel or incremental evaluation. Do not add a legacy interpreter,
direct-packing switch, mutable MIR copy, graph digest, independent Preshader
cache, or prior-map recovery path.

### Delivery rules

- Each stage depends on the preceding stage and leaves an executable path.
  Migrate producers, serialization, admission, consumers and fixtures together
  when a representation changes. Stage 6 verifies integration across owners.
  Never ship a reader that silently treats missing instructions as direct loads.
- Check every project in `Durin.dworkspace`, including Engine plugins, Sandbox
  and native fixtures. Update compiler/map producer versions when semantics
  change, generator and binding/pass versions when GPU contracts change and
  cooked schema when serialized data changes. Review adapter and derived
  product keys at the same boundary. Reject stale products and regenerate
  affected data. Keep authored assets readable. No old derived-format reader.
- Follow [build](../../../Agents/BuildAndRun.md) and [test](../../../Agents/Testing.md)
  guidance. Select affected owners and consumers from the registry. Use the
  matrix below for cross-stage evidence. Record decisions, versions, tested
  revision, changed inputs, checks, skips and outstanding gates in Current
  Status with each implementation commit. Update owning docs as rules land.

## Implementation Stages

### Stage 1: Establish numerical semantics and a reference corpus

**Outcome** — Establish which expressions can move to the CPU and how to
detect changes in results, update cost and GPU work.

- [x] Trace `MaterialValueBuilder.cpp`, `MaterialProgramGenerator.cpp`,
  `MaterialCompiledLayout.cpp`, `MaterialRenderRepresentation.cpp` and
  `MaterialRenderProxy.cpp` through one authored surface and one post-process
  material. Inventory direct layout users, tests, serializers, limits, map
  admission, blend compatibility and all shader binding consumers.
- [x] Define one table of allowed types, arity, scalar broadcast, result width
  and exceptional-value policy. Extract shared pure arithmetic from
  `TryFoldOperator` for folding and CPU execution. Keep eligibility, folding
  decisions and diagnostics with their owners. Preserve existing literal
  folding and resource budgets.
- [x] Start with parameters, constants, splat, swizzle, composition, add,
  subtract, multiply, negate, one-minus, abs, min, max, saturate, dot, cross
  and lerp where supported by MIR. Require defined lane and rounding behavior.
  Keep divide, fmod, round, normalize, pow and other unproven operations on
  GPU. Cover half-way rounding, signed zero, scalar/vector normalization,
  pow thresholds, overflow and invalid inputs. Reject non-finite parameters
  and failed evaluations without publishing partial data.

**Retire or adjust**

- [x] Replace assertions that every dynamic arithmetic node appears in Slang
  with observable results and stage legality. Preserve actual compile errors,
  static branch pruning and exact/one-over MIR work tests. Do not add a
  second permanent evaluator or a production comparison mode.

**Acceptance**

- [x] Capture the matrix baseline before changing execution. Compare folded
  constants, parameterized GPU calculations and the shared CPU operations
  against independently specified values. Record tolerances per operation
  and render format. Leave unsupported operations explicitly GPU-only.
- [x] Exercise `MaterialCompilerTests`, `MaterialFunctionTests`,
  `MaterialRuntimeTests` and the reference render cases. Record current
  producer versions, input counts, payload sizes and update measurements.

### Stage 2: Separate parameter inputs from GPU storage

**Outcome** — Parameter edits address typed inputs. The compiler owns the
mapping from each live input to a load destination or resource binding.

- [x] Split `FUniformExpressionSet` into numeric declarations, texture
  declarations with dimensions and sampling requirements, numeric loads,
  physical output layout and collection schemas. Compile direct reads into
  loads immediately. Use the load table in `Evaluate` from this stage.
  Reuse this table in Stage 3. Keep collection layout construction independent.
- [x] Migrate `FMaterialInstanceParameterSet`, `FindParameterField`,
  `BuildMaterialRenderParameters`, full publication, delta updates, texture
  refresh and proxy validation to typed input indices. Rebind after parent,
  quality or map changes. Reject invalid, mistyped and stale updates. Preserve
  inherited defaults, dormant overrides, typed texture fallback and sampler
  changes. Distinguish missing required numeric input from a valid zero.
- [x] Make `HasCompatibleParameters` check declarations against the owner.
  Validate the compiled loads, resources and physical GPU layout together
  at production and cooked admission. Update binding schema, retained byte
  accounting, editor statistics and uniform size limits.

**Retire or adjust**

- [x] Remove positional equality between `ActiveParameters` and
  `Layout.Fields`, numeric field keys on GPU slots and reconstruction of a
  map layout from parameter declarations in `ValidateMaterialShaderMap`.
  Remove the material use of `CompileMaterialLayout(ActiveParameters)`.
  Preserve the independent collection contract.
- [x] Delete the layout-only overload in `MaterialUniformTestSupport.h`
  and manual map fabrication in `MaterialQualificationTests`. Migrate
  `EvaluatesValuesIntoCompactSlots`, `CompiledLayoutPreservesTypedValuesAndSampling`,
  proxy rebind, instance, graph, shadow and backend fixtures to compiled
  loads and typed input lookup. Keep explicit ABI checks in layout tests.

**Acceptance**

- [x] Direct parameters, empty programs, numeric-only and mixed texture
  materials render correctly. Reordering inputs or changing an output offset
  cannot redirect an override. Test sparse resource fallback, invalid loads,
  payload bounds, limits, replacement and recovery in runtime, compiler,
  scene Vulkan and Cook suites. No material numeric edit uses a GPU offset.

### Stage 3: Execute one bounded program per uniform refresh

**Outcome** — The same runtime evaluates direct loads and computed outputs
without MIR, DObjects, shader compilation or editor dependencies.

- [x] Add constants, typed linear instructions and output/scratch bounds to
  the load table. Implement the interpreter using Stage 1 operations. Load
  inputs once, execute in order and publish only the output region. Use a
  fresh or exclusively borrowed scratch region for each evaluation.
- [x] Define independent limits for input counts, constants, instructions,
  scratch, output and serialized bytes. Validate counts before allocation,
  checked address arithmetic, opcode/type/arity, operand initialization,
  legal lane access, overlap rules and complete output writes. Use one
  structural validator for compilation and cooked admission. Initialize
  padding deterministically. Never expose scratch to RHI.
- [x] Make CPU cache validity explicitly follow the accepted program and
  input invalidation. Keep RHI publication success separate. Invalidate
  before replacement, preserve outstanding draw lifetimes and allow retry
  after correction. Keep the Stage 2 same-ID mixing rule when computed
  programs become reachable.

**Retire or adjust**

- [x] Remove layout-address checks as proof of CPU evaluation. Stage 2
  already moved numeric writes into load evaluation and removed the
  cross-map blend shortcut. Preserve domain and readiness checks. Replace pointer
  and byte-offset assertions with behavior under equal layouts, different
  programs and failed evaluation.

**Acceptance**

- [x] Test hand-authored instruction records at the interpreter boundary
  and compiler-produced direct loads through the real proxy. Direct reads
  execute zero instructions and use no scratch. Test broadcast, swizzles,
  mixed widths, independent simultaneous instances and deterministic output.
- [x] Corrupt each record class, exceed each bound and truncate cooked
  streams. Reject before use. Verify no partial publication, stale output
  or borrowed scratch survives failure. Build the Game consumer to catch
  accidental compiler or editor linkage.

### Stage 4: Extract live uniform subgraphs and switch shader reads

**Outcome** — The first computed program works end to end. Each selected
shader reads its CPU results and emits only its remaining GPU work.

- [x] Extend `AnalyzeMaterialEvaluation` with translation-local facts for
  supported uniform computation and numeric parameter dependence. Analyze
  legal live uses after static selection and folding. Keep the original
  stage, domain, function, resource and interpolator checks authoritative.
  Do not classify every value legal in both stages as CPU-evaluable.
- [x] Mark eligible parameter-dependent values consumed by shader roots
  or GPU operations as outputs. Track internal temporaries separately.
  Treat unsupported operations as local boundaries. Preserve literal
  operands for GPU users. Handle a value used as both CPU input and GPU
  output and a shared value reached from multiple entries or stages.
- [x] Lower the union of selected uses once in dependency order using MIR
  value identity. Allocate deterministic locations, initially allowing
  simple whole-slot allocation. Generate per-entry and inspection Slang
  from the same location mapping. Stop GPU traversal at output reads.
  Keep resource and collection requirements for the actual entry.
- [x] Update `MaterialBindingSchema.cpp`, stage reflection validation and
  shader declarations together. Separate logical active inputs from GPU
  dependencies. Count the original live MIR independently of emitted GPU
  nodes. Cook only what the runtime consumes.

**Retire or adjust**

- [x] Remove the generator's raw numeric parameter lookup by field ID and
  unconditional emission of CPU-only nodes. Remove persisted
  `Requirements.ParameterIDs`, serialization, validation and size accounting
  after deriving resource uses directly. Retain input dependencies only
  where compilation or diagnostics consume them.
- [x] Replace `MaterialCompilerTests` assertions on exact numeric ID lists,
  list corruption and `Material.ValueN` text with checks on selected roots,
  output reads, resource indices, generated arithmetic and malformed real
  contracts. Keep stage isolation, diagnostics and reload tests.

**Acceptance**

- [x] The goal example has three numeric loads, two arithmetic operations
  and one GPU vector output. No duplicate CPU arithmetic appears in Slang.
  A direct parameter has no instructions. Literal-only and unreachable
  branches add no loads. A supported child under a GPU-only parent still
  moves to CPU. Test shared vertex and pixel use, a pixel-only parameter,
  WPO, shadow masking, post-process and collection-dependent arithmetic.
- [x] Compare actual GPU readback and CPU results with Stage 1 references.
  Verify inspection, synchronous compilation, queued compilation and Cook
  agree. Dynamic numeric changes submit zero shader jobs.

### Stage 5: Pack outputs and reuse temporary storage

**Outcome** — The physical layout reflects GPU consumption. CPU scratch
tracks overlapping lifetimes and remains outside retained instance data.

- [x] Allocate contiguous lanes within float4 slots in deterministic order.
  Share a location across entries. Point direct loads at final locations
  when possible. Add safe contiguous swizzle aliases where they remove a
  copy. Keep explicit instructions for permutations that require them.
- [x] Compute last reads and reuse dead scratch ranges. Account for bulk
  parameter loads before the first instruction and values consumed after
  their first output use. Keep final outputs live through publication.
  Resolve virtual registers to physical addresses once during compilation.
- [x] Feed the same offsets to the interpreter and Slang scalar/vector
  reads. Derive buffer size, reflection and limits from actual packed
  storage including header and padding. Keep GPU job keys independent of
  CPU-only opcodes and parameter values.

**Retire or adjust**

- [x] Delete whole-slot allocation for every numeric value and any interim
  one-register-per-value allocator. Remove tests fixing slot numbers by
  declaration order, temporary addresses or instruction ordering unrelated
  to semantics. Retain explicit packing, alignment and determinism tests.

**Acceptance**

- [x] Four scalar outputs fit one float4 beyond the header. Verify mixed
  widths, lane boundaries, aliases, fan-out, loads live across instructions,
  long chains, exact/one-over byte limits and a value shared by VS and PS.
  A disjoint-lifetime chain reuses scratch. No reads observe overwritten
  operands, padding or uninitialized memory.
- [x] Compare independent compilations for deterministic program and GPU
  layout. Render packed cases on Vulkan. Compare buffer and scratch sizes,
  instruction counts, compiler cost and update cost with Stages 1 and 4.
  Investigate regressions before proceeding.

### Stage 6: Verify publication, blending, cache reuse and Cook replay

**Outcome** — Final program semantics survive owner changes, reload and
serialization. Runtime updates reuse valid GPU products independently of
CPU calculations.

- [x] Audit `MaterialInterface`, `MaterialUpdateContext`, `MaterialRenderProxy`
  and `FUniformExpressionCache` together. Coalesce deferred requests, skip
  unchanged values, evaluate the full program once on fresh demand and
  reuse clean results. Separate resource refresh from numeric evaluation
  where lifetimes allow. Preserve scene invalidation, depth eligibility,
  queued draw retirement, texture fences, shutdown and fallback.
- [x] Blend resolved numeric inputs before evaluating the destination MID
  in `PostProcessSettings.cpp`. Exercise different programs with identical
  GPU code and layout. Confirm pinned previews and active quality changes
  select the correct program and parameter bindings.
- [x] Audit `MaterialCookedProgram.cpp`, map compatibility, admission,
  program ownership, serialization bounds, retained bytes and all producer
  revisions. Export a fresh cooked corpus with static selection, inherited
  values, computed outputs, texture and sampler overrides. Load it in Game
  and change inputs after load without constructing MIR.
- [x] Exercise two different authored programs using add and multiply with
  identical GPU interfaces and generated sources. Trace ShaderBuild jobs
  independently of map identity. Verify source or binding changes invalidate
  affected GPU jobs and static edits select a fresh map when required.

**Retire or adjust**

- [x] Remove remaining field-index adapters, duplicate evaluation state,
  stale map reuse and tests requiring GPU recompilation for CPU-only edits.
  Replace shifted-field assertions in `RecompiledParentRebindsDynamicOverrideToShiftedField`
  with correct override resolution across input changes. Extend
  `NonFiniteUniformFailsEvaluationUntilCorrected` to computed failure.
  Keep missing/corrupt stage rejection and resource lifetime tests.

**Acceptance**

- [x] No evaluation on repeated clean draws. Multiple edits before one
  deferred refresh publish the latest inputs once. No shader jobs on
  dynamic edits. Distinct CPU programs cannot share evaluated values or
  mix across maps even when ShaderBuild reuses identical GPU products.
  A nonlinear blend such as squaring an input interpolated from 0 to 1
  at weight 0.5 yields 0.25.
- [x] Execute the [Cook replay](../../../Runtime/Rendering/Materials/MaterialSystem.md#cook-and-compatibility).
  Verify Vulkan colors before and after Game edits, malformed instructions,
  stale schema, missing resources, fallback and recovery. Confirm Game
  evaluation needs neither authored graph traversal nor a shader compiler.

### Stage 7: Qualify the complete pipeline and close the migration

**Outcome** — One compiled uniform evaluation path serves Editor and Game,
with measured costs and documented ownership.

- [x] Audit Engine, plugins, Sandbox, tests and guidance for retired APIs,
  layout-only construction, alternate interpreters, per-entry input lists,
  stale format readers and hidden retained MIR. Trace one numeric and one
  texture edit from authoring to rendered Game output. Reconcile compiler,
  generator, adapter, pass, binding and cooked versions with actual changes.
- [x] Update [expression building](../../../Runtime/Rendering/Materials/MaterialExpressionBuilding.md),
  [material lifecycle and Cook](../../../Runtime/Rendering/Materials/MaterialSystem.md),
  [shader stages](../../../Runtime/Rendering/Materials/MaterialShaderStages.md),
  [vertex evaluation](../../../Runtime/Rendering/Materials/MaterialVertexEvaluation.md),
  [post-process composition](../../../Runtime/Rendering/Materials/MaterialSceneInputs.md#volume-and-camera-composition)
  and [editor inspection](../../../Editor/Architecture/Materials/MaterialEditorLifecycle.md).
  Document numerical policy, supported operations, bounds and resource
  ownership in the runtime domain. Distinguish input, instruction, output
  and scratch statistics in diagnostics.

**Retire or adjust**

- [x] Remove transitional fixtures, baseline-only production probes and
  comparisons tied to obsolete source spelling or raw input slots. Keep
  independent reference results and focused malformed-product tests.
  Ensure test helpers use production compilation for end-to-end cases.

**Acceptance**

- [x] Complete the matrix on final relevant inputs. Reuse recorded evidence
  under [test guidance](../../../Agents/Testing.md#choose-execution). Cover enabled
  native consumers of shared APIs and uncovered Sandbox binaries because
  proxy publication, shader binding and package loading cross module and
  preset boundaries. Resolve regressions and document remaining platform
  coverage. Keep required unavailable runs open.
- [x] Publish a baseline/final comparison, explain cost changes and record
  reproducible evidence. Validate changed documents and all plans including
  archives. Close only passed checks, mark the plan completed and leave
  physical archival to the normal archive cycle.

## Qualification matrix

Use Stage 1 to freeze the corpus, expected results and measurement settings.
Repeat affected rows as each owner changes. Stage 7 requires the complete
applicable matrix. Names below identify existing targets. Confirm current
registration and add new cases to the appropriate owner suites.

| Scenario | Evidence and coverage |
| --- | --- |
| Numeric semantics and compilation | `MaterialCompilerTests`, `MaterialFunctionTests`, `MaterialRuntimeTests`. Direct scalar/vector, mixed width, constant-only, nested functions, shared fan-out, long chain, maximum graph, disabled branch, mixed CPU/GPU, invalid types and exact/one-over limits. Check against independent math and GPU references. |
| Parameter publication and lifetime | `MaterialCompileLifecycleTests`, `MaterialCompileShutdownTests`, `MaterialEditorInteractionTests`, `MaterialSceneVulkanTests`. Parent and quality changes, queued replacements, instance isolation, failed updates, recovery, owner release and no stale preview. |
| GPU ABI and actual draws | `MaterialRenderingVulkanTests`, `MaterialSceneTexturesVulkanTests`, `PostProcessVulkanTests`, `StaticMeshRenderPreparationVulkanTests`, `WaterSurfaceRenderingVulkanTests` and affected shadow tests. Read back surface, WPO, mask, blended post-process and texture cases. Check independent collection updates with `MaterialCollectionRenderQualificationTests`. |
| Job reuse and invalidation | `MaterialShaderReloadTests`, `RenderShaderBuilderTests`, `RenderShaderCacheTests`, `RenderShaderContractTests`. Isolate cold jobs, resident map, warm memory and fresh-process DDC. Count requests, backend builds and hits by entry. Check fallback and recovery after reload. |
| Cook to Game | `MaterialCookTests` exports the corpus. `MaterialGamePreparationTests` and `MaterialCookGameDrawTests` on Win64-Debug-DurinGame verify runtime independence, mutated streams, stale producer rejection and rendered overrides. Build the Sandbox tools and Game receipt needed for fresh Cook data. |
| Cost and scaling | Extend `MaterialQualificationTests` with direct loads, a large uniform chain, shared outputs, many instances, texture-only changes, one update per frame, batched edits and repeated clean draws. Retain `WarmInputTiming` as a separate compilation check. |

Windows MSVC Debug Editor and Game with Vulkan are the required end-to-end
lane. Migrate shared Metal fixtures with the API changes. Record macOS/Metal
results when available and disclose unavailable platform coverage separately.
Do not count initialization failures as passes.

### Measurement and handoff

- Record source revision, preset, hardware, driver, backend, corpus, scene,
  resolution, instance and draw counts, update frequency and cache state.
  Follow [performance qualification](../../../Development/Build/NativeTestQualification.md#performance-qualification-and-concurrent-agents).
  Use the same quiet lane, two independent processes, eight warm-ups and
  100 measured samples per steady-state workload. Report median and p95,
  keep cold first-use data separate and repeat noisy comparisons.
- Measure game-thread resolution, render-thread evaluation, buffer upload
  and GPU pass time separately. Record evaluation and upload counts, CPU
  allocations, peak scratch, retained map/instance bytes, output bytes,
  instruction and load counts, Slang size and shader jobs. Mark quantities
  absent from the baseline as inapplicable. Do not infer GPU speedups from
  source size or count compilation latency as parameter update time.
- Store raw samples and logs under ignored `Build/` or CI artifacts. Record
  retrievable locations and concise results here. Investigate repeatable
  regressions against run-to-run variation, especially direct reads, clean
  draws and high-frequency edits. Document accepted tradeoffs and rationale
  before closure. Correctness, bounded storage and cache isolation are gates
  regardless of timing.
- Use this plan's exact path and the implemented stage heading as the
  `Plan` and `Stage` trailers for each implementation commit.
