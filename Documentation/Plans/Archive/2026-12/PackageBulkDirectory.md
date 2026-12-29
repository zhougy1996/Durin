# Package Bulk Directory Plan

Summary: Produce optional BulkData entries while decoding DAST values and remove the second property walk from loading, snapshot preparation and inspection.

Last reviewed: 2026-12-28

Status: Archived
Completed: 2026-12-28

## Current Status

All stages completed on the implementation based on `f75c489cc`. The
three consumers use the optional directory. No collector remains in Engine
or Sandbox. Capacity accounting still walks values to measure strings,
containers and other properties. Inspection and explicit admission now use
`ValidateOnly` to avoid copying external bytes into linker values while
retaining full verification.

Final Win64 Debug Editor and Game runs passed PackageWriterContractTests,
PackagePersistenceTests, AssetPackageTests, AssetBulkContainerTests,
AssetCookTests, AssetMetadataQueryTests and AssetRuntimeLifecycleTests.
Editor also passed AssetPackageReloadTests, CookFunctionalTests,
MaterialEditingPersistenceTests, MaterialCookTests, MaterialPackageTests,
StaticMeshTests, StaticMeshMaterialTests and TextureTests. These runs cover
nested wire order, failed output preservation, removed field validation,
authored limits, mixed cooked placement, snapshot reads and inventory views.

The standalone Editor PackageBulkQualificationTests run passed the original
500/500/2000 ms limits. Metadata load, first access and save took
2.3905/3.5889/24.2881 ms for 4 MiB with zero resident field bytes.
See `Build/dir-qual.txt` for the raw sample. This checks the existing budgets
without claiming a measured speedup from the removed traversal.

## Design and local UE 5.8 comparison

Under `D:\Programs\UE_5.8\Engine\Source\Runtime\CoreUObject\Private`,
`Serialization/ZenPackageHeader.cpp` lines 57–64 exposes a header view of
`FBulkDataMapEntry`. `Serialization/AsyncLoading2.cpp` lines 3337–3355 reads
an index in SerializeBulkMeta or decodes an embedded descriptor when the map
is absent. `UObject/LinkerLoad.cpp` lines 2756–2774 reads DataResourceMap
from a dedicated slot. These readers obtain storage facts during deserialization.

DAST v19 embeds descriptors. CoreDObject should emit an optional flat list
in wire order as it reads each value, including nested and discarded fields.
Keep the output local to one successful decode. Avoid a persistent index on
mutable linker tables, a new file section, a version bump or a second copy
of payload bytes. Engine owns admission, limits, leases and strict validation.
Retain the current read budget for temporary entries. Skip collection for
ordinary loads without companions and inspection without storage output.

Capture honors ForceInline above 256 KiB. The current Engine validator
rejects large inline entries even for a cooked package with external peers.
Allow this only for cooked summaries from the main reader. Keep default
authored thresholds, alignment, field count, content identity, canonical
offsets and full segment checks. The wire format carries no ForceInline bit.

## Implementation Stages

### Stage 0: Emit optional entries during value decoding

- [x] Move the shared entry facts to CoreDObject. Publish the directory on
  successful full or metadata reads only. Verify order, nested elements,
  hashes, alignment and failure isolation across both payload policies.

### Stage 1: Consume the directory in Engine

- [x] After Stage 0, replace all three collectors, preserve temporary capacity
  charges and keep strict inspection slices and snapshot ownership intact.
- [x] Cover mixed cooked inline and external placement, authored rejection,
  skipped fields and stable isolation of failed reads. Remove recursive collection.

### Stage 2: Validate consumers and document ownership

- [x] Follow [build selection](../../../Agents/BuildAndRun.md) and
  [test selection](../../../Agents/Testing.md). Exercise CoreDObject, package
  loading, inventory, Cook, prepared reloads and the Game reader without
  editor data. Confirm the existing bulk qualification still passes.
- [x] Update runtime contracts, verify no remaining collector callers in
  Engine or Sandbox and validate changed docs and all plans.
