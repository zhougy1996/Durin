# Exporting A Game

Summary: Export a Win64 or macOS arm64 Game through the engine tool, DevTool, or Editor and identify a completed delivery.
Last reviewed: 2026-12-30

## Prepare the project

Save project and asset changes before exporting and keep the inputs unchanged
until the job finishes. Configure the default Level, GameMode/default data and
AssetManager rules in the project. Cook follows those declarations and serialized
asset references; an ordinary Sandbox export needs no additional pawn-mesh root.
See [Cook policy](../../Runtime/Assets/Build/Cooking.md#primary-asset-policy-and-cooked-discovery).

Use a new output directory for every job. An existing directory is rejected,
including one left by a failed export. Build/Cook caches can still be reused.

On Windows, keep the [full Game executable path](../../Runtime/Application/GameDeployment.md#startup-modes)
within 200 UTF-8 bytes, including `Delivery/Binaries/Win64/<Project>.exe`.
Non-ASCII characters can take several bytes. Run `--preview` to check the
destination. If it is too long, choose a shorter output directory such as
`D:/Games/Run01`. Use the same budget when moving or extracting a Game.
You can keep your existing Cook directory.

## Choose a client

The source engine's `ExportComponent` build target supplies DurinExportTool, its
Cook host, dependencies and backend metadata beside the Editor executable.
The direct engine tool needs absolute project/output paths and selects the
Release Game configuration by default:

```powershell
.\Engine\Binaries\Win64\Debug\Runtime\DurinEditor\DurinExportTool.exe export --project G:/Workspace/DurinLab/architect/Sandbox/Sandbox.dproject --output G:/Workspace/DurinLab/architect/Build/Exports/Sandbox/Run001 --verify --archive
```

This builds compatible Game products incrementally, cooks the project's declared
roots, stages the delivery, runs a bounded startup check and creates Game.zip.
Use `--configuration Debug` for a development Game. Verification checks bounded
startup; it does not replace gameplay or clean-machine qualification.

DevTool forwards the same worker request and resolves relative paths from the
checkout:

```powershell
.\DevTool.bat export --project Sandbox/Sandbox.dproject --output-dir Build/Exports/Sandbox/Run002 --configuration Release --verify --archive
```

On Apple silicon, build the Editor export component and run the same workflow
from the checkout. Choose a fresh output path on every run.

```sh
./DevTool build ExportComponent
./DevTool export --project Sandbox/Sandbox.dproject --output-dir Build/Exports/Sandbox/Mac001 --verify --archive
```

Use `--preview` to check configuration/capabilities and show planned phases
without executing the job. A successful preview does not establish product
freshness or closure; those checks run during export. Preview creates no output
and reports no product fingerprint. `--build reuse --cook reuse` explicitly
requires existing compatible native receipts and committed Cook outputs.

Source exports keep reusable Cook output under
`<Project>/Saved/Cooked/<Platform>-<Architecture>/<Configuration>/`.
For example, a Release export on Apple silicon uses
`Sandbox/Saved/Cooked/MacOS-arm64/Release/` for Sandbox. Use `--cook-dir`
to select an exact directory. Old flat Cook directories cannot be reused.
Choose a fresh directory and run `--cook auto` with matching Game products.
Only remove a Cook directory you own after all users have finished.
The [cache and logs](../../Runtime/Assets/Build/Cooking.md#output-transaction)
remain available outside that directory.

Open **File > Export Game** in the Editor. Choose Debug or Release, set an
absolute path to a directory that does not exist yet and optionally enable
startup verification and archiving. **New path** suggests a temporary location.
**Preview** shows the planned phases without saving documents or creating output.

Choose **Export...** and then **Save All and Export** to save open documents
and dirty packages before starting the worker. Resolve any save failure before
retrying. Closing the window dismisses an unanswered confirmation. An active job
continues in the background. Reopen the window to check progress or use
**Cancel** to stop the job and its child processes. Partial files may remain
for diagnosis.

An installed component supplies its own worker/backend metadata. Its currently
supported capability is compatible prebuilt native and committed Cook reuse;
source compilation and new offline Cook are not provided. The Editor can select
it through an absolute `DURIN_EXPORT_COMPONENT` path. Restart client/worker
processes after updating a tool installation: component admission is cached for
the process lifetime. See [component and backend ownership](../../Runtime/Application/GameExport.md#component-and-backends).

## Use the delivery

A completed export contains `Delivery/`, optional `Game.zip`, and
`ExportComplete.json`. The final marker binds Delivery/Runtime.json and the
requested archive. Treat an absent or mismatched marker as an incomplete job;
choose a new output path to retry. Earlier exports remain untouched.

On macOS, run `./Delivery/Binaries/MacOS/Sandbox` for the Sandbox project.
The filename matches the exported project. Preserve executable permissions
when unpacking. This is a directory-based Game for local use, without an app
bundle, Developer ID signature or notarization. On Windows, run
`Delivery/RunGame.bat` or its Binaries/Win64 executable. Move the entire Delivery
tree together and keep the layout intact. Runtime admission independently
checks its manifests and required files. User configuration, logs and caches go to per-user storage, outside the
installation. Low-level `stage` writes the same runtime tree and final marker
directly in its requested fresh directory, without a Delivery wrapper.

Win64 Release prerequisites include the declared MSVC runtime and a compatible
Vulkan driver/runtime; an archive does not install them. Debug CRT requires an
explicit development environment. See [delivery layout and writable storage](../../Runtime/Application/GameDeployment.md#delivery-layout-and-writable-storage)
and [export completion](../../Runtime/Application/GameExport.md#invocation-and-completion).

Debug runtime checks use the default validation setting of `off`. An installed
Vulkan validation layer is optional development tooling. To request it, use the
[Vulkan application setting](../../Runtime/Rendering/RHI/RHIDiagnosticsAndConformance.md#diagnostic-configuration-and-lifetime).
