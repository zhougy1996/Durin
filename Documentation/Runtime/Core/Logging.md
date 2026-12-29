# Logging

Summary: Define process log ordering, bounded admission and history, explicit flush, and shutdown behavior.

Modules: Core

Last reviewed: 2026-12-29

`FLogger` owns log ordering, sink delivery, and bounded structured history for
one process session. Editor presentation is a consumer of this contract and
does not participate in producer admission or sink completion.

## Output policy

The host selects the console stream and log directory at startup. Launch uses
stdout. DurinAssetTool reserves stdout for command results and routes console
diagnostics to stderr, including during cook. Startup diagnostics before
configuration use the same stderr fallback as other pre-session messages.

`LoggerInit` reads the published `Core.Logging` settings once. A missing value
keeps its default. Invalid levels, malformed unsigned values and conversion
overflow produce warnings and keep defaults. Initialization bounds the decoded
settings and direct `FLogSettings` inputs alike. The dispatcher applies the
console and file thresholds independently for the session. With history
disabled, producers skip formatting and record construction below the lowest
threshold of the available sinks. If both sinks fail to open, Error and Fatal
use stderr. Call arguments still evaluate unless a macro suppresses the call,
as Shipping does for Trace and Debug.

## Ordering And Admission

Every accepted record receives one monotonically increasing, nonzero sequence
before it enters ordered dispatch. Sequence order, not timestamp order, is
authoritative across concurrent producers. Each session starts at
sequence 1. Before initialization, during shutdown and after shutdown,
new messages go only to standard error. They receive no sequence and are
never replayed to sinks or history.

The producer queue bounds ordinary records separately from history. When full,
Trace and Debug drop immediately. Info and Warn wait briefly for space. Error
waits for admission while the session is open and returns after enqueue.
Closing admission wakes waiters. Rejected errors use stderr and cannot enter
a later session. Consecutive drops share one ordered Warn summary. Its first
drop reserves the sequence even when full. Dispatch formats the counts after
releasing the queue lock.

Fatal makes one bounded direct stderr write before trying to enqueue for file
and history. It skips that attempt on lock contention or saturation and never
waits for the worker. The operating system can still block a stderr write.
The caller decides whether to terminate. Startup failure uses the same direct
output path and exits without entering the logger.

## Structured History

Direct sessions default to zero capacity. Zero disables history storage and
copying. Positive capacities are capped at 65,536. Only hosts opting into
configured history read `Core.Logging.HistoryCapacity`. DurinEditor ships with
5,000 records. Game and DurinAssetTool ignore the setting.

Enabled history retains accepted records at dispatch, independently of
terminal and file sink thresholds. Oldest-history eviction is normal and cursor
readers receive an explicit gap count instead of a silent discontinuity.

Structured-log consumers call `FLogger::ReadRecords` with the next desired
sequence starting at 1 for each session. Empty or disabled history leaves the
cursor unchanged. Reads return ascending records in a bounded batch, the retained
oldest/newest sequences, the next cursor, and any history-eviction count.
Each batch owns its records and remains usable after eviction or shutdown.
Reads are safe during publication. The logger never calls consumer code when
publishing or reading history. Sink completion and admission do not wait for
the UI to consume a batch.

The only structured source label is `FLogRecord::Module`. Producers can put
a searchable topic such as `[GC]` at the start of the message. The console
and file writer leave these prefixes in the message. No parser or separate
category field is required.

## Console And Files

Core writes plain UTF-8 to redirected streams. Interactive Windows consoles
receive wide text. Warning and error colors are best effort on terminals.
Files include local time, severity, module, sequence, thread and source
location. A failed destination reports directly to stderr. Remaining outputs
and history continue. A staged runtime requires a writable log at startup.

Each session creates numbered segments exclusively. Rotation starts a new
file before the next record would exceed the encoded byte budget. One
oversized record can occupy a segment on its own. The active crash path
follows the open segment and clears when the file closes.

At startup, retention groups only regular files in the current variant's
session naming format. Active sessions hold a lease across rotations and
can temporarily exceed the session limit. Cleanup skips links and unknown
names, including files from older naming schemes.

## Flush And Shutdown

The dispatcher owns ordinary terminal and file output and periodic flushing.
Explicit `Flush()` puts a marker after all records and drop counts accepted at
that point. The dispatcher acknowledges it after attempting those outputs
and flushing the sinks. Later admissions cannot extend that prefix. An empty
prefix still flushes open sinks. Sink errors are diagnostic. Flush provides
no guarantee against power loss.

Shutdown closes admission, drains records and markers in order, flushes on
the dispatcher and joins it before releasing sinks and history. Log files are
closed before shutdown returns. Flush requests racing shutdown either enter
the drain or observe the closed session.
Process placement of logger initialization and finalization is defined by
[Runtime Lifecycle](../Application/RuntimeLifecycle.md).

## Related Documentation

- [Runtime Lifecycle](../Application/RuntimeLifecycle.md)
- [Native Crash Diagnostics](NativeCrashDiagnostics.md)

## Related Code

- `Engine/Source/Runtime/Core/Public/Logging/Logger.h`
- `Engine/Source/Runtime/Core/Private/Logging/Logger.cpp`
