# macOS native crash analysis

Use [CrashTool](../../../Tools/CrashTool/) with Python 3.10+ and the Xcode
command-line tools. Analysis runs explicitly, offline. For Windows and common
context discovery see [native crash analysis](BuildAndRun.md#native-crash-analysis).

## Analyze a local incident

```sh
python Tools/CrashTool "<CrashDirectory>" --wait 10
python Tools/CrashTool "<CrashDirectory>" --context-only
```

Launch caches the main image UUID at installation. On a hardware memory fault
it writes the context through the reporter thread, restores the default signal
disposition and lets the faulting instruction execute again. Software signals
are redelivered on the current thread. A failure before installation can leave
only an Apple report. The context's exception address can be a data address.
Use the instruction offsets from the incident for stack analysis.

CrashTool accepts the modern two-part Apple JSON crash format (type 309).
It checks the user and system Library/Logs/DiagnosticReports directories,
matching the process ID, capture time within five seconds of the context,
executable path and available signal and UUID. Redacted paths require the
same filename and UUID. Multiple matches require explicit selection.
The default wait is zero and the maximum is 60 seconds. Automatic discovery
tries to retain a copy as `SystemCrash.ips` beside the context. Apple may delay
or suppress reports. A missing incident leaves context-only diagnostics.

## Analyze a copied crash

```sh
python Tools/CrashTool "<CopiedCrash>" --report "<Incident.ips>" --symbols "<PrivateArchive>"
```

Copy the context, completion marker and matching IPS together. Omit
`--report` when the retained copy is present. Explicit reports undergo the
same identity checks. The analyzer accepts a UUID-indexed symbol archive,
a directory of bundles or a single dSYM. A matching architecture and UUID
are mandatory. The analyzer uses the captured image base plus frame offset
with atos, regardless of the current executable's path or name.

Find the full text report and adjacent `CrashReport.json` under the printed
`Build/CrashAnalysis/apple-*` directory. The JSON faultingThread is an index
into threads. Each frame's module index identifies an entry in modules.
Raw offsets remain available when symbols are missing. A nonzero analysis
status indicates failure to recover any source location on the crashed
thread or failure to obtain a report. Optimized code can lose or merge
frames. On arm64, a caller with line zero may resolve at the preceding
call instruction within the same function. The text flags this explicitly
and JSON preserves both offset and callSiteOffset. A leaf PC is never
adjusted. Names supplied by Apple can appear without verified line numbers.

## Keep symbols with a release

Debug and optimized Release links produce private, UUID-indexed dSYMs in
`Build/Symbols/MacOS`. Keep the original archive outside disposable build
storage. Rebuilding the same commit can produce different UUIDs. Removing
an archive does not cause an unchanged binary to relink.

For source-built macOS exports, preserve `Delivery.evidence/Symbols` alongside
the export receipt. Its `Symbols.json` records delivered images and available
bundles, including renamed Game executables. Stage uses the equivalent
`<output>.evidence/Symbols` layout. Third-party libraries may lack symbols.
Prebuilt backends require their original provider's archive. Only distribute
the delivery directory or Game.zip. Treat symbols, contexts and reports as
private because they may identify local paths and source details.

## Run opt-in acceptance

Build the named test through [DevTool](../../Agents/Testing.md) in the
corresponding Editor preset. The disabled fault case runs only in a child
launched by the qualification script. Each case uses a distinct copy of
the same binary to separate system incident histories. Ordinary tests do not intentionally
crash. Expect Apple diagnostic reports and possible system notifications.

```sh
./DevTool test MacOSProcessCrashHandlerTests --preset MacOS-arm64-Debug-DurinEditor
python Tools/CrashTool/qualify_macos.py Debug
./DevTool test MacOSProcessCrashHandlerTests --preset MacOS-arm64-Release-DurinEditor
python Tools/CrashTool/qualify_macos.py Release
```

The driver checks protected and unmapped memory on the main and worker
threads, a fault inside a test-only dylib, abort and terminate. It validates
the real report, thread and source location. Retain the printed
`Build/CrashQualification-*` directories for diagnosis.

For product acceptance first build DurinLauncher in the Editor preset and
SandboxGameReceipt in the Game preset. Supply a fresh Sandbox export from
`DevTool export --archive` with the same configuration. Replace Debug with
Release for optimized coverage.

```sh
python Tools/CrashTool/qualify_macos.py Debug --products --export "<SandboxExportDirectory>"
```

This starts disposable children with `--wait-for-process`, sends SIGABRT
before the application loop and leaves early startup contexts in the
executable's Crashes directory. The export case copies Delivery to a fresh
location and uses only the export's private symbol archive. Failures before
the wait, missing system reports, unresolved expected frames and timeouts
are failures of this gate. No crash switch is compiled into the product.
