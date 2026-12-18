# Reflection Generation

Summary: Define DurinHeaderTool parsing, symbol exports, and generated C++ contracts.

Last reviewed: 2026-12-18

## Parsing Scope And Generated-File Naming

DurinHeaderTool is a reflection metadata extractor, not a standalone C++ compiler
or a complete semantic analyzer. Full Reflection has a hermetic semantic boundary:
the current configured reflected header, the versioned DHT built-in prelude, and
canonical reflected-symbol exports. DHT blanks every ordinary `#include`
directive before invoking libclang while retaining its newline, so an included
project, third-party, generated, or system header cannot change extraction or
source locations.

Reflection marker ownership follows the physical source file. Each configured
reflected header is responsible for markers written directly in that header;
ordinary included headers are neither semantic inputs nor diagnostic targets. A
reflected header is checked by its own DHT parse. Reflection markers must be
written directly in that configured header rather than introduced indirectly by
another macro. DHT hot-path AST traversal preserves this boundary and does not
recursively lint another physical file.

The built-in prelude owns fundamental Durin aliases, supported parser macros,
container declarations, and intrinsic parser types. Reflected exports provide
synthetic class, struct, and enum declarations for cross-header references. A
type alias, conditional macro, base class, or `DPROPERTY()` type whose required
meaning exists only in an ordinary included header is rejected with a stable
non-hermetic-dependency diagnostic. Meanings declared directly in the current
header remain valid.

Preprocessor dependency checks use lexical code positions. Directive examples in
comments or string literals do not affect conditional validation or the set of
locally defined macros. Comments surrounding real directives or inside their
conditions are whitespace, and diagnostics retain original source line numbers.

For a `DCLASS` with bases, only the first declared base participates in
reflection. Its name must resolve to an exported class. Later bases supply
native C++ behavior only, even when they also have reflected declarations.
They contribute no inherited reflected functions. If Clang omits an unknown
first base during error recovery, DHT keeps the original spelling for lookup
and diagnostics. A native base of a `DSTRUCT` does not create a reflected
class relationship.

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
chain, and sorted exported candidates; export-map insertion and worker order do
not affect the result.

When libclang provides a declaration identity, DHT verifies it against the
available reflected exports and required kind. Source spelling remains
authoritative for explicit container shape and intrinsic Durin math aliases.
A `using` declaration written in the
reflected header can therefore participate through libclang, while an alias or
namespace import supplied only by a stripped ordinary include remains outside
the hermetic boundary and is rejected.

Property template names may be separated from `<` by whitespace or comments.
DHT checks the original arguments at each container level before stripping
qualifiers. Soft and weak object properties require unqualified class targets
both directly and inside vectors or map values.

Clang translation units are parsed without function bodies. Reflection consumes
declaration signatures, fields, constructor and destructor declarations, enum
constants, and annotation attributes; inline implementation bodies are outside
the reflection model and must not be made an extraction dependency.

Source scanning recognizes digit separators inside numeric preprocessing tokens,
including decimal, hexadecimal, binary, octal, and floating-point spellings.
Separators in ordinary initializers or skipped function bodies cannot hide later
reflection markers. Numeric value validity remains the native compiler's concern;
character literals and their encoding prefixes retain their own lexical state.

Each header parse owns a `HeaderSourceContext` for its immutable source snapshot.
Preprocessor validation, property recovery, type-range queries, generated-body
lookup, base-declaration lookup, and function-marker admission share its scanner
and a lazily created line table. Scope bounds and generated-body lines are computed
once on demand. Unchanged masking results retain the original source object so
per-type context checks use identity rather than repeated whole-text comparisons.

Annotation rewriting collects include removals and reflection markers in one
scan of the original snapshot. It validates marker families in the order
`DMETA`, `DCLASS`, `DSTRUCT`, `DENUM`, `DPROPERTY`, `DFUNCTION` and
`GENERATED_BODY`, preserving source order within each family. Replacements
retain line counts. Marker diagnostics and synthetic names use original
columns even when earlier markers share a line. DHT records `DMETA` locations
and `DFUNCTION` lines during this scan and filters them using Clang's skipped
ranges before checking marker ownership.

Conditional-branch masking creates a new context only when its text differs.
Each context belongs to one header, parse call, target and runtime variant.
Explicit reuse with different source text is rejected.

For each reflected class or struct, DHT matches direct `DPROPERTY` declarations
to Clang fields by declaration line and name within the original record scope.
Marker expansion can shift columns on the same line. Nested types and method
bodies do not contribute fields to the enclosing record. DHT keeps Clang
field order, then appends missing fields in source order. Source recovery
accepts literal array extents and requires Clang to evaluate other extents.
When both paths identify a reflected type, their identities must agree before
DHT constructs the property and applies its annotation.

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

The parser may therefore use a partial Clang translation unit that contains
diagnostics unrelated to the reflection declarations being extracted. Such
diagnostics do not by themselves make reflection generation invalid, and
reflection generation does not require a diagnostic-free translation unit,
source locations for referenced types, or canonical fully qualified spellings
for every referenced type. DHT's contract is to extract the supported reflection
markers and the declaration information required by the generated metadata. A
failure is relevant when that required information cannot be extracted, not
merely when Clang cannot completely compile the surrounding header.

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
state, parser-worker scheduling, cache invalidation, output repair, and logging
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
model. Exports are used for symbol resolution during parsing/generation, not as
the full runtime reflection database.

Export checks declaration boundaries, preprocessor dependencies, inheritance
and reflected function signatures. It skips property collection
and ignores balanced metadata payloads on types, fields, methods and enum
values. Malformed delimiters can still prevent declaration discovery.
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
can introduce reflection. DHT uses one native-signature validator for annotated declarations and unannotated overrides;
it rejects incompatible hiding and overrides of reflected final declarations
across header/module boundaries. Tests and benchmarks use
[`reflection_snapshots.py`](../../../Engine/Source/Programs/DurinHeaderTool/reflection_snapshots.py)
to collect diagnostic dependencies from a resolved header and available symbols.
Production generation uses module export digests for invalidation. The hermetic synthetic
prelude exposes supported ancestor method declarations; ordinary includes and
method bodies remain outside extraction. Generated invokers live inside the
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
export pass can defer named type resolution. Synthetic declarations and native
writers derive C++ spellings from the resolved types.

Function `Signature` is a strict object containing `Const`, `Return` (a canonical
supported value type, including `Void`), and ordered `Parameters` entries with
`Type` and `Passing` (`Value`, `ConstReference`, or `Reference`). Parameter names
are presentation details rather than override identity. Synthetic ancestor
declarations reproduce these types and qualifiers, so cross-header implicit
virtual overrides and incremental dependencies include the complete signature.
Physical offsets and size are computed by the target compiler, never exported
from the hermetic parser's synthetic type sizes.

Primitive function types remain canonical kind strings. Composite types are
strict recursive objects: `Struct`/`Enum`/`Object`/`ObjectPtr`/`SoftObject`/`WeakObject` contain a fully qualified
`Name`, `Array` contains `Inner`, and `Map` contains `Key` and `Value`. Export
resolution resolves names across the complete module/dependency symbol set;
unreflected or wrong-kind references fail before generation. Function-only type
dependencies include nested and return types in these diagnostic snapshots.
The hermetic prelude declares all referenced identities before ancestor methods.

Private export-phase state v5
retains unresolved bare names as `Named` until the complete symbol set resolves
them to `Struct` or `Enum`, including map keys. Resolved exports reject `Named`
and unsupported map keys. Tool identity v38 invalidates previous generated
sources and cached parse models. Primitive spellings, object
wrappers, and reference qualifiers share the same function type definitions
between parsing, synthetic ancestor declarations, and generated thunks.

Export and Reflection share the function type parser for nested arrays,
maps, object wrappers, depth, arity and qualifiers. Empty template arguments
are invalid. Export balances template brackets when splitting parameters,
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
private phase state. Unchanged public exports retain their bytes and timestamps.
Export generation reparses only changed headers, reusing raw symbol projections
(including empty ones) for other headers.

### Export declaration grammar

Export reads source directly. Its CLI, workers and private state require
neither the Clang bindings nor the native library. Full Reflection still uses
Clang. The public export schema remains v13. Change the Export grammar version
when changing the raw projection or its interpretation.

- Write markers directly in global scope or named namespaces. Nested and
  inline namespaces contribute to the qualified name. Each qualified name
  must be unique. An anonymous scope cannot own a reflected type.
- Mark a class or struct with `DCLASS`, a struct with `DSTRUCT`, or an enum
  with `DENUM`. The optional module API macro precedes the name. A record
  may be `final`. Only the first named `DCLASS` base contributes to reflection.
  Additional bases and native struct bases contribute no symbols. Scoped enums
  default to `int`. Explicit underlying types include `int`, `unsigned char`
  and Durin fixed-width integer names inside `Durin`.
- Inside a `DCLASS` record, Export reads only `DFUNCTION` methods. It records
  the name, line, parameter and return types, `const`, virtual and final
  status. Parameters must be named. A trailing return type, plain `noexcept`,
  `override`, and balanced inline bodies are accepted. Unmarked overloads
  contribute nothing. Full Reflection owns metadata, fields and default values.
- Ordinary declarations and unknown calls need no registration. The scanner
  tracks delimiters, comments and literals so they cannot consume the next
  marker. Macros must not wrap reflected declarations or change their scope.
  Export never expands macros or follows includes.
- Conditions accept `0`, `1`, a DHT flag or target macro, or `defined(NAME)`
  with optional leading `!`. Use `#ifdef`, `#ifndef`, nested blocks, `#elif`
  and `#else` for alternatives. Zero-valued flags remain defined. The active
  definitions include `_DHT_PARSER`, `_DHT_EXPORTS_PARSER`, `NDEBUG`, the two
  runtime variant flags and target predefines. Compound expressions, local
  macro conditions and line continuations are unsupported. DHT checks
  non-hermetic dependencies even inside inactive blocks.

An unsupported marked declaration, ambiguous conditional or broken delimiter
stops the export before publication. Only a complete scan can produce an empty
symbol set. Inactive text is masked without moving source lines.

Resolution merges the complete module
projection and dependency exports in deterministic header/name order. The
export writer sorts JSON object keys recursively so fresh and cached function
summaries produce identical bytes. Arrays preserve declaration order. Timestamp
and size are a cheap guard for content hashing: touching unchanged content only
refreshes cached filesystem metadata.

`CoreDObject` uses `DObject/MirrorExportTypes.h` under `_DHT_EXPORTS_PARSER` to publish intrinsic core types such as `Durin::DObject`, `Durin::DType`, `Durin::DStructBase`, and `Durin::DClass` without generating duplicate runtime class registration for those intrinsic types.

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
generated value tables. Reflected enum fields also generate `FEnumProperty`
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
