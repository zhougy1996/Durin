# Property Reflection

Summary: Define reflected property authoring, registration, value access, containers, and serialized field compatibility.

Modules: CoreDObject

Last reviewed: 2026-12-31

For type ownership and registration, see [Reflection system](ReflectionSystem.md).
Struct value capabilities are defined by [Reflected struct operations](StructOperations.md).

## Property Metadata

`DPROPERTY()` supports the following value families, including fixed C arrays
where permitted by the family's authoring restrictions:

| Family | Reflected values |
| --- | --- |
| Scalar | `bool`, fixed-width signed/unsigned integers, `float`, `double`, `std::byte` |
| Text and identifiers | `std::string`, `FName`, `FGuid` |
| Enum and struct | Reflected enums and `DSTRUCT` values, including intrinsic math structs |
| Object reference | `DObject*`, `TObjectPtr<T>`, `TSoftObjectPtr<T>`, `TWeakObjectPtr<T>` |
| Container | `std::vector<T>`, `std::unordered_map<K, V>` |
| Opaque storage | Direct `FByteBuffer` and distinct `FEditorBulkData` fields |

`FField::GetClass()` identifies the concrete field by its shared `FFieldClass`.
Use `IsA<FNumericProperty>()` for a family and `CastField<FInt32Property>(Field)`
for a checked downcast. Each class records its immediate parent. `GetKind()`
reads the class's compact tag for format mappings, diagnostics and filters.
Properties have no per-instance kind or cast mask.

Concrete properties implement `CompareValue`, `ValidateBounds`, `BuildTypeName`
and `SerializeValue`. Linked fields cache the result of `GetTypeName()`.
Scalar comparisons use the native value size. The stride locates the next
element and may include padding. `SameType` compares field classes. Subclasses
compare referenced descriptors, object storage and nested property types.
`CanSerializeFromTypeName` checks the stored encoding against the destination
type, including fixed-array extent and ordered container parameters.

`VisitInnerFields` enumerates direct container descriptors in order (array
element, or map key then value). Callers decide whether to descend into a
referenced struct and how to handle cycles and field flags.

`FProperty` holds flags, array dimension, offset and element stride. Typed
properties additionally resolve referenced classes, enums, structs or nested
element descriptors. `DObject/Property.h` owns the common base and value access
helpers. `DObject/DurinPropertyTypes.h` defines the concrete classes including
`FByteProperty`, `FBlobProperty` and `FBulkDataProperty`.

`FObjectPropertyBase` owns the target class shared by hard, soft and weak
references. Use `CastField<FObjectPropertyBase>` and `GetReferencedClass()`
for this constraint. Only `FObjectProperty` exposes `IsObjectPtrWrapper()`.
Membership in the reference family alone does not imply a GC edge.

`FBulkDataProperty` stores its serialization and equality callbacks at
construction. Registration validates both callbacks before publishing the
field. See [Package bulk data](BulkData.md) for resource and persistence rules.

`DPROPERTY(AlwaysSerialize)` marks a required wire field. Delta serialization
emits its complete value even when equal to the paired default. This flag is
independent of editor presentation and persistent Forced overrides.
`Transient` still excludes a field from authored serialization.

### Typed Authoring Metadata

First-party property presentation and numeric authoring constraints are written
as ordinary `DPROPERTY` specifiers:

```cpp
DPROPERTY(Edit, DisplayName = "Exposure", ToolTip = "Camera exposure bias.",
    Category = "Camera", Units = "Unitless", Step = "0.1", Precision = 2,
    ClampMin = "-10", ClampMax = "10", UIMin = "-5", UIMax = "5")
float Exposure = 0.0f;
```

`DisplayName`, `ToolTip`, and `Category` accept non-empty quoted strings on a
reflected direct or fixed-array field. `Units`, `Step`, `Precision`,
`ClampMin`, `ClampMax`, `UIMin`, and `UIMax` require `Edit` and apply to scalar
integer/float properties and the components of the intrinsic float/double
vectors and quaternions. They do not apply to bool, string, enum, object,
container, matrix, or arbitrary struct properties. Numeric metadata on a
containing property never implicitly flows into Array/Map elements or nested
struct fields.

`Units` accepts `Unitless`, `Percent`, `Degrees`, `Radians`, `Seconds`,
`Milliseconds`, `Meters`, `Centimeters`, `Millimeters`, or `Kilometers`.
`Step` must be positive and finite. `Precision` is limited to 0..9 for float
values and 0..17 for double values. UI bounds must be ordered and remain inside
hard bounds when both are present. A decimal float spelling is converted once
to its declared float or double channel; integer spellings must be integral and
fit the exact declared width. Consequently full-range `uint64` metadata never
passes through `double`.

DHT rejects duplicate selected keys, malformed or non-finite numbers, invalid
units, inapplicable keys, and inconsistent ranges with a source-located
`DHT-META` diagnostic. A selected typed key may not also be supplied through
`MetaData`; unrelated extension metadata remains supported. Generated
`FPropertyMetadataParams` records keep signed, unsigned, float, and double
numbers in distinct channels. Registration validates hand-authored records.
`DisplayName`, `ToolTip` and `Category` live in the optional field metadata map
and are read through `GetMetaData()`. A property with units, precision, step
or ranges owns an immutable `FPropertyNumericMetadata` record. Otherwise
`GetNumericMetadata()` returns null, and numeric controls use their defaults.

`ClampMin` and `ClampMax` constrain new editor-authored proposals through
`ValidatePropertyEditValue()`, which returns `std::expected<void, FPropertyEditValueError>` with
owned property routes, array bounds, and exact numeric channels. Formatting is
explicit through `ToString`. Validation happens on detached
draft storage before an edit session or transaction mutates the object. Package
loading deliberately does not call this property-edit validator and therefore does
not clamp or repair historical data. `UIMin` and `UIMax` only configure editor
presentation.

## Value Access And Inheritance

`DStructBase::ForEachProperty()`, `FindPropertyByName()`, and the reflected value
iterator use `EPropertyScope`. `DeclaredOnly` selects the current declaration.
`IncludeInherited`, the default, follows `GetSuperStructBase()` and visits
the oldest base first, in declaration order within each type. Function descriptors have
no super struct. Inherited methods reuse the declaring descriptor and its layout. Registration
rejects a current reflected property name that hides an inherited property.
Layout and chain changes use checked APIs and are rejected after `Link()`.

`FProperty::ContainerPtrToValuePtr<T>(...)` and `GetValuePtr(...)` address a
field within its owner. `FObjectProperty` reads and writes hard references
through `GetObjectPropertyValue(...)` and `SetObjectPropertyValue(...)`.
`FSoftObjectProperty::GetSoftObjectPtr(...)` exposes the bounded untyped wrapper;
use `ToSoftObjectPath()` and assignment from `FSoftObjectPath` for authored identity.
`FWeakObjectProperty::GetWeakObjectPtr(...)` exposes its exact wrapper and expected
class. `FStringProperty` provides a `std::string*` helper.

Array and Map access uses the checked [container operations](#container-properties).
The `Resize`, `Insert`, and `RenameKey` convenience APIs return
`std::expected<void, FPropertyContainerError>` with backend codes, unavailable
lifecycle requirements, owned property/Struct identities, and bounds/counts.
Map keys remain immutable in place; edits copy, validate uniqueness, and rename
the node to preserve hashing and equality invariants.

## Soft And Weak References

DurinHeaderTool recognizes direct and fixed-array `TSoftObjectPtr<T>` fields and
soft values nested through supported Array, Map-value, and reflected-struct
paths. `T` must resolve to a reflected `DObject` subclass. Raw wrapper aliases,
unresolved or non-object targets, soft Map keys, and unsupported qualifiers are
rejected rather than emitted with incomplete metadata. `FSoftObjectProperty`
is a distinct property kind: serialization and editor access use its exact
authored `FSoftObjectPath`, while GC deliberately excludes it from the strong-reference
schema. DHT also recognizes typed `TWeakObjectPtr<T>` in direct, fixed-array,
Array, Map-value, and reflected-Struct positions. Weak Map keys are invalid.
Generated weak properties retain exact wrapper lifecycle operations and the
expected class. Use `DPROPERTY(Transient)` for a runtime cache or
`DPROPERTY(Edit)` for an editable persistent link. Both are non-owning.
See the [package reference model](../Assets/Packages/AssetPackages.md#reference-model)
for load dependencies.

## Leaf Property Registration

Owner property arrays hold `const FPropertyParamsBase* const*`. Each concrete
descriptor fixes its `Kind` for construction. The plain property list pairs
each native type with a concrete class and a generation tag. Handwritten fields
select that class directly, for example `FInt32Property`. Only the concrete
descriptor families can construct or copy the common header. This prevents
slicing a descriptor into a standalone header that lacks its payload. The
registration boundary still validates caller-supplied accessors, metadata,
resolvers and storage operations.

`FProperty` dispatches construction, destruction and copying through `FValueOps`.
A struct uses its referenced `DStruct` for layout and `FDStructOps` for behavior.
Other properties borrow one immutable `FStorageOps` table containing layout and
behavior. The table must outlive the property. Generated descriptors use static
tables, so temporary parameter records can expire after registration.
Function parameters use the same operations as members. The function frame
still constructs and destroys the complete native argument block.

Bool, Byte, fixed-width integers, floating-point values, String, Name and Guid
use `TPlainPropertyParams<TValue>` aliases. The C++ value type determines the
kind for both reflected members and native function parameters. Generated
records supply field identity, flags, array dimension, offset and optional
metadata. Intrinsic registration can use `WithAccessors(...)` to provide paired
accessors with offset zero.

Enum records add one `DEnum` resolver. The resolved descriptor is the authority
for the supported underlying kind and size. Object records use
`FObjectPropertyParams::Raw<T>(...)` or `ObjectPtr<T>(...)` and add one class
resolver. Those factories install exact `T*` or `TObjectPtr<T>` size,
alignment, value operations, and logical get/set callbacks. Consequently
`FObjectProperty` never interprets `TObjectPtr<T>` storage as `FObjectPtr`;
Archive, Engine, and GC still use `IsObjectPtrWrapper()` to preserve the
intentional raw-versus-strong-reference policy distinction.

Every built-in leaf property supports default construction, destruction, copy
construction, and copy assignment. Scalars and Enums use their exact fixed
type, String/Name/Guid use their C++ value type, raw Object defaults to null,
and ObjectPtr operations use the declared wrapper specialization. Fixed arrays
apply those operations per element through the property stride. Custom `None`
registrations pass a stride and a typed storage table such as `&TNativeValueOps<T>`
to `FGenericPropertyParams`.

Generated leaf records do not emit element-size expressions. Plain aliases own
their exact C++ value type, Enum records resolve their underlying type, and
Object/SoftObject factories instantiate their declared storage type. Reflected
struct properties likewise emit no element-size expression because their
resolved `DStruct` owns size and alignment. The target compiler determines
the storage layout. For fixed arrays whose extent requires evaluation, the
generated descriptor reads the dimension from the declared member type.
See [Reflection Generation](../../Development/Tooling/ReflectionGeneration.md#parsing-scope-and-generated-file-naming).

## Struct Property Registration

Struct-property registration describes schema and field access, while the
referenced `DStruct` describes the value stored there. The typed parameter
record fixes the kind to `Struct`. Runtime construction validates the resolver,
the resolved descriptor and its size and alignment,
the optional accessor pair, and the optional metadata pair before publishing
the property. `FStructProperty` retains the resolved descriptor and derives its
element stride from that descriptor rather than from generated C++ layout or
lifecycle callbacks.

DurinHeaderTool authors direct and nested records automatically. External
intrinsic registration uses the same contract: construct
`FStructPropertyParams` with name, flags, array dimension, byte offset, and a
resolver returning the referenced `DStruct`. Use
`FStructPropertyParams::WithAccessors(...)` only when the containing type must
expose paired mutable/const accessors instead of a byte offset; accessor-backed
records keep offset `0`. Optional metadata is the final pointer/count pair.
Neither form supplies value construction, destruction, copying, size, or
alignment. The intrinsic struct's own `FStructParams` and `FDStructOps` remain
the authority for those facts.

Struct loading resolves accessor-backed fields through their accessors.
This supports matrix columns without assuming a portable GLM column offset.

## Byte And Blob Properties

`std::byte` is a distinct reflected one-byte leaf. It is not numeric: generic
property editing presents hexadecimal byte data and does not apply arithmetic,
range, or decimal controls. Fixed C arrays of `std::byte` retain fixed-array
shape.

A direct `FByteBuffer` is generated as one owned Blob property with logical
Archive kind `Bytes`; it is not an `FArrayProperty` and exposes only a read-only
byte-count summary in generic Details. `std::vector<std::byte>` is the private
implementation of `FByteBuffer`, not a second reflected spelling. Blob
construction, destruction, copy, exact equality, snapshots, duplication, and
Archive loading operate on the complete array. Blob values contain no object
references and cannot be Map keys or targets of indexed authored overrides.

`std::vector<uint8>` remains the existing numeric `Array<UInt8>` contract.
DurinHeaderTool does not infer Blob intent from a field name or size. Blob
properties admit only a direct field: nested Blob containers, custom
allocators, and Blob Map participation are rejected during generation.
`FByteView` and `FMutableByteView` are borrowed API types and are not reflected
properties; reflected byte storage must use `FByteBuffer`.

## Container Properties

DurinHeaderTool currently recognizes these standard library container spellings for `DPROPERTY()` fields:

- `std::vector<T>`
- `std::unordered_map<K, V>`

`std::vector<T>` creates an `FArrayProperty` whose `Inner` points at the generated property metadata for `T`.

`std::unordered_map<K, V>` creates an `FMapProperty` whose `KeyProp` and `ValueProp` describe the key and value types.

Generated `FArrayPropertyParams` and `FMapPropertyParams` describe the nested
properties and resolve an immutable binding for the concrete default-form
`std::vector<T>` or `std::unordered_map<K, V>`. The binding owns native type
erasure. Its callbacks are private and do not participate in logical type
identity or the serialized schema.

Bind `FScriptArrayHelper` or `FScriptMapHelper` to the property and its native
value address from `GetValuePtr(Container, ArrayIndex)`. Use the corresponding
`FConstScriptArrayHelper` or `FConstScriptMapHelper` for read-only access.
Every array provides dense indexing and traversal. Every map provides
lookup and single-pass traversal. Structural mutation invalidates borrowed
entry addresses. `FindMutableEntry` exposes a const key and a writable mapped
value and clears both addresses on failure. Change keys through `RenameKey`.

Fallible operations return `EContainerOpResult`. Growth needs default construction
and relocation. Shrinking remains available independently. `MoveElement` uses
existing indices and preserves the order of intervening elements. The vector
adapter moves in place when moves cannot throw and otherwise stages a reordered
copy for copyable elements. Map insertion and renaming copy-construct keys
and values without requiring assignment.

`FReflectedValueStorage` owns temporary containers. The adapters check nested
element copyability and implement assignment by copying and swapping, so
failed copies leave the destination intact. Copies own independent storage
and preserve normal object reference semantics.

[Archive reads](Serialization.md) bound counts before allocation and reject
duplicate map keys. Staged loads commit by nonthrowing swap after all elements
succeed. A transaction can start from a copy of the parent array to preserve
omitted fields. Package loading into unpublished storage can decode directly
when no parent values need to be preserved.

Containers may be nested up to `MAX_CONTAINER_PROPERTY_DEPTH` in DurinHeaderTool, currently 4. For example:

```cpp
DPROPERTY()
std::vector<std::vector<int32>> NestedScores;

DPROPERTY()
std::unordered_map<std::string, std::vector<DObject*>> Groups;
```

Only the top-level field uses `STRUCT_OFFSET`. Nested inner/key/value properties use offset `0` because they describe an element type, not a field within the reflected class. Struct descriptors at either level still resolve the same referenced `DStruct` and do not carry local value-operation thunks.

Container key restrictions are intentionally stricter than value restrictions. Map keys may be numeric, `bool`, `std::string`, `FName`, `FGuid`, reflected enum, or reflected struct values. Object references and containers cannot be keys. Array elements and Map values accept supported leaf, reference, struct, and nested-container kinds within their authoring restrictions and the depth limit.

Canonical Map output orders entries by logical key token independently of
bucket layout and insertion history. Struct keys require complete reflected
fields recursively drawn from the supported key domain. Hidden state, custom
identity or custom serialization disqualifies a Struct key. Archives that
request `CanonicalMapOrder` receive canonical traversal. Package capture may
supply entries in any order to the DAST writer.

Unsupported `DPROPERTY()` types fail DHT with stable diagnostics. This includes
unknown templates, smart pointers, non-reflected object pointers, references,
containers nested deeper than the configured limit, and aliases whose meaning
is available only from a neutralized include. `std::vector<bool>`, custom vector
allocators, custom unordered-map hash/equality/allocator arguments, and
unsupported Map key kinds are rejected during generation rather than failing
later in generated C++.

Runtime nested metadata can be walked with `ForEachNestedProperty(...)`. The helper visits array inner properties and map key/value properties recursively. Nested properties also expose their containing property through `FProperty::GetOwnerProperty()`.

## Serialized Property Aliases

Load-local bindings reuse canonical schema identity and typed compatibility routes,
while container positions and consumption remain per object. Reflection metadata
must remain immutable during a load; replacement invalidates its scoped bindings.
Ownership and unregistered-metadata fallback are defined in
[Object Package Loading](../Assets/Packages/ObjectLoading.md#binding-ownership).

A durable reflected field may declare read-only compatibility names when its C++
member is renamed:

```cpp
DPROPERTY(LegacyNames = "OldExposure;ExposureValue")
float ExposureEV = 0.0f;
```

DHT requires an explicitly quoted semicolon-separated list of unqualified C++
identifiers. Within one declaring class or struct, an alias must differ from its
property's current name and must not collide with any current property name or
another property alias. Only properties with aliases allocate a name list.
`GetLegacyNames()` exposes a read-only span. Linking checks current names and
aliases together within the declaring type.

`FindPropertyByName(...)` remains current-name-only. Serialized readers use
`FindPropertyBySerializedName(..., EPropertyScope::DeclaredOnly)` on the field's declaring class or
struct, and canonicalize a recognized alias to the property's current name at
the bytes-to-runtime boundary. Type signatures are still checked independently;
an alias permits a rename only and does not make a type change compatible.
Canonical saves, authored-override paths, compatibility catalogs, and reference
routes use the current property name. If one stored schema contains both a
current name and an alias that resolve to the same property, the schema is
rejected as ambiguous rather than applying two values in record order. Moving a
field between declaring types is not covered by property aliases.

## Deprecated Properties

Use a deprecated property when a stored field cannot be handled by a
`LegacyNames` rename because its logical type or meaning changed:

```cpp
DPROPERTY()
float Distance = 0.0f;

DPROPERTY(Deprecated)
int32 Distance_DEPRECATED = 0;
```

`IsDeprecated()` reads the explicit `Deprecated` flag. A deprecated field must
end in `_DEPRECATED` and cannot be `Edit` or `Transient`. `GetDeprecatedName()`
derives the historical name on demand by removing the suffix. Deprecated
properties accept no migration targets, custom-version domains or version bounds.

Routing is exact on declaring type, inferred historical name, and logical type
signature. The loader tries a matching current field first, then historical
routes. An old integer `Distance` loads into `Distance_DEPRECATED` while the current float
`Distance` remains untouched. The owning class performs semantic conversion in
`PostLoad`; reflected structs do so in `PostDeserialize`. Those callbacks can
use `WasDeprecatedPropertyLoaded` to distinguish a consumed old route from an
unloaded deprecated member holding its C++ default. Any rejection rolls back
the complete load.

If the stored and current fields have the same name and logical type, keep one
current property and perform any version-dependent in-place conversion in the
owning callback. A deprecated route is for a historical schema shape that can
be distinguished by reflection, not for every semantic version change.

Deprecated fields are load-only: current Archive saves, default deltas,
canonical schemas, Details panels, and current authored ledgers exclude them.
Migration code owns both value conversion and any authored-intent transfer. It
can call `FOverridableManager::OverrideProperty` for each current path whose explicit or forced
state must survive the resave; splits, merges, and conditional targets therefore
remain ordinary migration logic rather than reflection metadata. Compatibility
and canonical-resave reports expose each consumed route as remaining migration
debt. A route should be removed only after the supported content baseline
contains no matching evidence and the normal compatibility-policy gate has
approved retirement.

## Related Documentation

- [Reflection generation](../../Development/Tooling/ReflectionGeneration.md)
- [Serialization](Serialization.md)
- [Reflected property editing](../../Editor/Architecture/PropertyEditing/ReflectedPropertyEditing.md)
