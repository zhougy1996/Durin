# Reflection Generation

Summary: Define DurinHeaderTool parsing, symbol exports, and generated C++ contracts.

Last reviewed: 2026-12-19

## Parsing Scope And Generated-File Naming

Write reflection markers directly in `.h` or `.hpp` files under an enabled
module's `Public` or `Private` directory. Discovery selects headers containing
active `DCLASS`, `DSTRUCT` or `DENUM` markers, including `DCLASS(ExportOnly)`.
Bare identifiers do not count as calls. Discovery and generation accept UTF-8
with or without a BOM and normalize line endings. Discovery skips foreign
platform directories. Guard the generated include with the
same condition when all reflected types in a file are conditional. DurinHeaderTool
(DHT) reads active declarations, skips ordinary includes and does not expand
macros. Unmarked declarations and standalone macro calls need no registration.
Macros cannot wrap reflected declarations or change their scope. The native
compiler checks ordinary C++ semantics.

Each header produces `<Header>.gen.h` and `<Header>.gen.cpp` in a flat module
directory. Output names must be unique, including the reserved `<Module>.module.gen.cpp`.
Windows and macOS treat names differing only in case as the same output.
`GENERATED_BODY()` uses line numbers, so header edits remain inputs even
when exported symbols are unchanged.

### Conditional declarations

Export and Reflection select the same branches for a given runtime variant
on every platform. The target platform still affects module selection,
output paths and cache identity.

- DHT recognizes `0`, `1`, a DHT flag or `defined(NAME)` with optional
  leading `!`. It supports nested `#if`, `#ifdef`, `#ifndef`, `#elif`, `#else`
  and `#endif`. Zero-valued flags are defined. Known names are `_DHT_PARSER`,
  `NDEBUG`, `DURIN_WITH_EDITOR` and `DURIN_WITH_EDITORONLY_DATA`.
- Platform macros, local macro conditions and compound expressions are opaque.
  When such a condition determines which branch runs, DHT skips all remaining
  alternatives in that group, including `#else`. A reflection marker there
  raises a diagnostic identifying the condition and the marker line. Move
  the reflected declaration outside the conditional and guard native code
  separately. A known inactive branch such as `#if 0` contributes no markers.
- Comments and string literals cannot introduce directives or markers.
  Masking preserves source offsets and line numbers. Line continuations
  in code and changes to DHT flags are unsupported. Numeric digit separators
  are distinct from character literals, including in skipped function bodies.

### Types and inheritance

Use `DCLASS` for a class or struct, `DSTRUCT` for a struct and `DENUM` for an
enum. A record may have decimal alignment such as `alignas(64)` before the
optional module API macro and name, and may be `final`. Scoped enums default
to `int`. Explicit underlying types include `int`, `unsigned char` and Durin
fixed-width integer names inside `Durin`.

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

Lookup applies recursively to pointers, wrappers, arrays and map keys and
values. DHT reports lookup failures with the source spelling, declaring
namespace, allowed kinds, lexical search path and sorted candidate names.

### Properties and aliases

Intrinsic spellings, including Durin math aliases, keep their registered
meaning. DHT collects simple `using Name = Type;`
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

Reflection validates active marker payloads in source order. Source offsets
distinguish occurrences even on a shared line. Unattached method or enumerator
annotations, namespace-scope properties and duplicate direct `GENERATED_BODY`
markers prevent publication.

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
unresolved expressions. An unknown extent cannot become a scalar.

Property binding stores the resolved symbol key for each referenced type.
Generated code uses the member's `decltype` for top-level operations and
resolved child types for nested operations. Global targets retain the
leading `::` in C++. The compiler determines element size.

### Constructors and destructors

A zero-parameter constructor selects default construction. The initializer
path accepts one `FObjectInitializer` parameter, optionally with a default.
Additional parameters disqualify it even when defaulted. An explicit
destructor suppresses the generated destructor. Abstract classes omit
construction glue.

## Build Integration

DHT exports module symbols before generating reflection code. See
[Generated Metadata Flow](../Build/BuildSystem.md#generated-metadata-flow)
for scheduling, shared outputs, cache ownership, invalidation and recovery.

## Symbol Model

A reflected type's identity is its fully qualified C++ name. Export rejects
duplicate identities across module headers and reports both paths.
Helpers live in the type's owning namespace. Their local spelling depends
only on the reflected kind and short name.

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

Each reflected module publishes `<Module>.export` as JSON with `SchemaVersion`
13, `Module` and a `Symbols` map keyed by fully qualified name. Object keys
are sorted and arrays preserve declaration order.

| Symbol fields | Meaning |
| --- | --- |
| `Kind`, `ShortName`, `QualifiedName` | Reflected kind and identity |
| `Namespace`, `NamespacePath` | Namespace and ordered segments with `Name` and `IsInline` |
| `Header`, `API` | Declaring header and module API macro |
| `BaseQualifiedName` | Resolved primary class base, empty when absent |
| `IsScoped`, `UnderlyingType` | Enum declaration information |
| `Functions` | Reflected methods declared on this class |

Both phases read the same declarations. Invalid declaration boundaries,
ambiguous conditionals controlling markers and broken delimiters can stop
discovery. Export resolves bases and method signatures against the complete
module and its dependencies. Reflection validates field types, metadata,
defaults and enumerator annotations. A successful Export can therefore
precede a Reflection error. Failed validation preserves the last successful
output of that phase.

`CoreDObject` publishes intrinsic classes through empty `DCLASS(ExportOnly)`
declarations in `DObject/MirrorExportTypes.h` under `#ifdef _DHT_PARSER`.
These declarations accept no other specifiers and generate no registration.

### Reflected functions

Each `DFUNCTION` entry records `Name`, `Signature`, `Virtual`, `Final` and
declaration `Line`. Plain `noexcept`, `override` and balanced inline bodies
are supported. Changing a default updates the owner's code without invalidating
dependents when exported summaries, including line numbers, remain unchanged.

A reflected name belongs to one declaring class along each inheritance chain.
After resolving exports DHT rejects repeated annotations, including transitive
and cross-module declarations. Remove the derived annotation for a compatible
virtual override. An unrelated action needs a distinct name. Ordinary overloads
in the declaring class remain legal. A native method with no reflected ancestor
can introduce reflection. DHT checks annotated methods and unmarked members
with inherited names against the same signature. A matching virtual slot
accepts an implicit override without a repeated `virtual` or `override`.
DHT rejects incompatible hiding and overrides of reflected final declarations
across header and module boundaries. Invokers in the class statics helper
select the exact typed member pointer.

Function `Signature` is a strict object containing `Const`, `Return` (a canonical
supported value type, including `Void`), and ordered `Parameters` entries with
`Type` and `Passing` (`Value`, `ConstReference`, or `Reference`). Parameter names
are presentation details. The resolved primary base chain supplies the
signatures for cross-header override checks and incremental dependencies.
The target compiler computes physical offsets and sizes.

Primitive function types remain canonical kind strings. Composite types are
strict recursive objects. `Struct`, `Enum`, `Object`, `ObjectPtr`, `SoftObject`
and `WeakObject` contain a fully qualified
`Name`, `Array` contains `Inner`, and `Map` contains `Key` and `Value`. Export
rejects unresolved names, wrong-kind references and unsupported map keys.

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

## Generated Header Contract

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

The `DCLASS` specifiers `AsyncConstruct`, `AsyncRestore`, `AsyncValidate` and
`AsyncPostLoad` declare independent native capabilities. DHT emits the
corresponding `EClassFlags` only on the declaring class. Any combination is
allowed. Duplicates are errors. An omitted flag leaves
that operation on the object owner. See the
[loading contract](../../Runtime/Assets/Packages/ObjectLoading.md#private-construction-and-restore).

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

Generated function statics emit ordered `TNativePropertyParams<T>` records
and `FFunctionLayoutParams` for the compiler-defined aggregate layout and
lifecycle. `FFunctionParams` references these records. Role flags identify
inputs, references and returns. See [Native function reflection](../../Runtime/ObjectSystem/FunctionReflection.md)
for construction, linking and runtime registration.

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
