# Versioning

Summary: Define engine release, Archive, authored package, custom-version, and compatibility contracts.

Modules: Core, CoreDObject, Engine, AssetRegistry, AssetMaintenance

Last reviewed: 2026-12-29

Durin's engine release version is defined once in `Engine/Engine.version`.
CMake validates that file, exposes the numeric core as the workspace project
version, and generates the header consumed by Core's public version API.
Runtime code uses `GetEngineVersion()` and `GetEngineVersionString()` rather
than duplicating the value in module sources, UI, integrations, or scripts.

## Independent Version Domains

The engine release version identifies a Durin release for users, logs, source
tags, and distributable binaries. It does not define serialization
compatibility. Independently versioned domains include DAST packages,
DurinHeaderTool schemas, shader/cache records, editor
settings, project descriptors, Cook manifests, and asset-family payloads.

Changing the engine release alone must not rewrite assets or invalidate caches.
A format version changes only when that format's byte/semantic contract changes.
Readers decide compatibility from the selected format plus package-local custom
versions, never from the saved-by engine release.

## Archive Version Context

`FArchiveVersionContext` carries a named format version separately from
GUID-keyed custom versions. Authored and cooked package Archives report their
DAST format version. Property snapshots are process-local and unversioned.

`FCustomVersion` contains only a valid GUID and a nonnegative `int32` version.
`FArchiveCustomVersion` and the package linker use that same record. Absence is
represented by a missing record, never by substituting the current version.

Core's `FCustomVersionRegistry` owns copied, immutable process-lifetime definitions
(GUID, current version, diagnostic name and minimum supported version). Modules register before serialization,
using `FCustomVersionRegistration` or checked `Register` calls. Identical
registration is idempotent; invalid or conflicting registrations fail. Definitions
survive module unload and cannot be changed or removed during the process lifetime.

`FArchive::UsingCustomVersion` records the registered current version when saving,
including discovery, and is a no-op when loading. Saving an unregistered GUID or
overriding its current version fails. Package capture collects declarations from
the exports being written, including exports with all default values
omitted. It sorts the resulting records before encoding. Other Archive users
persist their version context in their own format. Declaring a version
does not inject bytes into a raw stream.

The writer emits GUID, version, and a zero reserved framing byte. Nonzero
framing flags, invalid GUIDs, negative/out-of-range versions, and duplicate
records fail parsing; legacy emission/support/codec metadata is unsupported.
Read-only package inspection does not require local version registration. Before
resolving export classes, Engine rejects unknown GUIDs and records outside the
registered inclusive version range. The minimum defaults to zero. A domain can
also name export base classes that require its record. The linker checks these
classes and subclasses before matching their fields. Serializers check their
own required records and handle any supported older payloads.

Cook build inputs conservatively include all registered GUID/current-version
pairs, including formats used only by cooked serializers, before deciding reuse.
Changing a local format version therefore invalidates Cook reuse even when source
asset bytes are unchanged; unrelated registered format changes can also invalidate
reuse. Diagnostic names do not affect the fingerprint.

Struct `PostDeserialize` receives Archive purpose, source DAST version, and the
complete custom-version context. An object's pre-publication `PostLoad` sees the
same already validated package state. Neither derives compatibility from the
engine release.

Reflected `_DEPRECATED` routes are independent of custom-version domains. They
match historical fields by declaring type, inferred stored name, and logical
type signature; semantic conversion belongs to `PostLoad` or
`PostDeserialize`. Custom versions remain appropriate when one unchanged
schema shape has different meanings across package generations, but that
version contract is not encoded in `DPROPERTY(Deprecated)`.

Authored fields removed from a still-known declaring type are automatically
discarded on load and omitted on the next explicit save. This applies through
nested structs and containers but not to unavailable classes, malformed wire
values, or incompatible current/historical field types. Keep an explicit
deprecated route when old values still need semantic conversion rather than
discarding. Cooked native serializer fields remain strict.

## Material Package Versions

The package domains are registered when Engine loads. Their source authority is
[`MaterialCustomVersion.h`](../../../Engine/Source/Runtime/Engine/Public/Materials/MaterialCustomVersion.h).

| Domain | Current version | Authored data |
| --- | ---: | --- |
| `FMaterialGraphVersion` | 12 | `DMaterial` and `DMaterialFunction` expression graphs |
| `FMaterialInstanceVersion` | 7 | Owned instance editor-data subobject. Persistent instances require a concrete export class. Authored and cooked packages require v7. After version validation, loading a `DMaterialInstance` export reports an abstract-class error. |
| `FMaterialFunctionVersion` | 7 | Function editor data owns the expression collection. Authored function packages require v7. Expressions retain the function as their Outer and terminals own the port definitions. |
| `FMaterialOutputVersion` | 9 | Per-material instance grouping. Readers also accept v7 (editor-only roots) and v8 (blendable properties). |

Serializers declare applicable domains during discovery and save. Materials
require graph and output versions. Functions require graph and port versions.
Embedded Make and Set exports also require the output version, including in standalone functions.
Post-process materials loaded from v7 use the before-bloom location. Both v7
and v8 load with instance blending disabled. The other three domains require
their current versions. Missing or unsupported records fail with
`PackageReadErrors::UnsupportedVersion`. Material version domains participate in the Cook key.

ObjectGraph, Duplicate, PropertySnapshot, and EditableCopy do not require package
version records. Cooked dispatch performs the same checks through
`DObject::SerializeCooked` and virtual `Serialize`, even when graph fields are
stripped. Incompatible changes must advance the owning domain and define an
explicit migration policy.

Standard functions ship as Engine assets. Loading validates their interfaces.
Function revisions track edits independently of package versions.

## Static Mesh Source Versions

`FStaticMeshSourceVersion` versions authored static mesh source metadata at
version 2. `DStaticMesh::Serialize` declares it during authored discovery/save.
Readers require version 2, which supports raw and Zstd storage.
Missing and unsupported versions fail even for meshes with empty source data.
`ObjectPackage::FLinkerTables::CustomVersions` exposes file records without
constructing objects or consulting the local registry.

The Source field is EditorOnly. Cooked discovery and serialization omit its
custom-version domain, and cooked runtime loads do not require it. ObjectGraph,
Duplicate, PropertySnapshot and EditableCopy also do not require package records.

Geometry bulk remains independently self-describing through
`StaticMeshSourceGeometryPayloadVersion` (2). Readers accept version 1 compact
geometry and version 2 explicit vertex-instance mappings. Compact saves retain
version 1 bytes and the version 1 identity envelope; extended topology is
distinguished by its bulk hash. Changing the authored package domain
does not implicitly change this bulk codec, source identity, or DDC keys.
`StaticMeshSourceLODsPayloadVersion` (3) wraps one to eight descriptions using
their existing per-description codecs. The optional reflected LOD count defaults
to 1 for existing authored packages; multi-LOD source identity qualifies the
aggregate bulk hash and count. Single-LOD saves retain their original bytes and
identity. The render recipe and MeshBuilder versions independently invalidate
derived outputs when multi-LOD construction changes.
Incompatible changes must advance the owning domain; authored package custom
versions have no legacy load fallback.

## Authored Package Policy

CoreDObject owns the DAST tag and a single `DastFormatVersion` for
[authored and cooked packages](../Assets/Packages/AssetPackages.md#tagged-package-codec)
and the Archive format context. Both extensions use v20. The reader rejects
other versions before reading tables. The only persistent package flags are
`ContainsMap` and `CookGenerated`. The summary stores their combined mask in a
little-endian uint32 and rejects unknown or session bits before narrowing.
The header digest covers this field. Asset tags have no package flag semantics.

DAST v20 uses sized, terminated records and absolute export ranges.
The projection is independent of package flags. During the
[package transition](../../Plans/PackageSerialization.md), tracked packages
remain v19. Use converted copies with this reader until corpus cutover.
Rebuild derived Cook outputs with the current writer.

Each asset stores its tags after its primary ID and bundles. Exports
carry persistent flags and the Linker stores custom versions.
The Registry cache checks its schema version and
`DastFormatVersion` on open, so a format change discards stale projections.
See [Asset Residency](../Assets/Packages/AssetResidency.md) for the load mask.

Every production entry requires exact package identity and, when present, the
complete main/raw-bulk closure. A recognized DAST tag with an unknown
version produces an unsupported-version diagnostic. Invalid tags, malformed
extents and header digest failures report corruption. Validation precedes
object construction, mutation, catalog publication and dirty state changes.

Package format version is independent of reflected field evolution. Tagged
field addition/removal and compatible default changes normally use tags and
custom versions without changing DAST version. A wire-layout or canonical-value
change requires a new DAST version and a separately planned corpus transition.
The Registry cache fingerprints exact source bytes/format and is invalidated by
any relevant main/bulk change.

Raw `.dbulk` has no independent package version; its format is owned by the
[package BulkData contract](BulkData.md#dast-authored-placement).
Asset-family payload schemas and DDC/Cook keys version independently. A
builder-version change invalidates production identity without necessarily
changing readable family bytes; a family schema change requires a supported
reader or an explicit unsupported-version result.

## Early-Development Compatibility

Until Durin makes an explicit external compatibility commitment, the
repository keeps one authored DAST baseline. A future format change first
inventories real source content and receives a scoped plan. If conversion is
required, that plan adds only the exact temporary offline converter justified
by the source corpus, rewrites the tracked corpus explicitly, verifies the
restart and baseline boundary, and removes the converter and obsolete readers
after the baseline is proven. Runtime never retains a data-loss save permission
or partial-compatibility object graph.

External-project support windows, release deprecation policy, and downloadable
migration bundles require a separate release-level decision.

## Release Convention

Durin follows Semantic Versioning for the engine release identifier. While API
and long-lived content policy remain under development, releases stay below
major version one. Development builds use a prerelease channel such as
`0.1.0-dev`; release tags use the corresponding stable form when ready.

## Related Documentation

- [Asset Packages](../Assets/Packages/AssetPackages.md)
- [Serialization](Serialization.md)
- [Package Bulk Data](BulkData.md)
