# Asset Residency

Summary: Runtime object ownership, editor Standalone flags and checked package unloading.
Modules: CoreDObject, Engine, Launch, AssetTools, AssetForgeBuiltins

Last reviewed: 2026-12-27

## Runtime ownership

A synchronous load returns a borrowed pointer. Strong reflected or native references
and active streamable handles retain objects across garbage collection. An object
request retains its target. A package request retains the package itself.
Callers that need particular exports across collection hold their own strong
references to those exports. Soft references and package lookup are non-owning.
Releasing the last owner allows a later collection.

A reachable object keeps its Outer alive. A package indexes its direct exports
for lookup and serialization. Unreferenced exports can be collected while the
package remains resident. Collection removes dead exports
from the index.

Each successful load or authored save records the disk image’s export keys,
including nested objects. The keys preserve slot serials. `HasDiskExport`
checks membership in that image even when an export has since been collected.
The package takes ownership of an immutable, open-addressed index built from
the linker’s objects. Index order is independent of serialized export IDs.
Only authored saves capture this index for publication. A staged save can
outlive a nested object. If object membership or the closed GC mark has changed
since capture, publication rechecks the captured identities against the slots.
A new object with the same name cannot stand in for a collected export.

Losing a recorded export to GC makes the package partial until a new image
is recorded. Moving an export to another package or marking it as garbage
before mark closure is an edit. Collection of an unsaved object leaves disk
residency unchanged.

During incremental gather, the first `IsFullyLoaded` query can observe a loss
before the purge cursor reaches the export. The package reuses the result
for that closed mark. For packages without an early query, retirement checks
the known slot against disk keys and stops checking after the first loss.

Direct loads, soft references and streamable object requests can reuse a live
target even when another export has been collected. A hit leaves the package
partial and preserves edits without reading its disk image. Registry fences,
broken redirects, class mismatches and unpublished load components still
prevent access. An uncatalogued live object can satisfy its exact path.

Explicit package loads and requests for missing catalogued exports restore
the missing exports against the original disk image. They preserve surviving
object identities and edited values. Package capture requires a fully loaded
package.

Blocking and asynchronous restores check the package's original main file
digest and recheck the file generation before publication. The main
file identifies the external `.dbulk` segment, which undergoes the same
bounded-memory validation as a first load. A missing or changed required
segment or a conflicting registered generation fails restoration with
`StaleData` before writing export values. The owner pins the original
hierarchy through restoration. On failure it retires new exports, withdraws
only registrations created by this attempt and restores package visibility.
Restoring the original files allows a retry. Restored fields read ranges on demand through
the [loose package resource](../../ObjectSystem/BulkData.md#package-resource-ownership).
Only operations that explicitly prepare an independent snapshot retain the
entire segment for later reads.

Dirty and NewlyCreated describe authoring state. Callers that need a runtime
object across collection must own it, including while editing unsaved data.

## Editing retention

Editor factory defaults include Standalone. Each DAST export records its object's
Public, Standalone, Transactional, ClassDefaultObject and DefaultSubobject flags.
The loader applies those flags to the corresponding export during construction.
Partial loads
preserve the flags of surviving live objects. Editor GC supplies Standalone as
a keep flag. Game GC uses NoFlags. Private prepared graphs are pinned by their
owning operation.

## Checked unloading

AssetTools exposes the abstract reflected `DPackageTools` facade in `PackageTools.h`.
Its native static overloads accept a package span, a span/error/dirty policy, or
`DPackageTools::FUnloadPackageParams` with an owned package list, dirty policy,
transaction-buffer reset option and output error. Span-based functions are not
registered as scripting functions. The default skips dirty/new packages and
resets the active editor transaction buffer before collection. Reset rejection
aborts collection; disabling reset preserves history references and may prevent
unloading. Skipped packages and exports are retained through collection.

True means at least one candidate package actually left the resident set. Empty,
invalid, dirty-only and wholly referenced requests return false; partial success
returns true while retaining unsaved/reference diagnostics. This follows UE's
stated result meaning; unlike UE 5.8's empty-array early return, an empty Durin
request reports no change. An explicit discard permits unsaved data loss.

PackageTools also provides synchronous ReloadPackages overloads with
Interactive, AssumePositive and AssumeNegative Dirty-loss policy. Prompt callbacks
retain and revalidate the selected generation; native reload owns atomic graph
replacement and delayed-resource retirement. Protected owners may reject it.
See [editor package policy](../../../Editor/Architecture/Assets/AssetTools.md#package-reload-and-cleanup).

Engine's public `Asset/PackageCollection.h` supplies `CheckPackageCollectionAllowed`
and `CollectPackageExports`. The latter rechecks owner-thread/load/GC admission,
accepts weak package-instance identities, ignores stale/null/nonresident entries,
deduplicates candidates and returns admission, actual collected count and
referenced candidate paths. It applies no dirty-state or transaction policy.
CoreDObject determines reachability. Engine listens for the live package to be
marked as garbage and retires its loose resource at that point. The same
notification handles ordinary GC, explicit unload and failed new packages.
Collection reports the fate of each requested instance without looking up or
retiring a replacement at the same path.

Unloading temporarily clears Standalone on objects in the selected packages and
runs one collection. After reachability analysis and before purge, each reachable
object recovers its original Standalone flag.
An externally owned export can survive even when its siblings are collected.
The collection can also retire unrelated, unowned runtime assets.

Private Cook and reload transactions keep weak references to each newly loaded
package generation, including dependencies. If a tracked package has unsaved
edits, rollback defers the batch before changing flags or starting collection.
Otherwise the transaction uses the same collection path as editor unloading.
Live references protect objects. Saved dependency records do not pin objects
or require exceptions for edited packages. A surviving generation can be
retried. A failed attempt to restore a partial package preserves prior exports.

Shutdown drains asset work and retires file resources before I/O services stop.
It leaves object destruction to GC. A host switching asset domains must release
its owners and finish collecting the previous domain before restarting. A full
teardown can use `CollectGarbage(EObjectFlags::NoFlags)` to drop editing
retention while honoring live references.

The object keep flags and editor batch interface follow the UE 5.8 contracts in
`CoreUObject/Public/UObject/GarbageCollection.h` and
`UnrealEd/Private/PackageTools.cpp`. Durin uses its native DAST format, loader
and purge implementation. Request state is described in [Asset Streaming](AssetStreaming.md).
