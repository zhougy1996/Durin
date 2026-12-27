# Authored Property Overrides

Summary: Define immutable per-object replacement intent, manager queries, traversal lifetimes, and validated restoration.
Modules: CoreDObject, Engine

Last reviewed: 2026-12-27

## State and operations

`FOverridableManager` is the entry point for authored override state. Each
`DObject` lazily owns one immutable `FOverriddenPropertySet`; ordinary objects
allocate none. `GetOverriddenProperties` returns a shared read-only snapshot.
Readers may retain that snapshot while the owner publishes a replacement.
Atomic publication does not authorize concurrent live-object edits.

Only persistent reflected properties can own override intent. The manager
resolves the exact declaring class in the object's hierarchy, then resolves
declared fields on each complete reflected struct. Transient and deprecated
fields and native-only names cannot be targeted. Selectors use live fixed
dimensions, array elements and canonical Map keys. An unavailable Map key
encoding and an absent key have distinct failure reasons.

`OverrideProperty`, live queries and strict bulk restoration validate paths
without calling `Serialize` or capturing a logical value tree. Bulk restoration
validates every input, rejects exact duplicates before normalizing selectors,
then publishes once. A failed operation leaves the previous snapshot intact.
Nonempty edits reject templates. Reset and empty restoration release the lazy
allocation.

The supported operations are `None` and `Replace`. A value differing from its
default is not an authored operation. `EAuthoredOverrideProvenance::Forced`
records authoring provenance separately from the effective replacement operation.
Element Add/Remove, Modified and subobject shadowing mutation APIs are absent.
These names align responsibilities with Epic's public UE 5.8 API documentation,
not its ABI, internal node representation or experimental feature completeness.

`GetOverriddenPropertyOperation` validates a live route and returns a typed
query result. A replacement at an ancestor reports `Replace`, `bInherited` and
the replacement depth, without storing a child entry. An ancestor containing
only descendant replacements reports `None` with `bHasOverriddenDescendants`.
The immutable set's query compares canonical identities only; it cannot validate
live container bounds without an object. Use the manager for live input.

## Durable intent and content compatibility

Stored paths contain canonical declaring-type and field-name tokens, without
object/property/schema pointers. General inputs may include fixed-array, array
and Map-value selectors. Validation checks actual indices and canonical keys
before normalizing to the owning complete-container field. Parents subsume
children; no persistent per-element operation is implied by a selector.

Forced fields equal to their defaults remain replacements through save/load,
duplication and default changes. Nested Struct replacement preserves its own
boundary. Structural ancestors emit ordinary Explicit tags. Ordinary loaded
Explicit values carry no persistent intent and may disappear on a later delta
save if they equal defaults. Historical Forced tags on reflected properties
retain conservative complete replacement intent. A native serializer may
conditionally write named values.
Those names do not register properties. A native-only Forced tag in an older
package is read as a complete value without publishing replacement intent.
The package format and enum encodings are unchanged.

Complete saves preserve existing reflected replacement intent. Cooked loading does not
restore authored state. Clear, subtree clear and reset change intent only.
Indexed clears normalize to the container; clearing a child cannot create an
exception within a replaced parent. Duplication strictly revalidates the copied
boundaries after destination construction. Removed fields are ignored during
export writing. Incompatible surviving paths fail. Deprecated migration code explicitly
transfers intent rather than inferring it from historical values.

## Transient paths

`FObjectArchive::GetSerializedPropertyChain` exposes the current object-relative
`FArchiveSerializedPropertyChain`. Core byte archives have no DObject dependency.
Object, field, fixed-array, array and Map scopes maintain this chain, including
error and exception unwinding. Reusable storage is retained by traversal depth;
inspection returns a span without copying a vector or walking the object again.

`FPropertyVisitorPath` is a checked borrowed view. Any chain mutation or archive
destruction invalidates it; durable conversion then returns `StaleTraversal`.
Spans obtained from a view have the same borrowed lifetime. Reflected and native
field segments store the declaring type and field name. They hold no type
tree or reflection pointer. Metadata replacement cannot leave a dangling
property pointer in the path. `ToDurablePath` explicitly copies canonical tokens. Map keys themselves
cannot represent replacement routes. Map values require a notified canonical key.
A saving visitor stores the notification in the next depth slot. The matching
key and value reuse that slot, so a nested Map cannot overwrite its enclosing
value's token. Loading attaches a token inside the active value scope.
Reflected package capture resolves overrides at the container field and skips
these notifications for individual entries.
Container positions are transient and do not establish persistent element identity.

## Restricted load restoration

General callers always use strict validation. Unfiltered authored package
loading stages Forced boundaries in a single `FOverriddenPropertyRestoreContext`
during field consumption. Only current reflected paths contribute candidates.
A Forced field shadows its children. Map keys, native-only fields and deprecated
routes carry no replacement intent. Neither path rescans the serialized tree.

The manager can publish without resolving live paths when the concrete object
inherits `DObject::Serialize`, nested schemas are complete, metadata identities
match and there is no custom Struct serializer or PostDeserialize callback.
`InternalConstructor<T>` records the compiled proof and RTTI must match the
concrete object. Otherwise the manager validates candidates against live values
after deserialization. Filtered contexts cannot publish observations. Cooked
loading skips intent restoration.

The context is consumed once in the synchronous validated-load callback while
the archive is alive. Its weak traversal lease expires on archive destruction or
chain mutation. Escaping the callback cannot preserve a reusable validation
capability. The manager normalizes and atomically publishes the validated paths.
It exposes no trust/skip-validation flag or unchecked
path setter. The callback must not mutate values or reflection before consuming
the evidence. The Engine loader consumes the context directly in the callback.

Restoration follows value application and Struct callbacks, before graph validation
and PostLoad. Later migration-owned changes remain authoritative. Failure, callback
rejection, cancellation and reload rollback discard candidate graphs and their
contexts. See [object loading](../Assets/Packages/ObjectLoading.md) for Engine
binding ownership, ordering and work counters.
