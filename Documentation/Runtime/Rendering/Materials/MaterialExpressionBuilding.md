# Material Expression Building

Summary: Material expressions register outputs through an emitter; graph builders own traversal, invocation caches, validation, and detached result publication.
Modules: Engine

## Header ownership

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

The material intermediate layer lives in `Durin::MIR`. Each `FNode` holds
a typed `FInstruction` and its result and operand links. For example, an
`FOperator` carries an `EOperator`, a `FTextureRead` carries its sampling
mode, and an `FTransform` carries its coordinate spaces. `FValue` represents
an emitted index, texture default, static boolean reference or collection of
property indices. `GetIndex()` returns `InvalidIndex` for values without an IR
node. The first diagnostic records a build failure.
`ResolveIndex` requires an emitted value and `ResolveAttributes`
returns a borrowed, read-only collection for the current build. Both report a
type mismatch at the consumer. Function ports apply the declared type and
stage constraints while the port is in diagnostic scope. `FEmitter` and `FGraphBuilder`
construct the module. `FCompilerInput` carries it to `MIR::Validate`,
`MIR::Normalize`, and `MIR::EncodeCanonical`.
`MIR::Normalize` returns the normalized value graph, roots and remapped source
locations. `PrepareMaterialProgram` validates the compiler environment and
bindings, builds the material layout, encodes the normalized graph and
computes the configuration, material and ShaderMap identities.

Canonical MIR stores numeric shape and evaluation stage in value records.
Transform instructions store their source and destination spaces. Encoding and decoding map those
numbers to typed instructions at the serialization boundary. Signature queries
read sampling modes and coordinate spaces from the instruction. Shader generation
dispatches on the concrete instruction type and its family-specific enum.
Reflected expression descriptions supply the editor with creation and pin shapes.

The build session owns immutable property index collections shared by parent
and child invocations. Values borrow these collections until the session ends.
Creation validates property types and stages once. Functions and Get reuse the
same collection. Set forwards its prototype when no override is connected. Surface finalization publishes the
selected property roots. Normalization and source generation consume the same
root representation for both material output modes.

`DMaterialExpression::Build(MIR::FEmitter&) const` builds a node and registers
each output with `Output(int32, Value)`. While deriving its signature, the
function indexes input and output terminals by port GUID. Graph replacement refreshes
this private index even when the signature stays the same. Calls and previews
use it to resolve terminals. Expansion checks each saved output type against
the resolved terminal's port and registers its value at the caller's binding
index. The terminal uses its own port for casts and stage constraints.
The virtual interface has no default arguments or output-selection
state. Expressions may use the emitter only during their Build call.

Native expressions can pass an immutable `MIR::FShaderFunctionCall` to
`FEmitter::CallShaderFunction`. Define a pure Slang body in the owning module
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
the texture resource at index seven. Retired index six remains invalid. Normal
texture RGB outputs decode RG normal data; RGBA and scalar outputs remain raw.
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

Compilation folds finite constant-only math and geometry subgraphs before
normalization. A domain error, zero `Fmod` divisor, overflow, or non-finite folded
component is a source-located compiler error; it never publishes partial IR.
Zero-length `Length` and a zero normal in `Reflect` remain finite and deterministic.
Authoring validation still retains disconnected and domain-invalid literal state
so the editor can present and repair it; compiler snapshot construction owns the
fold diagnostic.

Static selection is resolved by the graph builder before normalized IR and
resource discovery. `DMaterialExpressionStaticBool` names one root declaration
by stable GUID. Starting from the base defaults, compilation applies enabled
instance overrides by parameter info in parent-to-child order, then sorts the
effective values by declaration GUID. `StaticSwitch` requests only its selected
branch; a disconnected False or True branch resolves through its retained
numeric value. `QualitySwitch` selects Low or High and `FeatureLevelSwitch` selects
ES3_1, SM5, or SM6, with each node's Default input used when its exact input is
absent. Each switch forwards the selected value with its original numeric width.
The canvas shows the base declaration defaults at High quality and SM5. Other
compile environments can select branches of different widths. Static bool values never become MIR nodes, uniform fields, or dynamic
instance values.

Local authoring validation checks selector payloads and the structure of every
authored input, including inactive branches. Compiler traversal starts from the
active Surface roots and follows only the selected branch, so inactive or
disconnected expressions do not contribute expanded-node limits, parameters,
resources, function dependencies, canonical bytes, or generated code. The
quality, feature level, and sorted effective static-bool set are explicit
snapshot inputs; equivalent selected normalized programs may reuse the same
compiled result.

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
before resolving dependencies. Both domains use the stored packed flag. Asset validation checks retained links in both modes.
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

Retained constants are validated even behind connections or while disabled.
Adaptive inputs retain their component widths and scalar broadcasting rules.
Canonical inactive storage is finite zero with an appropriate input width; it
does not define the fallback. Authored fingerprints include the flag and retained
components. Editing the retained constant of a connected material root changes
the asset state ID and its shader map ID. The connection still supplies the
value in normalized MIR. Disconnecting the root makes its enabled constant
effective. See the [material shader map identity contract](MaterialSystem.md).

Vector parameter outputs use index 0 for RGB, 1 through 4 for R through A, and 5 for RGBA.
See [material package versions](../../ObjectSystem/Versioning.md#material-package-versions) for the serialized graph and editor-data contracts.

## Traversal and invocation state

`MIR::FGraphBuilder` exposes only build-session lifecycle and local
validation. Its private implementation owns graph admission, bounded depth-first
traversal, function expansion, diagnostics and publication of detached results.
`FEmitter` implements value operations, including input conversions, parameter
reads, switches, attributes and constant folding. It emits typed instructions
into the build's shared IR. Expressions use `Resolve`, `FunctionCall` and `Fail`
to request graph traversal, subgraph expansion and diagnostics from the builder.

An expression builds once per graph invocation. Output lookup happens after the
node completes; partially registered outputs cannot satisfy a recursive request.
Active-expression tracking rejects cycles across different outputs of one node.
Each graph builder reuses one emitter. Output registration, diagnostics and IR
source records read the builder's current expression ID. Recursive builds restore
the caller's ID before it registers further outputs.

Input terminals read their own port declarations. Caller values are checked for
stage compatibility when bound. A default referencing another input resolves
that port by GUID and reuses its value, including caller overrides. The receiving
port checks its own stage constraint. Signature validation rejects default
cycles before the first expansion of each function and before resolving a
preview. Default chains use the function input limit independently of expression
traversal depth. Nested builds restore the current diagnostic node and port on
scope exit.

Each function invocation has independent input bindings, expression/output caches,
and diagnostic call paths. The builder indexes expression membership once per
function per build. Invocations share the build environment, detached IR storage,
resource usage and expanded graph budgets. On the owning thread each
invocation reads the function's expression collection and cached signature
directly. The public builder retains its own copy of the caller's pointer array
because that array may be temporary.

Every authored expression is checked for locally valid storage, including
disconnected nodes and unused function calls. Compilation semantics and expanded
bounds are evaluated only for the root-reachable, selector-chosen closure.
Surface finalization consumes the owning material閳ユ獨 named inputs and mode. Builds run on the owning thread and must finish
before a graph edit or asynchronous dispatch.

## Validation and publication

Expression builders convert their operands before calling `FEmitter::Emit`.
Emission checks the supplied operand types without inserting casts. Scalar
expansion uses the same Splat2, Splat3 or Splat4 instruction as an explicit
splat. Both forms produce identical MIR and fingerprints. Emission and
detached validation share operand order and type checks,
depth accounting, literal and swizzle checks, and stage inference. The emitter
records the inferred stages and folds eligible constant operators. Detached
validation requires explicit casts and checks the recorded stages against the
inferred stages, including on unreachable instructions.

Validation and canonical encoding share the format's structural and byte-size
checks. Validation measures the encoded size without writing a buffer.
Encoding allocates its output only after these checks succeed.

Normalized `MIR::Validate` rejects authored-only function, coordinate, sample
parameter, AppendVector, and static-selection
operations before source generation, even when those nodes are unreachable.
Build must expand or prune them before detached input publication. UVChannel and
DecodeNormalRG remain legal internal operations with no authoring class.


During normalization, reachable numeric literals, numeric material parameter
references, arithmetic operators, pure native shader calls, vector constructors and swizzles share a MIR
index when their canonical payload, result semantics and ordered
operand indices match. Numeric parameter names use the binding layout's
case-insensitive key. Commutative operands use the existing canonical order.
Texture samples and explicit interpolators retain their individual indices, so
expressions using different reads or interpolation boundaries remain distinct.
Input node, link and depth limits apply to the original detached graph.

Several authored nodes or function invocations may map to one normalized index.
The translation keeps every reachable source ordinal and rebinds its node, pin
and call path for each requesting graph, including cache hits.

Local `ValidateSurface` and `ValidateFunction` share call binding checks with
function expansion. Calls remain editable when the callee is missing.
Compilation dependency checks match saved ports by ID and type and check
required inputs during the same traversal that validates each function body.
Expansion validates the signature once per referenced function. Uncommitted
edits and load validation derive the signature from the expressions under test.
Dependency validation checks for references to the prospective owner during
traversal and returns diagnostics without publishing an owner list.
Full dependency validation records each completed subtree's height so a shared
callee still counts against the depth limit on longer paths. Direct MIR builds
guard their active calls independently because they can run without that pass.
The compiler checks the actual size of diagnostic source records.

Local validation models call outputs as typed inputs shared by value type and
evaluation stage. Only expansion establishes which inputs feed each output.
Edit fingerprints retain call bindings and forwarded attribute connections because local values
can alias. These values and fingerprints stay out of compiler snapshots.

`Finish` and `FinishSurface` publish detached results and consume the build session.
They set an explicit completed success flag, including for a valid empty build.
On failure they clear IR, roots, parameters, source mappings and active
collection layouts while retaining typed diagnostics. Duplicate output registration, missing output
registration, invalid IR references, and invalid connection selectors are errors.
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
output roots. Capture and normalization share the union of selected attribute
roots and the shading model's required custom output families. A required
family still participates in capture and normalization when its color entry
is excluded.
PostProcess reads Emissive Color from the selected root mode. An open packed
input supplies the default attribute set, whose Emissive Color is black.
After successful expansion, capture takes one owner stamp per traversed
function and includes the preview root when present. A stamp records the object
key, path and revision for freshness checks on the owning thread. A reloaded
object can have the same path and revision as its predecessor.
The owner retains a shared immutable `MIR::FGraphSnapshot` with the selected
IR, declarations, collections and source ordinals. Reuse requires current
function stamps, compatible collection data, roots and effective static state.
Each request pairs the graph with its current environment and shader dependencies.
Workers consume that detached data. Owner references stay on the owning thread.
A resident shader map can be installed without capturing the graph. Diagnostic
navigation recaptures source locations on demand.

Asset validation traverses every stored connection in both root modes.
Authoring parameter reachability uses the owner's stored mode independently of
shader entry selection and verifies function stamps before reusing its cache.
Collection capture stores only detached asset path, collection GUID, schema,
uniform layout and default bytes. Workers consume the detached record. The
collection GUID, schema and layout participate in the IR and shader cache
identity. Changing authored defaults or per-world values can reuse the accepted
shader artifact.
