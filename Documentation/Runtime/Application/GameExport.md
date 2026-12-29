# Game Export Service And Clients

Summary: Define engine-owned Game export orchestration, isolated completion, source/prebuilt components, and shared worker clients.
Modules: GameExport, Projects, Core, MainFrame, DurinEd
Last reviewed: 2026-12-27

## Invocation and completion

For client commands and delivery usage, see [Exporting a Game](../../Editor/Guides/ExportingGames.md).

DurinExportTool hosts GameExport outside the Editor. The export operation runs
Build, Cook, Stage and optional bounded startup verification/archive in order.
It invokes CMake and DurinAssetTool directly, never DevTool. Existing receipt,
CookManifest, native closure, configuration and runtime admission checks retain
their owners; [Game deployment](GameDeployment.md) owns the low-level Stage layout.

Each export and low-level Stage exclusively creates a new requested directory.
Existing directories are rejected, including incomplete invocations. Delivery contains the
ordinary Runtime.json/Binaries/Config/Content tree; Game.zip, if requested, contains
that Delivery tree. Logs, Cook caches and isolated verification user data remain
outside Delivery. GameExport selects the request's Cook directory, then the backend's
`CookDirectory`, then the source project default
`Saved/Cooked/<Platform>-<Architecture>/<Configuration>/`. The selected
Game product determines the directory even under a Debug Editor host.
A prebuilt backend with a bundled Cook requires that workspace. Otherwise supply an explicit Cook. Preview and
reuse never initialize Cook caches. Automatic Cook checks canonical output,
cache and log roots against the export destination and phase outputs before
starting children. See [Cook ownership](../Assets/Build/Cooking.md#output-transaction).

ExportComplete.json is written atomically and last, after requested phases and
owned children finish. Version 1 binds RuntimeManifestSha256 and optional
ArchiveSha256. ZIP timestamps can vary; cross-client content identity compares the
delivery manifest and archive payload, while each marker binds its own archive bytes.
It is completion metadata, not runtime load authority or a substitute
for CMNF/receipt/file validation. Only a matching completion marker denotes success.
A crash or failure can leave partial files; there is no cross-phase transaction,
backup restoration, automatic cleanup or resume. Retry uses another directory and
existing verified build/Cook caches. Earlier exports remain untouched. Low-level
Stage writes the payload directly in the requested directory, with its own
ExportComplete.json, using the same fresh directory and final marker rule.

Inputs must be saved and stable until exit. Source edits during export are
unsupported. No editing locks or source snapshots are introduced. Output/input
aliases and overlapping destinations remain errors. A late cancellation after
completion marking does not undo success.

## Component and backends

CMake generates ExportBackend.json from resolved visible Game presets and actual
binaryDir values, with platform/project/configuration product sets. DevTool Stage
passes the host catalog path and allowed presets to the native Game product
selector. Direct Cook needs only a target configuration. It requires a unique match within those presets. A Stage or preview
request with an explicit `Preset` may omit `Configuration` to use the matched
product's configuration. Export uses the published component backend.

The CMake ExportComponent target builds the worker, Cook host and declared provider
DLLs and publishes a hashed v2 ExportComponent.json beside the worker. Its file set
follows concrete link/dynamic dependencies, the asset tool's explicit provider
build dependencies, non-Engine project Game roots and Runtime plugin providers.
Editor-only companion roots and unrelated/test DLL targets are not inventory roots;
Editor libraries required by actual tool links remain dependencies. The generated
ExportBackend.json supplies source CMake/compiler environment, declared project/
configuration product sets, Cook host and prerequisite policy. Tool paths are
explicit; project/target selection stays in GameExport, not client profiles.
See [native build policy](#native-build-policy) for completed product reuse.
Cook=auto runs the incremental Cook host. Missing backend tools or incompatible
receipts fail explicitly during execution.

The external worker boundary parses requests and emits protocol events once.
Orchestration resolves backend/project/preset paths once into a plain FExportTarget
and calls Stage with that value and ordinary progress callbacks. Stage owns Cook/
receipt/closure validation and file copying/admission; it does not reload backend
metadata or select a target again. The descriptor comparison uses the already
captured canonical project document. Automatic Cook checks receipt identity before starting the host. Stage validates the complete receipt against the admitted snapshot.
Before package-path decoding, the worker initializes Core's existing path context
from explicit EngineRoot. Installed components therefore also work with the source
Engine Content/Shaders directories unavailable.

DurinBuildTool's [`bundle-export-component`](../../../Engine/Source/Programs/DurinBuildTool/durin_build_tool/export_component.py)
command can package an installed-style component
from that recipe, a completed Game receipt, project catalog metadata and committed
Cook input. The native worker copies only verified manifest entries. Before
publishing the original manifest it requires the shader library, checks the
runtime snapshot against the evidence projection and validates the bundled
Game receipt target identity using the same checks as Stage. The component includes the built-in plugin catalog,
project plugin settings, declared native products and tool files. On macOS
the tools prefer colocated libraries packaged under their Mach-O install
names. The component includes logical project/module/plugin descriptors; native C++/headers, DevTool, .agents and a Python
environment are not runtime dependencies. The installed component declares
Build=reuse and Cook=reuse, not source build or new offline Cook capability.
Packaging does not establish a complete installed Editor/SDK distribution.

Component metadata and its hashed inventory are validated once per canonical path
per client/worker process; successful immutable metadata is retained. Failed
validation is not cached. Tool installations must stay stable while those
processes are running; restart them after updating the tools.

Prebuilt admission verifies the component inventory, sealed receipt bytes,
bundled manifest, logical selection and product hashes. It cannot switch to
a source backend or construct missing products.

## Native build policy

- Source Build=auto invokes the incremental GameReceipt target. The build
  graph decides which prerequisites need rebuilding.
- Build=reuse and standalone Stage select a completed native build without
  invoking the compiler or falling back to auto. Callers that need current
  checkout changes must build first or request auto.
- Both paths require matching target, ABI, logical descriptor bindings,
  selected module closure and verified product bytes. Cook policy is separate.
  Reusing native products does not waive Cook validation or permit a new
  offline Cook. Preview makes no admission decision.

Newer native source alone does not invalidate a completed v3 build.
Rebuild older Game receipts and regenerate bundles containing them.
Existing compatible Cook evidence remains reusable.

## Shared clients and process lifetime

Direct CLI export needs an absolute project and fresh output path; component
metadata supplies backend/tool locations and the default Release configuration.
DevTool export forwards the same protocol request through the existing worker
client. Low-level stage/preview commands remain available with reuse-only policy
and fresh-directory publication.

MainFrame opens **File > Export Game** in a native Mona `FEditorToolWindow`.
The view owns pending confirmation. **Save All and Export** binds its enabled state
to the host write policy and checks it again before saving and dispatching. Documents and dirty
packages use the same save path as editor exit. A failed save blocks dispatch.

`FExportWindow` owns one background GameExport client across view closes and
reopens. Preview and export snapshot the options at dispatch. Completion waits
for the client to validate the terminal event and process exit. Editor shutdown
cancels and joins the worker before session teardown. Component lookup defaults
beside the Editor executable. An absolute `DURIN_EXPORT_COMPONENT` path can
select an installed component.

Core ExecuteControlledProcess reuses structured process launch options and
owns a Win64 Job Object or macOS process group for each controlled child.
The Editor client sends correlated cancel frames to its worker; export phases retire their children before cancellation
acknowledgement/result. EOF, disconnect and shutdown request the same cancellation.
Partial export files need not be removed before acknowledgement. See
[platform processes](../Core/PlatformProcesses.md) and the versioned
[wire contracts](../../../Engine/Source/Developer/GameExport/Contracts/README.md).

All preview entry points (Operation=preview or Preview=true) check request,
backend capability, tool availability and output/input paths, then report planned
phases. They do not check Cook/native freshness or closure, execute child tools,
or claim product hashes/a product fingerprint. Execution performs full admission.
Preview allocates no invocation, lock, marker or verification data. Result fingerprints/content identities
exclude job paths and correlation IDs. Raw logs and reproduction receipts belong
under ignored Build outputs or CI artifacts; qualification status belongs to the
[active plan](../../Plans/GameExportPipeline.md).
