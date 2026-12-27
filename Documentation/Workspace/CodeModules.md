# Code Modules

Summary: Route a feature or bug to the smallest likely source-module working set.

Keywords: code module ownership source component subsystem editor runtime

Use this document only when the affected module is not already evident from the
task, symbol, or file path. Search task terms or module names in this table;
read matching rows and their section context rather than the whole file. Search
those roots and expand only when a direct dependency or observed call path crosses
a module boundary.

[`Engine/Engine.dproject`](../../Engine/Engine.dproject) is the authoritative
mapping from module names to directories. Each module's `.dmodule` file is the
authoritative dependency and reflection-input descriptor. This document adds
semantic routing only; it does not redefine build membership or dependency
direction.

## Runtime Modules

| Module | Primary responsibility | Source root |
| --- | --- | --- |
| `Core` | Platform abstraction, containers, threading, logging, math, modules, serialization primitives, detached package writer operations, transport-independent Toolset contracts and native bindings, and low-level utilities | [source](../../Engine/Source/Runtime/Core) |
| `HTTPServer` | HTTP server instances, exact-path routing, bounded workers and connections, chunked responses, and interruptible transport shutdown; privately owns cpp-httplib | [source](../../Engine/Source/Runtime/HTTPServer) |
| `GameplayTags` | Native tag dictionaries, hierarchical membership, query evaluation and value serialization | [source](../../Engine/Source/Runtime/GameplayTags) |
| `PhysicsCore` | Engine-independent collision shapes, handles, filters, hits, validation, and reference geometry math | [source](../../Engine/Source/Runtime/PhysicsCore) |
| `Projects` | Project descriptors, current-project context, history persistence, edit-session ownership, source-plugin discovery and deterministic selection metadata; depends only on Core | [source](../../Engine/Source/Runtime/Projects) |
| `Physics` | World-independent physics scene body storage and synchronous query orchestration | [source](../../Engine/Source/Runtime/Physics) |
| `CoreDObject` | Managed objects, reflection, properties, garbage collection, object serialization, format-neutral package linker tables, canonical reflected Map-key tokens, canonical DAST v18 read/write, generic live graph capture, object Cook lifecycle/class schema contexts, save contexts, and package persistence | [source](../../Engine/Source/Runtime/CoreDObject) |
| `ApplicationCore` | Native application, window, input-message, GLFW, and file-dialog integration | [source](../../Engine/Source/Runtime/ApplicationCore) |
| `AssetRegistry` | Mounted canonical-v14 package discovery, bounded Registry projection, immutable package metadata/dependency snapshots, merged live/disk asset queries and lifecycle notifications, saved-metadata publication, revisions, and one rebuildable registry cache | [source](../../Engine/Source/Runtime/AssetRegistry) |
| `Engine` | Asset package construction, residency, asset preparation, linker application and publication, transient exact package inspection, cooking, and mutation; plus worlds, actors, components, levels, runtime asset types, editor-only Texture DDC orchestration and completion application, Material/Texture compilation, input, scene views, camera projection, hit-proxy requests, render-facing engine objects, and producer-facing primitive draw submission; shared Shader/Material compilation and asset-framework integration, typed Global/Material/mesh maps, Shader preparation, and renderer-module interfaces | [source](../../Engine/Source/Runtime/Engine) |
| `RHI` | Backend-neutral GPU resources, command lists, contexts, feature levels, shader parameters, and RHI-thread contracts | [source](../../Engine/Source/Runtime/RHI) |
| `ShaderFormat` | SDK-independent shader artifact identity/admission, immutable target-settings profiles, Metal compact binding allocation and metadata codec, and Vulkan code-format validation; depends on Core/RHI logical values without native backends or RenderCore | [source](../../Engine/Source/Runtime/ShaderFormat) |
| `VulkanRHI` | Vulkan instance/device selection, queues, resources, pipelines, descriptors, swapchains, and backend diagnostics | [source](../../Engine/Source/Runtime/VulkanRHI) |
| `MetalRHI` | Default macOS Metal backend, resources, command submission, and presentation | [source](../../Engine/Source/Runtime/MetalRHI) |
| `RenderCore` | Rendering thread/resources, generic shader-map resource code, source-independent Shader request/output values, `DSHD` codec, `DSLB` cooked-library reader, immutable authored/cooked domain selection, stable Vertex Factory descriptors, view-state IDs and simple-element vocabulary | [source](../../Engine/Source/Runtime/RenderCore) |
| `Renderer` | Renderer scene representation, accepted Material-result adaptation, bounded exact Material/mesh shader-map and pipeline storage, view preparation, render passes, feature renderers, simple-element collection/GPU execution, and frame execution | [source](../../Engine/Source/Runtime/Renderer) |
| `MonaCore` | [Retained widgets, layout, input and paint snapshots](../Runtime/Application/MonaWidgets.md), widget event and viewport display-source contracts with no application, native-window, or presentation lifetime | [source](../../Engine/Source/Runtime/MonaCore) |
| `Mona` | Mona application lifetime, native windows, [native surfaces](../Runtime/Application/MonaWidgets.md#native-surfaces), game input routing, RHI-backed window presentation and higher-level viewport widgets | [source](../../Engine/Source/Runtime/Mona) |
| `MonaImGui` | [Optional debug host integration](../Runtime/Application/RuntimeLifecycle.md#frame-lifecycle), platform input adapter, ImGui draw resources, widgets and third-party boundary | [source](../../Engine/Source/Runtime/MonaImGui) |
| `Launch` | Runtime bootstrap, command-line launch, project selection, application lifetime, and runtime-variant UI-backend composition | [source](../../Engine/Source/Runtime/Launch) |

## Editor Modules

Within `DurinEd`, `Public/` and `Private/` use matching responsibility folders:
`Editor/` for engine, host, and subsystem lifecycle; `Workspace/` for documents
and workspace UI; `Transactions/` for history; `PropertyEditor/` for reflected
editing; `Actors/` for the Actor subsystem and structural composition,
`Components/` for owned Component structural replay; `Notifications/` for notifications; `Asset/` for retention, pickers,
and drag/drop; and `Import/` for import helpers and reimport contracts.
`Factories/`, `Preview/`, `Thumbnail/`, and
`Source/` retain their dedicated responsibilities. Place new files with their
owning feature rather than in the module root or the lifecycle-only `Editor/`
folder. Module entrypoints and API export headers remain at the root.

| Module | Primary responsibility | Source root |
| --- | --- | --- |
| `DurinEd` | Shared editor services: Actor/Component editing and structural history, Toolset discovery and invocation, generic object factories, reflected import-task data, completion storage and managed results, reimport handlers, workspaces, reflected property editing, transactions, previews, thumbnails, source references, and editor UI infrastructure | [source](../../Engine/Source/Editor/DurinEd) |
| `DurinMCP` | Authenticated local MCP Streamable HTTP policy, Toolset discovery/calls, session-owned Python jobs and cancellation over HTTPServer | [source](../../Engine/Source/Editor/DurinMCP) |
| `DurinPython` | Optional embedded Python runtime, editor-bound script jobs, Toolset bindings, captured results and cooperative cancellation | [source](../../Engine/Source/Editor/DurinPython) |
| `AssetTools` | Reusable editor policy and orchestration for package-backed creation, import-task adapter registration, owner-thread execution and provider drain, explicit-target duplicate and unique naming, editor save/prompt facades, package unloading/reloading, object-based rename/move and referencer fix-up; owns private file-transform staging, shared native content mutation policy/folder operations, ObjectTools/delete-model analysis and confirmation, private whole-package deletion attempts, recursive folder/mixed-file deletion planning and execution, and package companion ownership over Engine package mechanisms | [source](../../Engine/Source/Editor/AssetTools) |
| `EditorStyle` | [Retained editor theme](../Editor/Design/MonaEditorStyle.md), editor artwork, Font Awesome glyphs, typed style composition and publication | [source](../../Engine/Source/Editor/EditorStyle) |
| `MainFrame` | Editor host frame, Console Toolset adapter and result presentation, project browser, profiling integration, compatibility tools, native save/reload/duplicate prompt bindings, and top-level editor startup UI | [source](../../Engine/Source/Editor/MainFrame) |
| `ContentBrowserData` | Generic per-editor data service, source/item contracts, virtual queries, opaque payloads, owner-routed operation results and update aggregation; no concrete provider or UI dependency | [source](../../Engine/Source/Editor/ContentBrowserData) |
| `ContentBrowserAssetDataSource` | Asset/redirector discovery, native package capabilities and provider bootstrap over the generic data service | [source](../../Engine/Source/Editor/ContentBrowserAssetDataSource) |
| `ContentBrowserFileDataSource` | Ordinary-file discovery, native file capabilities, deletion selection/admission/notification adapters over AssetTools, and provider bootstrap over the generic data service | [source](../../Engine/Source/Editor/ContentBrowserFileDataSource) |
| `ContentBrowser` | Browser model, presentation, settings, extensions and asset thumbnails over generic data contracts | [source](../../Engine/Source/Editor/ContentBrowser) |
| `LevelEditor` | Reflected per-editor PIE services and PIE Toolset, Level workspace, scene viewport, panels, documents, selection, Level settings, and editor visualization producers built on Engine primitive drawing | [source](../../Engine/Source/Editor/LevelEditor) |
| `MaterialEditor` | Shared private FMaterialEditor controller for material/function sessions, with family-specific editing and UI | [source](../../Engine/Source/Editor/MaterialEditor) |
| `TextureEditor` | Shared private FTextureEditorToolkit controller for 2D/volume sessions, import/build-setting UI, previews and texture-specific diagnostics | [source](../../Engine/Source/Editor/TextureEditor) |
| `StaticMeshEditor` | Static-mesh inspector, preview, material overrides, and mesh-specific editor tools | [source](../../Engine/Source/Editor/StaticMeshEditor) |
| `AssetForgeBuiltins` | Built-in texture, static-mesh, Scene and material imports, including FBX image discovery and DDS capture. Engine owns decoded texture source and optional block retention | [source](../../Engine/Source/Editor/AssetForgeBuiltins) |
| `DurinLauncher` | Minimal executable entrypoint for the configured editor or game runtime variant | [source](../../Engine/Source/Editor/DurinLauncher) |

## Developer Modules

Developer modules are target-selected authoring/tool infrastructure. Their
physical root communicates ownership but does not select them for a target.

| Module | Primary responsibility | Source root |
| --- | --- | --- |
| `TargetPlatform` | Immutable tool target resolution, selected Shader target and operation capabilities; depends only on Core/RHI, owns no assets, compiler execution, DDC or publication, and is excluded from DurinGame | [source](../../Engine/Source/Developer/TargetPlatform) |
| `DerivedDataCache` | Immutable canonical build definitions, build services and session handles, status-only completion facts, deterministic output messages, transient non-cacheable logs, owning-layer infrastructure logging, and backend-neutral structured-record Get/Put; bounded local diagnostics and exclusive offline maintenance; record encoding, compression, validation, and byte-oriented filesystem persistence remain private; depends only on `Core`, with request owners and inline/Core task scheduler adapters but no asset policy or worker pool | [source](../../Engine/Source/Developer/DerivedDataCache) |
| `ShaderBuild` | Editor/tool-lifetime Shader module interface: Slang compiler/resolver, dependency manifests, source fingerprints, shared mounted/generated subscriber and compiler flights, private output LRU and Cook input capture, registered shared-output sessions and verified immutable source-closure resolution, generated-source handling, and deterministic cooked-library production; excluded from DurinGame | [source](../../Engine/Source/Developer/ShaderBuild) |
| `TextureCompressor` | Pure Texture2D/TextureCube/VolumeTexture normalized-value recipes, panorama normalization, offline compression, recipe metrics and versions through one editor-lifetime module interface; no DDC, Build Framework, key, payload codec, live Texture object, PostLoad, scheduler, or result-application authority | [source](../../Engine/Source/Developer/TextureCompressor) |
| `MeshBuilder` | CPU StaticMesh render construction via FStaticMeshBuilder and IMeshBuilderModule, with editor-lifetime residency and a render builder version; Engine owns keys, caching, PostLoad, and application | [source](../../Engine/Source/Developer/MeshBuilder) |
| `AssetMaintenance` | UI-neutral project asset compatibility batches, mounted-package snapshots, deterministic reports, and canonical resave orchestration; selected by authoring and tool targets but excluded from game Runtime | [source](../../Engine/Source/Developer/AssetMaintenance) |
| `GameExport` | Tools-only native export request validation, source-stage preflight, native closure inspection, Runtime.json emission and transactional publication, hosted by DurinExportTool; excluded from DurinGame | [source](../../Engine/Source/Developer/GameExport) |

## Project Modules

Game projects own their own module mapping; discover build membership from
[`Durin.dworkspace`](../../Durin.dworkspace). For the repository sample project,
[`Sandbox/Sandbox.dproject`](../../Sandbox/Sandbox.dproject) maps the `Sandbox`
gameplay module to [`Sandbox/Source/Runtime/Sandbox`](../../Sandbox/Source/Runtime/Sandbox).
Shared Engine API migrations must include all workspace consumers and their
declared native-test roots, even when the implementation belongs to Engine.

## Common Cross-Module Routes

| Task language | Start with | Expand only when needed |
| --- | --- | --- |
| explicit build target/profile, immutable capabilities or Cook target settings | `TargetPlatform` | Core for stable identities; [target policy](../Runtime/Assets/Build/TargetPlatforms.md) for family projections and detached preparation; Engine owns assets and Cook publication |
| generic DDC bucket/key get or put | `DerivedDataCache` | Engine owns asset policy and orchestration; pure recipe modules own transformations |
| canonical build definition, input binding validation, or shared resolve/build/cache protocol | `DerivedDataCache` | [Build protocol](../Runtime/Assets/Build/DerivedDataBuild.md): registered functions own explicit inputs, shared outputs and validation; consumers own typed assembly and error translation; compiling managers retain scheduling and application |
| asset catalog, registry scan/cache, dependency or referencer query | `AssetRegistry` | `Engine` only for loading, mutation, package writing, or Cook |
| package linker tables, serialized type identity, canonical Map-key tokens, DAST v18 codec | `CoreDObject` | `AssetRegistry` for bounded metadata projection; `Engine` only for asset preparation/publication and graph application |
| asset package, redirector, loading, mutation, cook | `Engine` | `AssetRegistry` for persistent metadata; `CoreDObject` for package/object link identity; editor modules for UI |
| actor, component, level, world, runtime asset type | `Engine` | `CoreDObject` or rendering modules at their owned boundary |
| debug line, point, sprite, primitive draw submission | `Engine` | `RenderCore` for copied value vocabulary; `Renderer` only for collection and GPU execution; `LevelEditor` only for editor-specific producers |
| Global/Material/mesh shader category, typed shader map, render resource, stable Vertex Factory type, view-state ID | `RenderCore` | `Engine` for scene views and accepted Material compiler results; `RHI` for GPU abstraction; `Renderer` for adaptation, bounded exact-set storage, frame use, and explicit generation fan-out |
| authored non-Material Shader compilation, dependency manifests, Shader DDC, Slang, or cooked Shader-library production | `ShaderBuild` | `RenderCore` only for public request/value types and codecs; `Engine` for Cook transaction integration |
| target shader metadata codec, compact native binding policy, target-settings profile, or artifact identity | `ShaderFormat` | `RenderCore` adapts reflection; `ShaderBuild` generates code from the same map; native backends validate device/function compatibility |
| render pass, visibility, draw preparation, renderer scene | `Renderer` | `RenderCore`, `Engine`, then `RHI` |
| Vulkan capability, device, pipeline, descriptor, swapchain | `VulkanRHI` | `RHI` for backend-neutral contract; `Renderer` only for consumer behavior |
| Metal device, command submission, resource, pipeline, and drawable | `MetalRHI` | `RHI` for backend-neutral contract; `ApplicationCore` for native-window ownership |
| editor workspace, reflected details, thumbnail manager/pool | `DurinEd` | The owning feature editor for concrete renderers; `ContentBrowser` for presentation |
| Content Browser | `ContentBrowserData`, `ContentBrowserAssetDataSource`, `ContentBrowserFileDataSource`, `ContentBrowser`, `MainFrame`, `DurinEd` | `MainFrame` supplies the weak data-service host binding; `AssetForgeBuiltins` and feature modules independently register create/import/details/context contributions and asset definitions |
| importing assets | `AssetForgeBuiltins`, `AssetTools`, `DurinEd` | Engine module contract for Texture recipes; `MeshBuilder` for StaticMesh recipes; plus `Engine` and the destination runtime asset type |
| local asset DDC request flow for StaticMesh or Texture2D/TextureCube/VolumeTexture assets | `Engine` | Engine owns family identity, codecs, cache policy and application; texture, StaticMesh render and physics functions use registered shared-output sessions; Developer build modules supply pure typed recipes |
| project compatibility audit and canonical-resave batch | `AssetMaintenance` | `Engine` for per-package schema/load validation and atomic package mechanisms; `MainFrame` for private Editor task state and presentation; `AssetTools` for editor save policy |

Engine public headers are a repository-owned module contract rather than an
installed external SDK. They must include what they use and resolve through
Engine's declared public dependencies. Native application/window integration
is an Engine implementation dependency; consumers needing `ApplicationCore`
declare it directly. `DMeshComponent` is the reflected superclass for
mesh-backed primitive components and exposes their common indexed material-slot
contract, reflected positional overrides, and shared material-binding updates. Render-state recreate
contexts are Engine-private implementation details and are not part of the
public surface.

After selecting modules, prefer targeted symbol searches such as:

```powershell
rg -n "FAssetRegistry|ContentBrowser" Engine/Source/Runtime/AssetRegistry Engine/Source/Runtime/Engine Engine/Source/Editor/ContentBrowser
```

Do not read every module descriptor or scan every source root merely to confirm
the mapping.
