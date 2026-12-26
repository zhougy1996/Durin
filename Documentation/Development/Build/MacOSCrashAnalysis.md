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
frames. Names supplied by Apple can appear without verified line numbers.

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
