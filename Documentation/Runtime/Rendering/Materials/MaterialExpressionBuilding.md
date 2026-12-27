# Material Expression Building

Summary: Material expressions register outputs through an emitter; graph builders own traversal, invocation caches, validation, and detached result publication.
Modules: Engine

Last reviewed: 2026-12-28

## Header ownership

Engine owns both reflected expression types and material compilation.
Game retains class registration, input descriptions and the custom-output
descriptors needed for cooked shader selection. The same boundary applies
to Water plugin nodes. `DURIN_WITH_EDITORONLY_DATA` controls authored graph
storage. `DURIN_WITH_EDITOR` controls the Build virtual interface and all
overrides, graph capture, MIR definitions and algorithms, Preshader lowering,
source generation and translation. Keep the guard on both declarations and
implementations when adding an expression. Put shared pin descriptions and
registration outside the compiler implementation.

Game preparation reads cooked ShaderMaps directly. Editor may select the
same path through asset payload policy. The runtime executes admitted
Preshader instructions without a graph builder, preview compiler or source
reload subscription. See [shader stage selection](MaterialShaderStages.md)
for the shared product and permutation contracts.

`MaterialExpressionIO.h` declares graph connections, numeric defaults, attribute
bindings, and material output types. `MaterialExpression.h` declares the expression
base and reflected collection. Small related nodes share focused family headers,
including `MaterialExpressionArithmetic.h`, `MaterialExpressionVector.h`, and
`MaterialExpressionScene.h`. Parameter bases, function calls, and the material
output retain dedicated headers. Each reflected header owns its corresponding
generated files; node-specific auxiliary records remain with their owning family.

`Material.h` and `MaterialFunction.h` include the expression foundation rather
than the concrete node inventory. Sources that create, cast, or access a concrete
node include its declaring header directly. Reflection type names, authored
properties, and graph ownership do not depend on this header partition.

## Expression emission

The material intermediate layer lives in `Durin::MIR`. An `FExpressionValue`
carries a borrowed value reference, a static boolean or a borrowed collection of
property values during expression building. `GetRef()` returns an empty
reference for outputs without a material value. `ResolveValue` requires an
emitted value. `ResolveAttributes` requires an attribute collection. Function
ports apply type and stage constraints at the consumer. The first diagnostic
records a build failure.

An `FModule` is a shared handle to frozen roots and address-stable values. Constants and parameters derive
directly from `FValue`. Instructions derive from `FInstruction` and store
their own ordered arguments. `FExternal` has one argument for UVChannel
and none for inputs such as time. `FShaderFunctionCall` owns the detached
function definition and the arguments for this invocation.

`As<T>()` checks the kind before returning a concrete value. `Visit` covers
all kinds. `GetUses()` enumerates only the supplied operands, in signature
order. The builder checks operand references and stores module indices
before publishing the value. A signature rejects excess capacity, missing
operands and extra operands before any slot is accessed. Published indices
resolve only against earlier values in the same module. Emission checks the
indices before following them. Graph walks and local value hashing use this same
order. `FValueList::IndexOf` checks both the stored ordinal and the address
at that ordinal. Values from another module cannot supply references even
when both lists use the same ordinal. Neither the address nor the storage
ordinal is part of a persisted shader map key.

`FModuleBuilder` constructs accepted values in a monotonic arena. The
pointer index can grow without moving values. `Freeze` consumes the builder,
captures the domain and both root tables by value, and transfers the arena
to the module. No mutable root reference points into the frozen tables.
Capture, workers and translation share that storage. Per-entry selection
belongs to analysis. A request can outlive the authored objects. Shader jobs
receive generated source and the effective compilation environment. Neither
the finished shader map nor the shader cache retains the MIR arena.

On abort or last release the index supplies the list of objects to destroy
before the arena frees its pages. The retained estimate includes reserved
arena bytes, index and root capacities, parameter names and native function
bodies, parameter types and identities. A map holding translation includes
that estimate once, irrespective of the number of entries.

Request admission checks the configuration and producer versions.
`MIR::Validate` checks detached inputs against explicit parameter declarations,
including unused values. Entry analysis requires a registered shader map
layout. Preparation walks the selected roots, builds the active binding layout
and computes [program and map identities](MaterialSystem.md). Reflected
expression descriptions supply the editor with creation and pin shapes.

The build session owns immutable property value collections shared by parent
and child invocations. Values borrow these collections until the session ends.
Creation validates property types and stages once. Functions and Get reuse the
same collection. Set forwards its prototype when no override is connected. Surface finalization publishes the
selected property roots. Entry analysis and source generation consume the same
root representation for both material output modes.

`DMaterialExpression::Build(MIR::FEmitter&) const` builds a node and registers
each output with `Output(Index, Value)`. Single-output nodes use `Output(0, Value)`.
Only nonnegative slots and valid values are published. A later valid write
replaces the previous value at that index.

A function indexes input and output terminals by port GUID while deriving
its signature. Graph replacement refreshes
this private index even when the signature stays the same. Calls and previews
use it to resolve terminals. Expansion checks the requested output binding against
the resolved terminal and reads its value in the child invocation. The terminal uses its own port for casts and stage constraints.
The virtual interface has no default arguments or output-selection
state. Expressions may use the emitter only during their Build call.

Native expressions pass a `MIR::FShaderFunctionCall` containing the definition
and a separate span of operand references to `FEmitter::Emit`. Define a pure Slang body in the owning module
with numeric parameters named `arg0`, `arg1`, etc. Supply up to 16 numeric
inputs as explicit MIR operands. Functions may read pass resources already
visible to the stage. Shader reflection selects the bindings.
Keep imports, preprocessor directives, binding declarations and side effects
out of the body. Only trusted
native code supplies source. For a file-backed body, declare the plugin virtual
path through `GetShaderFunctionSource` and pass it to `CallShaderFunctionFile`.
The material records the source digest before shader map lookup. Capture copies
the body for detached translation and shader reload tracks the virtual file.
Cooked draws use compiled stages without reading source files.

Parameters and the return value must be Float through Float4. The emitter
requires exact argument widths and intersects operand stages with the
declared stages. Swizzle a packed result to share one call across output
pins. The source bytes, parameter types, return type and stage mask determine
the function identity. Each generated source includes one definition per
reachable identity. Each consuming stage evaluates its own call.

Numeric nodes register output zero. Texture sampling nodes emit a single sample
and register its RGBA, RGB, and scalar channels; sample parameters also register
the texture resource at index seven. Retired index six remains invalid.
A texture parameter records its normal decoding requirement on the resource
value. Function ports forward that value unchanged. For 2D normal textures,
only the RGB output emits DecodeNormalRG. RGBA and scalar outputs remain raw.
The build discards the flag with the expression values.
Texture2D sample expressions select `EMaterialTextureReadMode`: Implicit,
Level, Bias or Grad. MIR records the selection in `FTextureRead`; resource and
Float2 coordinates precede the selected scalar LOD/Bias or Float2 DDX/DDY
operands. Level supports Vertex and Pixel; Implicit, Bias and Grad are Pixel-only.
Every selected operand participates in stage intersection and type validation.
Unused optional operands retain authoring state but are absent from detached MIR
and its resource closure. The generated Shader uses Sample, SampleLevel,
SampleBias or SampleGrad with the existing material-owned sampler. Normal RGB
decoding retains its existing Pixel/Tangent semantics; raw sampled channels may
feed vertex displacement through Level. Editor mode changes use the shared
ReplaceExpression transaction and preserve inactive defaults and wiring.

Surface extraction registers every enabled attribute.
Collection expressions resolve one numeric declaration from a referenced
`DMaterialParameterCollection` and emit its typed collection-read node. Expansion
through a function uses the same invocation boundary and contributes that
collection to the caller's closure.

Each numeric MIR value carries its shape and legal shader stages. Operators
validate input widths and intersect the stages of their operands. Surface Normal
interprets a pixel Float3 in tangent space. WPO interprets a vertex Float3 as a
world-space offset. Explicit interpolators bridge vertex inputs to pixel consumers.
See [vertex evaluation](MaterialVertexEvaluation.md).

The pure numeric language includes `Pow`, `Sqrt`, `Exp`, `Log`, `Floor`, `Ceil`,
`Round`, `Frac`, `Fmod`, `Step`, `SmoothStep`, and `Sign`. Their width and
broadcast rules are described under [numeric input ownership](#numeric-input-ownership).
`Dot` and `Distance` accept equal-width operands and produce a scalar.
`Length` produces a scalar, `Cross` takes two Float3 values, and `Reflect`
takes equal-width vectors. A constant axis and a vertex normal can feed the same
dot product.

Material World positions use [translated world space](../Scene/CameraRelativeRendering.md#material-positions).
World, camera and object positions are Float3 values available in both stages.
CameraVector produces a normalized world-space direction in the pixel stage.
VertexNormal provides the deformed world normal in the vertex stage.
ScreenPosition provides normalized viewport coordinates and ViewSize provides
the viewport dimensions. A pixel root can read VertexNormal through a
`VertexInterpolator`.

Vertex WorldPosition is pre-WPO; pixel WorldPosition is displaced and interpolated.

Transform Position interprets a Float3 as a point between Object, World,
and View. Transform Direction and Transform Normal accept exact Float3 values
for every ordered Object, World, View, and Tangent pair. Source and destination
must differ. The node interprets its input in the selected source space.
Positions use homogeneous point transforms, directions use homogeneous vector
transforms, and normals use inverse-transpose transforms followed by finite,
zero-safe normalization. Tangent conversions use the post-vertex-factory normal,
orthonormalized tangent, and handed bitangent supplied by the active mesh pass.

Compilation folds finite constant-only math and geometry subgraphs during
emission. A domain error, zero `Fmod` divisor, overflow, or non-finite folded
component is a source-located compiler error; it never publishes partial IR.
Zero-length `Length` and a zero normal in `Reflect` remain finite and deterministic.
Authored graphs can retain domain-invalid literal values for repair. Folding runs
when a preview or compiler build reaches the expression.

The MIR operation descriptor in `MaterialNumericOperations.h` declares
literal folding eligibility and an optional uniform opcode independently.
The builder folds eligible literals and owns source diagnostics. It leaves
dynamic parameters as typed reads even when their defaults are known.
After static selection and stage validation,
[translation](MaterialShaderStages.md) extracts eligible uniform operations.
For example, a literal power may fold while a parameter-dependent power
stays in the shader. The interpreter consumes admitted opcodes directly
and has no dependency on the MIR graph or builder. See the
[Preshader contract](MaterialSystem.md#preshader-evaluation) for numeric
rules, storage bounds and failures.

Static selection is resolved by the graph builder before entry analysis and
resource discovery. `DMaterialExpressionStaticBool` names one root declaration
by stable GUID. Starting from the base defaults, compilation applies enabled
instance overrides by parameter info in parent-to-child order, then sorts the
effective values by declaration GUID. The static boolean node resolves its
override once per invocation and publishes the resulting boolean. Each
`StaticSwitch` requests only the branch selected by that value. A disconnected
False or True branch resolves through its retained numeric value.
`QualitySwitch` selects Low or High and `FeatureLevelSwitch` selects
ES3_1, SM5, or SM6, with each node's Default input used when its exact input is
absent. Each switch forwards the selected value with its original numeric width.
The canvas shows the base declaration defaults at High quality and SM5. Other
compile environments can select branches of different widths. Static bool values never become MIR nodes, uniform fields, or dynamic
instance values.

Saving or replacing a graph checks storage and declarations without building MIR.
A build follows the selected switch input or its fallback. An unused connection,
constant, or cycle can remain in a draft until an output needs it. Compilation
restricts material roots to the requested shader entries.
Only expressions reached by the build contribute MIR nodes. The
quality, feature level, and sorted effective static-bool set are explicit
snapshot inputs. Equivalent stage requests can reuse ShaderBuild products.

## Class-associated authoring descriptions

`MaterialExpressionDescription.h` exposes immutable Engine class adapters through
`GetMaterialExpressionDescriptions()` and `FindMaterialExpressionDescription()`.
Concrete reflected classes opt into discovery with a creation name on the class
default object. The description caches menu text, visibility and texture sampling
metadata for enumeration and class lookup. It is initialized once after reflection
initialization and borrows class pointers for process lifetime. Descriptions
are nonserialized metadata and stay outside compiler worker inputs.

The catalog reads the creation name, description, category, and search keywords
from the expression class default. Expressions whose output width follows their
operands have one creation action per class. Dragging from a pin filters actions
by querying the first input on the class default. Menu tooltips query each
input for its catalog name and accepted types. After connection the graph queries the
instance's output. A component mask stores its selected channels and a texture
object parameter stores its resource dimension on the expression. The compiler walks expression objects and invokes their
`Build` methods to produce MIR.

The editor reads instance-dependent pins from authored state. Samples expose
multiple indexed outputs, collections resolve declaration types, functions use
live GUID ports, and attribute selections and bindings control instance pins.

The catalog reads input names from the class default object's `GetInputInfo`.
An input can supply a `CatalogAlias` to preserve distinct creation wording.
Graph pins display the instance's input name.

`VisitStoredInputs` enumerates an expression's stored connection fields. The
base expression records its fixed input addresses in reflected declaration order during
`PostInitProperties`. Indexed lookup, input count and traversal share that list. Make
uses material property indices, Set appends its stored overrides at sparse
property-based indices, and calls visit stored binding order. Signature ports
without a binding have no stored connection slot. For a fixed numeric connection,
`FindNumericInput` retrieves its retained constant from the same index. MIR and editor readers borrow the material's named numeric
fields through `GetNumericInputForProperty`. Make exposes its connection-only
fields through `GetExpressionInputForProperty`. The same accessor on the material
accepts both numeric properties and `MP_MaterialAttributes`. Compiler capture
selects live inputs using the domain, effective instance properties and root mode
before resolving dependencies. Both domains use the stored packed flag. Retained roots must still reference their own graph.
Whole-graph replacement and cross-owner duplication use owned `FMaterialRootInputs`.
Root commands stage only touched numeric fields, the packed link or the mode bit.
The read-only input description carries the connection, type, name and optional
numeric view for both live and detached root validation. Make, Set and Blend collect property indices
in definition order. Set alone resolves
the optional prototype and reuses inherited input indices. Get reads the
selected inputs directly from the constructed surface.
Blend Material Attributes uses a scalar Alpha with a fallback of zero when the
input is disconnected and has no enabled constant. It linearly interpolates the
Normal attribute, leaving normalization to final surface evaluation.
Historical comparisons store source IDs, selectors, flags and component values.
Dynamic attribute selectors and overrides retain their attribute GUIDs. Visitors borrow live inputs for the
current owning-thread operation. Editor commands, clipboard, and layout share
this contract without putting expression references into detached compilation.

## Numeric input ownership

`FMaterialExpressionInput::Expression` references an upstream expression in the same
asset. Its signed 32-bit `OutputIndex` selects the source output. A disconnected
input has an empty expression reference. Function calls keep port GUIDs in their
own output binding table. A consumer indexes that table, so renaming a port or
changing its display order preserves the connection. The editor resolves named
pin addresses against the source at the editing boundary. This follows the
ordinary connection contract of [UE FExpressionInput](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FExpressionInput?application_version=5.8).
Component Mask stores its input connection and four RGBA flags. It emits the
selected channels in RGBA order and reports an empty selection or a missing
source component. To repeat or reorder channels, connect individual mask outputs to Append Vector in the desired order. The compiler represents channel selection with MIR Swizzle.
UE also provides input names and per-input component masks.
Node and function port GUIDs survive graph reconstruction and duplication. Reflected
`FMaterialNumericInput` groups that `Connection` with `UseConstant` and a retained
float-array `Constant`. Most numeric expressions and sampling UVs use this storage. Material roots retain their enabled bit and fixed-width scalar, linear RGB or vector components. Resources and
aggregate Surface links remain identity-only; function port defaults and material
parameter defaults retain their separate ownership.

A connection takes precedence over either flag state. `ResolveNumericInput`
validates the retained default and returns the connected index unchanged.
The consuming instruction or cast checks its type. Switches check numeric
branches directly because they forward the selected index without emitting
an instruction. At fixed-width inputs
that admit implicit conversions, `CanValidCast` defines the accepted source
types and `FEmitter::ValidCast(Code, DestType)` emits the conversion or reports
a diagnostic. Following [UE ValidCast](https://dev.epicgames.com/documentation/unreal-engine/API/Runtime/Engine/FMaterialCompiler/ValidCast),
the operation preserves matching types, repeats a scalar to fill a vector,
and truncates trailing vector components. For example, a Float4 wired to
Emissive Color becomes an RGB swizzle in MIR. Expanding a Float2 or Float3
requires an explicit expression. Input-specific stage constraints still apply. Add, Subtract, Multiply, Divide, Minimum, Maximum, Power, Fmod and Step derive
their output from the wider operand. Each expression supplies its own disconnected
input defaults or requires a connection. MIR broadcasts a scalar or zero-pads
a shorter vector before applying the operator. The editor derives the output pin
from the same connections. OneMinus, Absolute, Saturate, Sine, Cosine, Sqrt, Exp, Log, Floor, Ceil, Round,
Frac, Sign and Normalize use the width of their single operand. Lerp, Clamp and SmoothStep also
derive the common width from their active operands. Lerp accepts a per-component
Alpha and expands a scalar weight to the common width in MIR.
A disabled Clamp bound retains its connection and contributes no width.
Reflect requires two vectors of equal width and expands an unconnected scalar
default to the peer width. With two scalar defaults it uses Float2. Primitive and
instance custom-data reads declare one to four consecutive channels using
`ComponentCount`. Authored connections retain their original source
and output index.

Broken or incompatible connections report diagnostics. A disconnected input
uses its constant when enabled and its definition fallback otherwise.
Add, Subtract, Multiply, Divide, Minimum and Maximum store connections in `A` and `B`
and scalar defaults in `ConstA` and `ConstB`. New Add, Multiply, Minimum and Maximum nodes
default to zero and one. Subtract defaults to one on both inputs. Divide defaults to one and two.
Lerp stores scalar defaults for A, B and Alpha (zero, one and one half). SmoothStep
stores them for Min, Max and Value (zero, one and zero). Clamp requires a connected
Input and stores MinDefault and MaxDefault (zero and one). ClampMode selects both
bounds, the lower bound alone, or the upper bound alone.
Abs, Sqrt, Exp, Log, Floor, Ceil, Round, Frac and Sign require a connected Input.
OneMinus also stores only the connection and uses zero when it is open.
Sine and Cosine require Input and use Period (default one). A positive period scales
the angle by two pi divided by Period. Zero or a negative period uses radians.
The UVTransform rotation port uses radians. Saturate requires Input. Normalize
requires VectorInput and returns one for scalar input, including zero.
Dot, Cross, Length and Distance require connected expressions. Dot converts B
to A's width. Cross requires Float3 for A and converts B to Float3. Distance
uses the wider operand width. Conversion replicates a scalar, drops trailing
vector components or fills new vector components with zero. Length and Distance
return absolute magnitudes for scalar inputs.
Append Vector stores its A and B connections. Its output uses A's components
followed by B's and must contain two to four components. A is required. With B
disconnected, a vector on A supplies the entire output. The graph editor
derives the displayed width from the connections.
Power requires Base and defaults Exponent to two. Bases at or below the UE positive-power
threshold (2.980233e-8) produce zero. Fmod requires both connections. Step evaluates
`step(Y, X)` with default Y zero and X one.
The graph editor stores uniform literals on these inputs as a scalar and connects a vector
constant node for distinct components. Inlining a vector requires equal components
and preserves the result width.
Each expression supplies its own fallback values. Material and Make read standard property defaults
from `FMaterialAttributeDefinitionMap`. An open individual Normal root always
uses the tangent-space default (0, 0, 1). Make emits the same Float3 for its disconnected Normal input.
Set starts from the incoming aggregate, or from the same defaults as Make when
its prototype is disconnected. Only connected assignments replace attributes.
Sampling UVs inherit mesh UV0. Inputs without a fallback remain required.

A visited numeric input validates its retained constant even behind a connection or while disabled.
Adaptive inputs retain their component widths and scalar broadcasting rules.
Canonical inactive storage is finite zero with an appropriate input width; it
does not define the fallback. Editing the retained constant of a connected material root changes
the asset state ID and its shader map ID. The connection still supplies the
value in the active projection. Disconnecting the root makes its enabled constant
effective. See the [material shader map identity contract](MaterialSystem.md).

Vector parameter outputs use index 0 for RGB, 1 through 4 for R through A, and 5 for RGBA.
See [material package versions](../../ObjectSystem/Versioning.md#material-package-versions) for the serialized graph and editor-data contracts.

## Traversal and invocation state

`MIR::BuildGraph` follows explicit roots. `MIR::BuildSurface` follows the named inputs
of a surface. Both use the same private builder for bounded depth-first
traversal, function expansion, diagnostics and publication of detached results.
`FEmitter` implements value operations, including input conversions, parameter
reads, switches and attributes. It routes typed operations to one private
`FValueBuilder` per build for validation, folding and sharing. Expressions
use `Resolve`, `FunctionCall` and `Fail`
to request graph traversal, subgraph expansion and diagnostics from the builder.

An ordinary expression registers its outputs once per invocation. If a
requested index is missing, the builder reports that index on the producing
node. Only the expression defines which outputs it publishes. Texture samples
share their channel definitions between pin display and emission.

A function call registers a child invocation. Each requested output maps through
the call's saved binding to a terminal in that child. Requests for different
outputs reuse the child's expression cache.

An input terminal requests its connected value in the parent invocation.
Callers supply constants through ordinary expression connections. An unconnected
input uses its declared default. An input with no declared default
requires a binding only when the selected output reaches it. Outputs cannot
declare defaults. Standalone preview values do not make an input optional.
Each invocation tracks whether each visited expression has finished building.
Re-entering an unfinished expression is a cycle, even if it has registered
some outputs. Completed expressions can be reused without increasing the
traversal depth shared by parent and child requests. Function recursion
follows the parent chain.

A default that references another input resolves its terminal by GUID.
Direct reads and default references share the same cached expression output
and honor caller overrides.
The receiving input checks its own type and stage constraints after resolution.
Signature validation rejects cycles in default references. During evaluation
these references count toward the ordinary expression traversal depth limit.

The synchronous builder owns the emitter, IR and root context. Each invocation
keeps one record per visited expression. The record tracks completion and
holds the expression's indexed outputs or its child invocation. A child links
back to its parent to resolve arguments there. Returning from a nested request
restores the caller's current expression.

Function errors use the asset path in the owner stamp. Expression failures
also identify the current node. Signature validation can fail before a node
is requested, so its errors identify only the owning function.

Asset storage checks graph ownership, identities and parameter declarations.
The material cache collects static switch declarations. MIR follows connected
objects directly and checks selected outputs, types, stages and traversal
bounds. Material capture collects custom output terminals directly from the
base material before resolving surface inputs. A terminal stored in a function
is outside that set and provides no value pin. Function previews start from
the selected function output. Emission rejects duplicate slots and capture
checks the emitted roots against the shading model's required slots.
Builds run synchronously on the owning thread before graph edits or asynchronous dispatch.

## Validation and publication

Expression builders convert their operands before calling `FEmitter::Emit`.
Emission checks the supplied operand types without inserting casts. Scalar
expansion uses the same Splat2, Splat3 or Splat4 instruction as an explicit
splat. Both forms produce identical MIR. Emission and
detached validation share operand order and type checks,
depth accounting, literal and swizzle checks, and stage inference. The emitter
records the inferred stages and folds eligible constant operators. Detached
validation requires explicit casts and checks the recorded stages against the
inferred stages, including on unreachable instructions.

Detached validation bounds node, link and depth counts and checks root
semantics before indexed access. The 1 MiB input text budget counts parameter
names and native function body bytes per occurrence, including dead nodes,
before live entry selection. [Generated Slang](MaterialShaderStages.md) has a
separate limit.

For example, `BinaryArithmetic` emits an `FOperator` with the Add selector
and two ordered inputs. `FTextureRead` starts with the texture and coordinates.
Level and Bias append one scalar. Grad appends DDX then DDY. Implicit sampling
ends at the coordinates. The generator uses those same slots for `Sample`,
`SampleLevel`, `SampleBias` and `SampleGrad`. A native call emits its arguments
in declaration order, including repeated uses.

Function calls to authored graphs, texture coordinate expansion, combined
sample parameters, AppendVector and static selectors are resolved during
expression building. They have no detached operation kind. UVChannel and
DecodeNormalRG remain legal internal operations with no authoring class.

All current MIR operations are pure, including native calls. The builder
checks type and stage legality before eliminating exact multiplication by
one or identity swizzles. It folds eligible operators only when doing so
preserves their stage constraints. It never reorders operands. A hash match
requires equal kind, result semantics, payload and ordered operand indices.
Comparison includes native definitions and case-insensitive binding keys.

Equivalent texture reads share one value per module. Bindings select the
resource and sampler. Coordinates, mode, level, bias and ordered gradients
distinguish reads. Each stage entry evaluates its own live values. Equal
interpolation crossings share a varying slot. Future effects or distinct
evaluation contexts require explicit treatment before interning.
Slang generation inlines literals and projections while retaining locals for
expensive computations such as shared samples.

Each emission returns an `FValueRef`, an alias for `const FValue*` that borrows
a stable module value. Recursive expression traversal has its own limit.
MIR depth is computed from stored operands only when inserting a new value.
Folded paths and repeated references do not increase that depth.
The builder charges every operation, operand and input text byte before
simplification and charges each bound root separately. Only stored indices
survive in operands and roots. The sharing table belongs to the build.
Entry analysis preserves the original value indices and sharing.

Detached MIR carries no editor node IDs or call paths. Expression diagnostics
capture their locations during graph construction. Later compiler failures
are reported at program level.

Function assets derive their signatures from the stored terminals. Graph edits
can retain incomplete wiring and unresolved calls. Dependency checks follow
asset references, reject references to the prospective owner and record subtree
heights to enforce depth limits even when callees are shared.

Preview and compilation expand real calls. Expansion checks each referenced
signature once and matches requested ports by ID and type. Only a standalone
function preview supplies numeric and attribute values for required inputs.
Texture inputs need a connected resource when reached, including in previews.
A same-type input reference can forward a resource. The retired texture default
kind (2) is invalid. Recreate affected ports as required inputs and connect
a texture parameter at the call site.

`Finish` and `FinishSurface` publish detached results and consume the build session.
They set an explicit completed success flag, including for a valid empty build.
On failure they clear IR, roots, parameters and active
collection layouts while retaining typed diagnostics. A request for an unpublished
output fails at the producing expression. Invalid connection selectors are errors.
Missing collection assets/declarations, incompatible types, malformed layouts, the
128-declaration asset limit and the four-distinct-collections program limit produce
source-located diagnostics and publish no partial result.
See [Material diagnostics](MaterialSystem.md#results-and-diagnostics) for error and location contracts.

The expression tests in `MaterialCompilerTests` cover multi-output sharing,
function invocation isolation, stable output selectors, normal texture handling,
pure-math folding and generated intrinsics, geometric semantic mismatches, cycle
detection, and failed-result publication.

## Compiler input capture

`SnapshotMaterialCompilerInput(Material, Environment)` returns one
`FMaterialCompilerSnapshotResult`. Its optional `Snapshot` owns the detached
`MIR::FCompilerInput` and the function-owner stamps used to capture it. Payload
presence is the sole success condition; default and failed results have no
payload and failures retain typed diagnostics. A failed retry cannot publish a
partial input or a mismatched dependency list. A previously captured result
remains independent of later capture attempts or owner edits.

On the owning thread, capture selects shader entries from the material domain,
the requested instance's effective static properties and the compiler environment.
The resolved shader selection records each entry's attribute and custom
output roots. Capture requests the union of selected attributes and checks
the shading model's required custom output families even when the color pass
is excluded. Only entries that demand those outputs contribute their values
to evaluation, bindings and generated source. Missing slots in detached
inputs use the declared defaults.
PostProcess reads Emissive Color from the selected root mode. An open packed
input supplies the default attribute set, whose Emissive Color is black.
The root material's cached expression data records the object key, path
and revision of each transitive function dependency, including the preview
root when present. Replacement can preserve both path and revision. The
object key detects that change. These stamps stay on the owning thread.
An active compilation owns a detached `MIR::FGraphSnapshot` containing
the selected IR, declarations and collections. Matching concurrent requests
can share it through a weak index on the current expression summary. The
translation task and pending consumers retain their inputs independently.
Each consumer releases its capture on delivery or cancellation. Owner
references stay on the owning thread. Publication retains no graph data.
A resident shader map can be installed without capturing the graph.

Authoring parameter reachability uses the owner's stored mode independently of
shader entry selection. It shares the expression summary and its freshness checks.
Collection capture stores only detached asset path, collection GUID, schema,
uniform layout and default bytes. Workers consume the detached record. The
collection GUID, schema and layout participate in the IR and shader cache
identity. Changing authored defaults or per-world values can reuse the accepted
shader artifact.
