# Reflection Generation

Summary: Define DurinHeaderTool parsing, symbol exports, and generated C++ contracts.

Last reviewed: 2026-12-19

## Parsing Scope And Generated-File Naming

DurinHeaderTool reads reflection markers directly from each configured
header. It uses the active source snapshot, built-in type spellings, DHT
flags and reflected-symbol exports. It skips ordinary includes without
opening project, third-party, generated or system headers. Each reflected
header owns its declarations and diagnostics.

Write markers directly in the configured header. DHT masks macro definitions
and does not expand calls to discover markers. A base, alias or reflected
field type that requires an ordinary included header for resolution produces
a diagnostic. Cross-header references use the exported symbol table.

Export and Reflection share the same declaration reader and branch selection.
For the same inputs and runtime variant, DHT does not select reflected
declarations by host or target platform. Module selection, output paths and
cache identity still depend on the build target.

- DHT recognizes `0`, `1`, a DHT flag or `defined(NAME)` with optional
  leading `!`. It supports nested `#if`, `#ifdef`, `#ifndef`, `#elif`, `#else`
  and `#endif`. Zero-valued flags are defined. Known names are `_DHT_PARSER`,
  `NDEBUG`, `DURIN_WITH_EDITOR` and `DURIN_WITH_EDITORONLY_DATA`.
  Both commands select identical branches.
- Platform macros, local macro conditions and compound expressions are opaque.
  When such a condition determines which branch runs, DHT skips all remaining
  alternatives in that group, including `#else`. A reflection marker there
  raises a diagnostic identifying the condition and the marker line. Move
  the reflected declaration outside the conditional and guard native code
  separately. A known inactive branch such as `#if 0` contributes no markers.
- Comments and string literals cannot introduce directives or markers.
  Masking preserves source offsets and line numbers. Line continuations
  in code and changes to DHT flags are unsupported.

For a `DCLASS` with bases, only the first declared base participates in
reflection. Its name must resolve to an exported class. Later bases supply
native C++ behavior only, even when they also have reflected declarations.
They contribute no inherited reflected functions. Export resolves the first
base from its source spelling and the declaring namespace. Reflection looks
up the resulting key directly for inheritance and method checks. A global
base such as `::Base` has the key `Base`. Generated references inside a
namespace restore the leading `::` to avoid shadowing. A native base
of a `DSTRUCT` does not create a reflected class relationship.

Reflected base and property type lookup follows a deterministic subset of C++
namespace lookup. An unqualified spelling is tried in the declaring namespace,
then each enclosing namespace, and finally the global namespace. A relatively
qualified spelling follows the same outward walk; an exact exported identity is
also accepted. A spelling beginning with `::` removes that marker and performs
one exact global lookup. Lookup is filtered by the required reflected kind, so
a struct cannot satisfy an object-class reference. DHT never selects an
otherwise unrelated namespace merely because its short name is globally unique.

The declaring namespace is retained recursively for raw object pointers,
`TObjectPtr`, `TSoftObjectPtr`, fixed arrays, `std::vector`, and
`std::unordered_map` key/value properties. Successful lookup is immediately
stored as the fully qualified reflected identity. Failed lookup reports the
source spelling, declaring namespace, allowed kinds, complete lexical candidate
chain, and sorted exported candidates. Export-map insertion order does not
affect the result.

DHT resolves property types from their declared spelling and reflected
exports. Intrinsic spellings, including Durin math aliases, keep their
registered meaning. The shared reader collects simple `using Name = Type;`
and `typedef Type Name;` aliases in active namespaces and reflected records.
Lookup starts at the field owner and walks outward. Only earlier aliases
participate. Reflected names inside an alias bind in its defining scope.
Aliases of soft and weak object wrappers are rejected even inside containers.
Spell these wrappers directly. Include-only aliases, namespace imports and
arbitrary C++ type deduction are outside the property grammar.

Property template names may be separated from `<` by whitespace or comments.
DHT checks the original arguments at each container level before stripping
qualifiers. Soft and weak object properties require unqualified class targets
both directly and inside vectors or map values.

The shared reader identifies direct member declarations up to a semicolon
or opening body brace. It skips nested bodies
and separates access labels, generated-body markers and standalone macros.
Only a zero-parameter constructor or a single `FObjectInitializer` parameter
selects the corresponding constructor path. A default expression on that
parameter preserves its identity. Additional parameters disqualify the
initializer constructor even if they have defaults. An explicit destructor
suppresses the generated destructor. Abstract classes omit construction glue.

Source scanning recognizes digit separators inside numeric preprocessing tokens,
including decimal, hexadecimal, binary, octal, and floating-point spellings.
Separators in ordinary initializers or skipped function bodies cannot hide later
reflection markers. Numeric value validity remains the native compiler's concern;
character literals and their encoding prefixes retain their own lexical state.

Each header parse owns a `HeaderSourceContext` for its immutable source snapshot.
The reader records namespace segments, type markers, primary bases, enum
values, alias positions, field spellings and extents, method heads, defaults,
and diagnostic locations. These immutable records contain no scanner or
symbol table. Both phases build fresh models from them. Unmarked members
remain available for hiding checks when an ancestor later adds a method.

Structural failures stop the reader without rescanning marker payloads.
Field and enumerator syntax errors belong to Reflection and do not prevent
Export from projecting types. Reflection checks active marker payloads in
source order and matches metadata to the declaration by
source offset, so diagnostics retain original columns even on a shared line.
Validation and model construction share a bounded cache of immutable
key/value pairs for identical marker payloads. It preserves duplicate keys
and distinguishes a bare flag from an empty assigned value. Marker ownership,
source locations and validation rules remain specific to each occurrence.
An unattached function or enumerator annotation, a namespace-scope property
or a duplicate direct `GENERATED_BODY` fails before Reflection publishes
generated files or updates its state.

Conditional-branch masking creates a new context only when its text differs.
Each context belongs to one header, parse call, target and runtime variant.
Only the immutable source records survive the parse.

Each direct `DPROPERTY` marker in a reflected record introduces one named
field. The reader uses the marker payload, declared type and field name in
source order. It skips nested scopes and balanced initializers. The next
direct marker or closing record brace bounds the search for a terminator.
Missing terminators, duplicate names, unsupported declarations and empty
array bounds stop generation. Keep commas in initializers inside parentheses,
brackets or braces. Use one declarator and at most one fixed array dimension.

DHT emits dimension one for scalars and reads positive decimal array lengths
directly. For other extents, including octal literals and constant expressions,
generated C++ reads `std::extent_v<decltype(::Owner::Member)>` in the owner's
friend registration code. List initialization checks that the dimension fits
`uint16` and a static assertion rejects zero. The target compiler diagnoses
unresolved expressions. An unknown extent cannot become a scalar. Ordinary
field types, order and metadata require no field cursor or canonical type.

Before emission, the resolver visits child properties first and builds each
container's C++ spelling from its resolved arguments. A referenced class,
struct or enum uses one export key for registration helpers and dependency
tracking. Global targets retain the leading `::` in C++ so a nearer name
cannot change the binding. The writer uses the resolved spelling for nested
operations and the declared member's `decltype` for top-level operations.
The parser keeps the original spelling for declaration diagnostics. The
resolved property carries the C++ type and array extent. The target compiler
determines element size, so DHT does not query Clang for field sizes.

DFUNCTION parameter extraction separates the declaration from its default
initializer tokens. Native default expressions do not participate in reflected
signature identity or require visibility of ordinary included declarations.
Parameter buffers retain value initialization and calls still supply all slots.
One reflected entry may coexist with ordinary same-class C++ overloads. Generated
statics select an exact typed member pointer and call through it; multiple
annotated overloads and hiding of inherited reflected names remain rejected.

The native compiler checks ordinary C++ semantics. DHT checks the supported
declarations and metadata needed by generated code.

Generated reflection files are intentionally flat within each module's DHT
output directory. A reflected header named `Actor.h` generates `Actor.gen.h` and
`Actor.gen.cpp` regardless of the header's source subdirectory. This keeps the
generated include contract simple, but makes the reflected header basename part
of the module's generated-file identity. Consequently, reflected headers in the
same module must have unique basenames; directory qualification does not
disambiguate two reflected headers with the same filename. This is a deliberate
module-authoring constraint rather than a requirement to mirror source
directories in generated output.

## Build Integration

Reflected modules run a public-symbol export command before reflection
generation so dependencies can resolve qualified reflected identities without
reparsing their headers. CMake stamps and byproducts, persistent DHT phase
state, module scheduling, cache invalidation, output repair, and logging
are build-system responsibilities defined by
[Build System](../Build/BuildSystem.md). They do not alter the
runtime [reflection contracts](../../Runtime/ObjectSystem/ReflectionSystem.md).

`GENERATED_BODY()` identities include source line numbers, so any reflected
header edit remains a direct generation input even when its public export is
byte-for-byte unchanged.

## Symbol Model

The runtime identity for every reflected C++ type is the fully qualified C++ name:

```text
Durin::DObject
Durin::AActor
Durin::DSceneComponent
```

Generated helper names are implementation details. The `namespace-scoped-v2`
scheme places each helper in the reflected type's exact owning namespace and
derives its local spelling only from the reflected kind and short name:

```text
Durin::AActor                 -> ::Durin::Z_Construct_DClass_AActor
Durin::Game_Play::A_Player   -> ::Durin::Game_Play::Z_Construct_DClass_A_Player
F_Global                     -> ::Z_Construct_DStruct_F_Global
```

Namespace boundaries are never encoded into one identifier. Underscores are
therefore ordinary characters in every supported named namespace and type
segment, and formerly colliding spellings such as `A_B::C` and `A::B_C` have
distinct helpers. `_NoRegister`, per-type `_Statics`, and registration-info
entities use the same owning namespace. Generated cross-namespace references
are absolute qualified names.

DHT supports global, named nested, and inline namespaces. It records namespace
segments structurally, including inline status, and reopens them explicitly in
generated headers and sources. Anonymous-namespace and class-nested reflected
types are rejected before output publication because they cannot participate in
the cross-translation-unit free-helper contract.

## Export Files

Each reflected module writes:

```text
<Module>.export
```

The export file uses schema v13 JSON:

```json
{
  "SchemaVersion": 13,
  "Module": "Engine",
  "Symbols": {
    "Durin::AActor": {
      "Kind": "class",
      "ShortName": "AActor",
      "Namespace": "Durin",
      "QualifiedName": "Durin::AActor",
      "Header": "Public/Engine/Actor.h",
      "API": "ENGINE_API",
      "NamespacePath": [
        { "Name": "Durin", "IsInline": false }
      ],
      "BaseQualifiedName": "Durin::DObject",
      "IsScoped": false,
      "UnderlyingType": "",
      "Functions": []
    }
  }
}
```

Export files are intentionally thin. They persist semantic identity and the
structured namespace path, not a derived helper spelling. All consumers derive
the same local and absolute C++ names through the central generated-symbol
model. Each phase resolves source spellings against current exports.

Export checks declaration boundaries, preprocessor dependencies, inheritance
and reflected function signatures. The shared reader captures field syntax
and balanced marker payloads without binding fields or validating metadata
during Export. Malformed delimiters can still prevent declaration discovery.
Reflection owns field type and metadata validation, including script access,
weak references, legacy names, deprecations and enumerator marker placement.

A successful standalone Export only establishes the symbol contract. It can
publish an updated export before Reflection reports invalid metadata. The
owning header's fingerprint drives Reflection even when the public export
bytes stay unchanged. Failed validation leaves the last successful reflection
state in place so the same error is reported on retry.

Class exports also contain `Functions`, a list of reflected method `Name`,
`Signature`, `Virtual`, `Final`, and declaration `Line` summaries. The declaring
module generates its abstract class flags and parameter default tables during
full reflection. Editing a default expression regenerates the owner's code
and preserves dependent caches when the exported summaries, including line
numbers, stay unchanged. Enum forward declarations use `IsScoped` and
`UnderlyingType`. The target compiler determines enum kind and size.

A reflected name belongs to one declaring class along each inheritance chain.
After resolving exports DHT rejects repeated annotations, including transitive
and cross-module declarations. Remove the derived annotation for a compatible
virtual override. An unrelated action needs a distinct name. Ordinary overloads
in the declaring class remain legal. A native method with no reflected ancestor
can introduce reflection. DHT checks annotated methods and unmarked members
with inherited names against the same signature. A matching virtual slot
accepts an implicit override without a repeated `virtual` or `override`.
DHT rejects incompatible hiding and overrides of reflected final declarations
across header/module boundaries. Tests and benchmarks use
[`reflection_snapshots.py`](../../../Engine/Source/Programs/DurinHeaderTool/reflection_snapshots.py)
to collect diagnostic dependencies from a resolved header and available symbols.
Production generation uses module export digests for invalidation. Ordinary
includes and method bodies remain outside extraction. Generated invokers live inside the
existing friended class statics helper and call selected typed member pointers. See
[Native function reflection](../../Runtime/ObjectSystem/FunctionReflection.md) for the
supported signatures, metadata, and runtime registration contract. Generated
function statics emit `TNativePropertyParams<T>` records, an ordered property record
array, and `FFunctionLayoutParams` with target-compiler aggregate layout and
lifecycle. These generation-only records are consumed during construction; no
separate runtime signature object or passing-mode adapter is retained. Parameter
role flags identify inputs, references, and the return field.
`FFunctionParams` references these records directly; `ConstructDFunction` builds
`DFunction : DStructBase` through the same ConstructProperties attachment entry
used by classes and structs. It preserves record order and installs ownership
and links together; function layout validation and derived indexes are finalized
by Link after construction. This generated ABI requires all dependent modules to regenerate
and relink together; the public signature JSON contract remains unchanged.

DHT uses one immutable ValueType for field, argument and result identity,
including raw pointers, object wrappers and ordered container children.
Fields retain their own annotations and fixed array dimensions. Function
signatures keep passing modes and method constness separate. Only the private
export pass can defer named type resolution. Native writers derive C++ spellings from the resolved types.

Function `Signature` is a strict object containing `Const`, `Return` (a canonical
supported value type, including `Void`), and ordered `Parameters` entries with
`Type` and `Passing` (`Value`, `ConstReference`, or `Reference`). Parameter names
are presentation details. The resolved primary base chain supplies the
signatures for cross-header override checks and incremental dependencies.
The target compiler computes physical offsets and sizes.

Primitive function types remain canonical kind strings. Composite types are
strict recursive objects: `Struct`/`Enum`/`Object`/`ObjectPtr`/`SoftObject`/`WeakObject` contain a fully qualified
`Name`, `Array` contains `Inner`, and `Map` contains `Key` and `Value`. Export
resolution resolves names across the complete module/dependency symbol set;
unreflected or wrong-kind references fail before generation. Function-only type
dependencies include nested and return types in these diagnostic snapshots.

Private source records hold the original function type tokens. Export
projection temporarily represents unresolved bare names as `Named` until the
complete symbol set resolves them to `Struct` or `Enum`, including map keys.
Resolved exports reject `Named` and unsupported map keys. Primitive spellings, object
wrappers, and reference qualifiers share the same function type definitions
between parsing and generated thunks.

Export and Reflection share the method signature reader, including trailing
return types, nested arrays, maps, object wrappers, depth, arity and
qualifiers. The same primitive spellings work in both phases, including
`signed char`, `unsigned char`, `short`, `unsigned short`, `signed int` and
`unsigned int`. Reflected parameters require names. An unmarked override may
omit parameter names. Empty template arguments are invalid.
Both phases balance template brackets when splitting parameters,
including template calls in defaults. Comparisons or shifts with unmatched
angle brackets in defaults are outside this grammar.

Function parameters retain default provenance separately from their type/passing
signature. The restricted literal parser classifies each declaration default as
reflected or native-only; arbitrary expressions never become runtime code.
Generated sparse default tables use typed immutable value factories, while
parameter aggregates keep value initialization. The target compiler checks
literal conversions, escape decoding, enum entries and exact selected member
types. Reflected defaults are explicitly applied by owned parameter buffers;
see the [runtime default contract](../../Runtime/ObjectSystem/FunctionReflection.md#parameter-defaults).

Export files should only change when the exported reflected-symbol contract changes. Whitespace-only edits in a reflected header may force the owning module's export command to run, but should not rewrite the public `.export` file if the symbol index is unchanged. This keeps downstream modules from regenerating purely because an upstream header timestamp changed.

Private generation-state ownership and invalidation follow
[Build System](../Build/BuildSystem.md). Consumers must not read
other modules' private state. Unchanged public exports retain their bytes
and timestamps. Reflection can reuse its own module's Export source records,
including empty headers. A dependency change triggers fresh binding even
when the input declarations have not changed.

### Export declaration grammar

Export and Reflection use the shared Python source reader. The CLI
needs no Clang bindings, native parser library or library fingerprint.
Reflection state v4 invalidates older parsed results while retaining output
ownership for cleanup.
The public export schema remains v13. Increment `SOURCE_VERSION` when
changing the private record layout or interpretation.

- Write markers directly in global scope or named namespaces. Nested and
  inline namespaces contribute to the qualified name. Each qualified name
  must be unique. Export rejects duplicates across headers in the same module
  and reports both paths before publication. An anonymous scope cannot own a
  reflected type.
- Mark a class or struct with `DCLASS`, a struct with `DSTRUCT`, or an enum
  with `DENUM`. A record can specify `alignas(64)` or another decimal
  alignment before the optional module API macro and the name. A record
  may be `final`. Only the first named `DCLASS` base contributes to reflection.
  Additional bases and native struct bases contribute no symbols. Scoped enums
  default to `int`. Explicit underlying types include `int`, `unsigned char`
  and Durin fixed-width integer names inside `Durin`.
- Inside a `DCLASS` record, Export publishes only `DFUNCTION` methods. It records
  the name, line, parameter and return types, `const`, virtual and final
  status. Parameters must be named. A trailing return type, plain `noexcept`,
  `override`, and balanced inline bodies are accepted. Unmarked overloads
  contribute nothing. Full Reflection owns metadata, fields and default values.
- Ordinary declarations and unknown calls need no registration. The scanner
  tracks delimiters, comments and literals so they cannot consume the next
  marker. Macros must not wrap reflected declarations or change their scope.
  Export never expands macros or follows includes.
- Both phases follow the [shared conditional rules](#parsing-scope-and-generated-file-naming).

An unsupported marked declaration, ambiguous conditional or broken delimiter
stops the export before publication. Only a complete scan can produce an empty
symbol set. Inactive text is masked without moving source lines.

Resolution merges the complete module
projection and dependency exports in deterministic header/name order. The
export writer sorts JSON object keys recursively so fresh and reconstructed function
summaries produce identical bytes. Arrays preserve declaration order. Timestamp
and size guard content hashing. Touching unchanged content preserves the
source identity.

`CoreDObject` uses `DObject/MirrorExportTypes.h` under `#ifdef _DHT_PARSER` with empty `DCLASS(ExportOnly)` declarations (no other specifiers or members) to publish intrinsic core types such as `Durin::DObject`, `Durin::DType`, `Durin::DStructBase`, and `Durin::DClass` without generating duplicate runtime class registration for those intrinsic types.

## Persistent Generation State

DHT phase bundles are disposable reconstruction data rather than public
reflection inputs. Their schemas, ownership, invalidation, clean/purge behavior,
and interrupted-output recovery are defined by
[Build System](../Build/BuildSystem.md).

## Generated Header Contract

For each reflected header, DurinHeaderTool writes:

```text
<Header>.gen.h
```

The generated header groups helper and statics declarations into explicit
owning namespace blocks before any `GENERATED_BODY()` expansion. It includes:

- namespace-member construct helper declarations
- a generated statics forward declaration
- `GetPrivateStaticClass()`
- absolute qualified friend and accessor references
- `DECLARE_CLASS(...)`
- deleted copy and move constructors
- default constructor glue
- `CURRENT_FILE_ID`

`GENERATED_BODY()` is defined in `ObjectMacros.h` so that it uses `CURRENT_FILE_ID` at expansion time. This lets ordinary headers include `ObjectMacros.h` before their generated header while still expanding the generated body macro correctly.

## Generated Source Contract

For each reflected header, DurinHeaderTool writes:

```text
<Header>.gen.cpp
```

The generated source defines each per-type helper, statics record, and
registration-info entity inside the same owning namespace. It includes:

- `DObject/GeneratedCppIncludes.h`
- the original reflected header
- namespace-grouped cross-module helper declarations
- `FClassRegistrationInfo`
- `FEnumRegistrationInfo`
- `T::GetPrivateStaticClass()`
- no-register and full construct helpers
- generated statics containing `FClassParams`
- generated enum value tables and `FEnumParams`
- generated property parameter records
- compiled-in registration records
- generated object-initializer constructor definitions when needed

Class parameters also bind the public static `T::AppendToClassSchema` function.
Intrinsic class construction binds the same hook. This is class-owned metadata,
not a separate Cook registration. `DClass::AppendCookSchema` invokes distinct
inherited hooks root-to-leaf without constructing a CDO, including abstract and
`NoClassDefaultObject` types. Static schema implementations do not call `Super`
explicitly; ordinary virtual object lifecycle overrides still chain their parent
as required. See [Cooking](../../Runtime/Assets/Build/Cooking.md#object-lifecycle-and-selection).

Generated code uses fully qualified C++ type names and absolute qualified
cross-namespace helper references. File-only compiled-in registration
aggregates have internal linkage and point at the qualified per-type symbols.
Intrinsic `DObject` and math-struct helpers follow the same contract.

Member offsets in generated property records, native parameter records, and
runtime properties use 32-bit storage. Members beyond 64 KiB retain their full
target-compiler offset; array dimensions and element strides keep their existing
16-bit limits. Native function aggregate size retains its 65535-byte limit.

Generated struct fields use the shared
[struct property registration contract](../../Runtime/ObjectSystem/PropertyReflection.md#struct-property-registration).
The resolved `DStruct` owns value layout and operations for direct, fixed-array,
and nested container descriptors.

`DENUM()` declarations are explicit reflected enum opt-ins. `DENUM(DisplayName = "...")`
optionally supplies the editor-facing type label. An enumerator can similarly use
`DMETA(DisplayName = "...")` immediately after its identifier and before any
initializer. `DMETA` is valid only there; duplicate or unknown keys, malformed
strings, and annotations outside a reflected enum are DHT errors. DurinHeaderTool
exports reflected enums as `Kind: "enum"` symbols, records scoped/unscoped form
and underlying type metadata, and emits `Z_Construct_DEnum_*` helpers plus
generated value tables. DHT reads names and metadata in declaration order.
Each entry uses `static_cast<::uint64>(::Namespace::Enum::Item)`, so the
target compiler evaluates implicit values and initializers. Parenthesize
initializers containing commas outside parentheses, brackets or braces,
including commas between template arguments. Reflected enum fields also generate `FEnumProperty`
metadata that points at the corresponding `DEnum`.
Generated enum sources additionally install an `FNativeEnumRegistration` keyed
by the actual C++ enum RTTI identity. `StaticEnum<T>()` uses this resolver without
requiring forward declarations of unscoped enums. The target compiler supplies
the runtime enum underlying type and size through `NativeEnumUnderlyingType<T>()`
and `sizeof(T)`.
The generated registration unregisters on module retirement. Function enum
parameters and container keys use exact `DEnum` identity rather than integer
coercion; soft/weak parameters use their existing typed property accessors and
preserve non-owning GC behavior.

## Related documentation

- [Runtime reflection](../../Runtime/ObjectSystem/ReflectionSystem.md)
- [Build system](../Build/BuildSystem.md)
