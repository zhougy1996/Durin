# Game Receipt Simplification Plan

Summary: Move native source freshness to the build graph and retain verified completed products for deployment.

Last reviewed: 2026-12-30

Status: Active
Completed:

## Current Status

Stage 1 passed on the test changes over `d612f309b`. GameExport and DurinBuildTool
Python suites passed all 167 cases, including CMake/Ninja publication on Win64.

Stage 2 passed on Win64 Debug with the Stage 2 changes over `6a1133241`.
Engine and Sandbox now publish v3. Existing compatible Cook output remains
valid. Older receipts and bundles need regeneration. The earlier
[Win64 results](CookCompatibilityRemoval.md#win64-results) describe v2 only.

- GameExport and DurinBuildTool passed 165 Python tests. GameExportContractTests,
  PluginResolutionTests and CookFunctionalTests passed in the Editor preset
  (`20261230-001544-026022-57832-ctest.log`). The suites cover obsolete and
  mixed formats, descriptor mismatch, altered products and failed publication.
- In Sandbox a temporary VulkanBuffer.cpp diagnostic change left the receipt
  and deployed VulkanRHI DLL unchanged for Stage and reuse. Auto recompiled
  that source, linked a new DLL, republished and verified the delivery.
  Restored the source and rebuilt. A sealed offline export passed verification.
  Replacing receipt bytes failed without a new completion marker or changes
  to the previous delivery. Local records are under `Build/ReceiptV3/`.
- Sandbox availability retained 48 logical descriptor bindings and 25 products.
  Both receipt forms exclude physical inputs. Performance qualification and
  macOS remain in Stage 4.

Stage 3 uses the completed Engine receipt as a Ninja prerequisite when its
native build dependencies are already part of the project build. The
[build system](../Development/Build/BuildSystem.md) owns this rule. Export
auto still requests a single project target. Stage, bundle, copy and runtime
admission continue to verify the bytes they consume.

On Win64 Debug over `46941244c`, replaying both DBT publishers against the
same Engine and Sandbox recipes produced byte-identical v3 receipts.
Counting product SHA-256 calls across the two publications gave 46 before
and 25 after (21 Engine and 4 additional Sandbox), reading 148,144,804
and 75,587,666 product bytes respectively. These counts exclude separate
plugin inventory and deployment operations. They do not measure wall time.

Stage 3 checks passed with 168 Python cases across GameExport and DBT and
GameExportContractTests (`20261230-002635-190105-53620-ctest.log`). The
Win64 Debug Game `all` build published each receipt once. An immediate
explicit build of EngineGameReceipt and SandboxGameReceipt had no work.
The CMake fixtures also cover project-only and Engine-only requests and
independent publication when Engine requires unrelated products.

## Goal

Apply the [native build policy](../Runtime/Application/GameExport.md#native-build-policy)
to every client. Follow the UE division of work between UBT dependency checks,
TargetReceipt products and runtime dependencies, and AutomationTool staging.
CMake/Ninja own incremental rebuilds. DBT publishes completed availability.
GameExport selects and verifies the deployment. Keep Cook identity independent.

The Sandbox Win64 Debug Vulkan edit/revert baseline was 2.89 s median for
receipt publication alone across four runs. The receipt contained 2,618
physical inputs and 25 products. Measure real builds again after migration.

## Implementation Stages

### Stage 1: Converge contracts and tests

- [x] Separate auto, reuse and standalone Stage guarantees from temporary v2
  checks. Keep schema fixtures valid until the coordinated format switch.
- [x] Drop assertions about enumerated sources, generated input fingerprints,
  tool implementation files and exact configure counts. Verify generated
  dependencies, no-op publication, product hashes, missing receipt recovery,
  plugin membership and invalid declarations.

### Stage 2: Remove physical native input evidence

- [x] After Stage 1, migrate the publisher, schema, fixtures, component bundler,
  native reader and selected projection together. Reject old receipts with
  rebuild guidance. Remove physical `Inputs` and `InputFingerprint`, receipt-only
  source collection and its depfile. Retain explicit product, planner, publisher,
  catalog and runtime file dependencies and the product recipe.
- [x] Prove an edit to native source alone permits Stage and reuse of the
  same verified build. Auto must pick up a real binary change through Ninja.
  Keep target, ABI, engine identity, logical `BuildInputs`, plugin bindings,
  prerequisites, selected closure and product checks. Exercise mixed versions,
  tampering, offline seals and failure isolation with the contract suites.

### Stage 3: Simplify publication

- [x] With the new format in place, audit shared target consumers and repeated
  product reads. Remove redundant work within publication while preserving
  independent verification at selection, copy and runtime boundaries.
  Check explicit receipt targets, default build coverage and no-op behavior.
  Avoid persistent hash caches or a second build dependency database.

### Stage 4: Qualify incremental builds and deployment

- [ ] Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
  workflows. Compare Win64 Sandbox Debug no-op, missing receipt, repeated
  Vulkan edit/revert and runtime data changes with the baseline. Report
  publication and total build time separately, plus file counts and bytes.
- [ ] Verify source auto, reuse, standalone Stage and sealed offline deployment.
  Check unchanged Cook reuse and rejection of incompatible descriptors,
  altered selected files and receipt substitution after selection. Failed
  runs must preserve earlier deliveries and leave no new completion marker.
  Check macOS receipt generation and deployment for shared graph changes.
