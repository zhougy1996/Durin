# Run Python Editor Scripts

Summary: Run trusted GameThread scripts using the selected editor's native Toolsets and transaction scopes.
Modules: DurinPython, MainFrame, DurinEd

Last reviewed: 2026-10-20

## Prepare and Run

The first supported host is Windows x64 with packaged CPython 3.13.15. Prepare
the SDK before configuring/building the editor:

```powershell
.\DevTool.bat dependency prepare python
```

On macOS the dependency tool does not download an editor SDK. For native-host
verification, select a matching GIL SDK with `./DevTool configure -DDURIN_PYTHON_SDK_ROOT=/absolute/sdk`.
Its layout and code-signing requirements are in the [runtime contract](../Architecture/Tools/PythonTools.md#ownership-and-runtime).
This does not install or search the user's system Python.

Then follow [build/run guidance](../../Agents/BuildAndRun.md). Python is optional;
ordinary editing remains available when the runtime is absent. SDK preparation
after configuration requires reconfiguration to enable the binding.
To explicitly disable embedding, configure with
`--define DURIN_ENABLE_PYTHON=OFF`; use `--define DURIN_ENABLE_PYTHON=ON` to
restore it after preparing the SDK. The disabled build retains the panel and
reports that Python is unavailable when a script is requested.

Open **Tools → Python Scripts** in the workspace or **Window → Python Scripts**
in Editor Tools. Enter an absolute or project-relative path to a UTF-8 `.py`
file and select **Run**. Both commands open the same native window. **Copy output**
copies the full captured output and exception details, including text clipped
in the list. Closing the window keeps the job and its result available on reopen.
Cancel requests cooperative cancellation. Scripts run in the editor process with
normal process privileges; use trusted scripts. No packages are installed from
the user's Python environment.

You can also select a single `.py` file in the Content Browser, right-click it,
and choose **Run Python Script**. This works for ordinary files under Engine or
project content, including physical directories without an asset identity. The
Python Scripts panel opens with the selected path and shows the same job state,
output, errors and Cancel control. A running panel job must finish or be cancelled
before another file can run through this entry. The action is disabled while Play
disallows content mutation; it does not add script authority to edit read-only
documents. Missing files and unavailable Python are reported in the panel.

For a ready-to-run example, open Engine content at
`Scripts/Examples/CreateTestScene.py` and choose **Run Python Script** with an
empty writable Level open. It creates five `Example_*` Actors including an empty origin,
camera, directional light, point light and player start. It also
edits camera position and light properties. Ctrl+Z removes the whole example;
Ctrl+Y restores it. It loads no geometry assets and does not save the Level.
The example identifies its Actors through a persistent `Tags` marker. Running it
again while any marked Actor exists reports an error before editing, even if its
label changed. Undo followed by another run reuses the `Example_*` labels; internal
object names may differ because history retains the original objects.

Run `Scripts/Examples/CreateWaterBodiesDemo.py` in an empty writable Sandbox
level to generate the [Water Bodies demo](../../Runtime/World/WaterSurfaces.md#sandbox-demo).
The Sandbox project enables the Water plugin. Save the generated level after the script runs.

Load existing assets through `DAssetEditorSubsystem.LoadAsset(ObjectPath)` with
a top-level object path such as `/Engine/Models/Box.Box`. An unresolved path
returns `None`. Meshes retain authored dimensions. Use the actor transform
to size an instance.

For an explicit startup script, set `DURIN_PYTHON_SCRIPT` to its absolute path in
the launching process before starting the editor. Unset it after the intended
launch. The editor log records the final status, output and traceback.

## Discover and Call Tools

```python
import durin

for tool in durin.tools.list():
    print(tool['toolset'], tool['tool'], tool['version'])

print(durin.tools.describe('editor.pie', 'pause'))
print(durin.tools.call('editor.pie', 'status', {}))
```

These are the native two-part names, not MCP's escaped advertised names.
The default external session sees only externally exposed tools. Availability
is checked when the tool executes, not inferred from discovery.

To pause an already playing session:

```python
import durin

try:
    result = durin.tools.call('editor.pie', 'pause', {'paused': True})
    print(result['state'])
except durin.ToolError as error:
    print(str(error))
    print(getattr(error, 'diagnostics', []))
```

`call` executes immediately on GameThread and returns final business data,
including None for a native null result. Scripts block editor UI interaction
until the script returns. Call rejects tools declared as potentially pending before
their provider executes.
Explicit `version=...` pins a known contract; mismatches fail without retry.

Scripts run to completion on the editor thread. To migrate an existing
`durin.defer` callback, call the function directly. For immediate tools, replace
`yield durin.tools.submit(...)` with `durin.tools.call(...)`. Tools that require
later editor ticks must complete outside the script before it uses their results.

## Group Native Edits

```python
import durin

with durin.ScopedEditorTransaction('Edit scene'):
    result = durin.tools.call('your.toolset', 'read', {})
    durin.tools.call('your.toolset', 'edit', {'value': result['value'] + 1})
```

Replace the example tool names with registered native tools. Participating edits
use the same native history as C++. Nested scopes join one outer recording.
Normal exit and exception exit both End; exceptions propagate. Calling the scope's
`cancel()` discards the entire recording, including from an inner scope. Applied
edits remain after exception or cancellation. Neither operation promises rollback.
Use `with` so exceptions and cancellation exit the scope. If you call `__enter__()`
manually, pair it with `__exit__()` or `cancel()`. Returning from a script or dropping
the wrapper leaves a manually opened recording active.

## Query and Edit Actors

Actor edits require write access to the current level. A native headless host
without a registered level policy must explicitly select
`WritableWithoutRegisteredPolicy` when creating the session.

```python
import durin

actors = durin.get_editor_subsystem(durin.types.Durin.DEditorActorSubsystem)
level = actors.GetEditorLevel()
if level is None:
    raise RuntimeError('No editor Level')

with durin.ScopedEditorTransaction('Create empty Actor and camera'):
    empty = actors.SpawnActor(level, durin.types.Durin.AActor, durin.types.Durin.FTransform(),
                               Label='PythonEmptyActor')
    camera = actors.SpawnActor(level, durin.types.Durin.ACameraActor, durin.types.Durin.FTransform(),
                                Label='PythonCamera')
    if empty is None or camera is None:
        raise RuntimeError('Actor creation failed')

    root = actors.GetActorInfo(level, camera).RootComponent
    location = root.get_editor_property('RelativeLocation')
    location.x += 100.0
    root.set_editor_property('RelativeLocation', location)
```

This works in an empty writable Level: the Actor and ActorComponent bases expose
their derived types through inherited `ScriptType`, without an existing instance
or per-subclass annotation. `ScriptNoExport` excludes a class and its descendants.
Other members still require their own exposure. Plain Actor has no default root
component; the camera above supplies one for transform editing. After the scope
ends, Ctrl+Z removes both actors and Ctrl+Y restores them with the edited camera
transform as one history entry.

`actor.get_name()` returns its internal object Name; `actor.GetActorLabel()` and
`actors.GetActorInfo(level, actor).Label` return the display label. Use
`actors.SetActorLabel(level, actor, 'Camera')` for ordinary editor renaming.
`RenameActor` is an internal-name operation and leaves the label unchanged.
Labels are not identity keys. For application membership, use a persistent marker
such as `actor.set_editor_property('Tags', [durin.FName('MyTool.Scene')])`.

The `Name` argument requests an internal name and may receive a numeric suffix.
For an exact internal name, pass
`NameMode=durin.types.Durin.ESpawnActorNameMode.RequiredReturnNull`; a conflict returns None
without construction or history. `RequiredErrorAndReturnNull` also logs an
error. `Requested` is the default. These policies also apply to `RenameActor`.

The same service provides DuplicateActors, DestroyActors, SetActorLabel, RenameActor,
AttachActors and DetachActors. Supply explicit Level and Actor arguments;
selection does not determine targets. Creation returns Actor or None, duplication
returns an Actor list (empty on failure), and other edits return bool. Successful
no-ops also return true and create no history. Per-operation failure details are
not exposed. Invalid queries raise durin.ScriptAccessError. Type errors and stale
arguments raise binding exceptions before the edit. Empty and duplicate batches
are rejected. Queries inspect the editor Level during PIE; editing requires
stopped play.

## Edit Reflected Properties

Use `actors.GetComponents(level, actor, durin.types.Durin.DCameraComponent)` to
find an Actor's camera components, including non-root components. Omit the
type argument to list all its live owned components. A type filter also matches
derived types.

Use `component.list_editor_properties()` to discover readable editor properties.
The returned dictionary is keyed by the names accepted by the read and write
helpers. Each entry reports a display type and whether the field is writable
under the current editor policy. Use the helpers to read and replace a value.

```python
def move_component(component):
    location = component.get_editor_property('RelativeLocation')
    location.x += 10
    with durin.ScopedEditorTransaction('Move component'):
        component.set_editor_property('RelativeLocation', location)
```

Values are copies, so assign modified nested values back before replacing the
native property. Direct assignment is also available for `ScriptReadWrite`
fields. Helpers require editable reflected fields; native read-only,
nontransactional and excluded fields reject writes. The target must belong to
the current editor Level and the native Host must grant write access. Assets and
subsystem fields cannot be edited this way. Root fixed arrays cannot be replaced;
supported structs, dynamic arrays and maps can.

Native validation, notifications, dirty state and Undo/Redo follow ordinary editor
editing. A rejected value raises `ValueError`; denied editability raises
`durin.ScriptAccessError`. Earlier successful edits and their undo history remain
when a later value is rejected. Deferred validation is unavailable in this
synchronous helper.

## Discover Native APIs and Generate IDE Hints

Use `dir(durin.types)` to discover namespaces and `dir(durin.types.Durin)` to
find the native types published in `Durin` by loaded modules. Use
`dir(durin.types.Durin.DEditorActorSubsystem)` to find its methods. Inspect a method's
`__doc__` or call `help(durin.types.Durin.DEditorActorSubsystem.SpawnActor)` for its Python
signature. Type docstrings retain the native qualified name for `get_type`.

Run this in an editor Python job to write completion declarations, using your
checkout's absolute path:

```python
from pathlib import Path
import durin

output = Path(r'D:\Studyspace\Durin-architect\Build\PythonStubs\durin\__init__.pyi')
output.parent.mkdir(parents=True, exist_ok=True)
output.write_text(durin.generate_stubs(), encoding='utf-8')
```

Add the checkout's `Build/PythonStubs` directory to your IDE's Python analysis
paths. Regenerate after loading modules or changing reflected APIs. The snapshot
contains declarations for published native APIs, including Actor editing;
generation itself performs no scene edits. Defaults displayed as `...` can be
omitted. Native-only defaults still require an explicit value. Hints cannot prove
object lifetime, editor permissions or numeric/container limits; those checks
still occur when the script runs. Dynamic Toolset calls retain their runtime
discovery workflow above.

## Supported Scope

Scripts have fresh globals but share imported module state. Source is limited to
1 MiB and output/error text to 64 KiB each. Native hosts can configure one optional
total-elapsed JobDeadline, including queueing and execution. The default has no
fixed deadline. It cannot preempt native code. Tool values follow Core limits.
Use builtin/pure-Python standard-library facilities. Native extension packages,
background Python threads and cancellation suppression remain unsupported.
Exposed native types are available through durin.get_type(qualified_name), and
get_editor_subsystem(type) returns an existing exposed service on the selected
Host. These object wrappers support identity, inheritance, get_name/get_class
introspection and direct calls to methods explicitly marked ScriptCallable.
Reflected methods keep their C++ names or the exact `ScriptName` alias. Python
helpers use snake_case. Reflected method keywords use the exact C++ parameter
names, including case. Property keys, attributes and
struct constructor keywords use the exact native field names, including boolean prefixes. Calls accept
positional and keyword arguments and reflected defaults. Native-only
defaults require explicit arguments; unsupported signatures are not published.
Services must opt their methods into script exposure. The Actor subsystem above
uses ordinary reflected native methods and result types.

Script-exposed attributes can be read. Mutable ScriptType structs and intrinsic
math values support default/named-field construction and detached writable
fields. Struct and container reads return copies: write modified nested values
back to their containing struct or object with the property helpers above.
Name and Guid accept validated strings; enums require the exact reflected enum
type, and object parameters require compatible live proxies (or None).

Methods return None, a single output, or a return-first tuple. A bool return with
out parameters uses None for failure and packs only the out values on success.
Input/output reference parameters still need inputs. Invalid arguments and
conversion budgets reject calls before native effects; failure while converting
outputs preserves a native operation that already completed. See the adapter
contract for exact supported types, budgets and lifetime rules.

Use ScopedEditorTransaction when multiple native edits should share one history
entry. A job alone does not create a transaction. Completed edits remain if a
later operation fails or the job is cancelled.

See the [adapter contract](../Architecture/Tools/PythonTools.md) for ownership,
conversion rules, resource limits and shutdown behavior.
For agent submission, polling and cancellation over authenticated local MCP, see
the [MCP script workflow](LocalMCP.md#submit-inspect-and-cancel-python-scripts).
MCP and the panel share one runtime with independent job/session ownership.
