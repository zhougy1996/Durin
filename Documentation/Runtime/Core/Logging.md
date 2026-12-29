# Logging

Summary: Define process log ordering, bounded admission, single-consumer delivery, and shutdown behavior.

Modules: Core

Last reviewed: 2026-12-29

`FLogger` owns log ordering, sink delivery, and optional delivery of unread records for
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
console and file thresholds independently for the session. With pending delivery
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
never replayed to sinks or the pending buffer.

Producers never wait for queue space. A full queue drops Trace through Warn
and routes Error directly to stderr. Neither case receives a sequence or
enters the pending buffer. The dispatcher reports accumulated drops to stderr during
periodic flushing and shutdown. A slow stderr write can block its caller.

Fatal makes one bounded direct stderr write before trying to enqueue for file
and pending delivery. It skips that attempt on lock contention or saturation and never
waits for the worker. The operating system can still block a stderr write.
The caller decides whether to terminate. Startup failure uses the same direct
output path and exits without entering the logger.

## Pending Records

A host can set `PendingLogCapacity` at initialization to collect records for
one consumer. Zero disables collection. After attempting terminal and file
output, the dispatcher moves each accepted record into the buffer regardless
of output thresholds. A full buffer discards the oldest unread record.

`FLogger::DrainPendingLogs` transfers the pending records in sequence order
and the number skipped since the previous drain. The consumer owns the batch.
Core retains no copy for replay. Shutdown discards unread records.

The only structured source label is `FLogRecord::Module`. Producers can put
a searchable topic such as `[GC]` at the start of the message. The console
and file writer leave these prefixes in the message. No parser or separate
category field is required.

## Console And Files

Core writes plain UTF-8 to redirected streams. Interactive Windows consoles
receive wide text. Warning and error colors are best effort on terminals.
Files include local time, severity, module, sequence, thread and source
location. A failed destination reports directly to stderr. Remaining outputs
and pending delivery continue. A staged runtime requires a writable log at startup.

Each session creates numbered segments exclusively. Rotation starts a new
file before the next record would exceed the encoded byte budget. One
oversized record can occupy a segment on its own. The active crash path
follows the open segment and clears when the file closes.

At startup, retention groups only regular files in the current variant's
session naming format. Active sessions hold a lease across rotations and
can temporarily exceed the session limit. Cleanup skips links and unknown
names, including files from older naming schemes.

## Shutdown

The dispatcher periodically flushes the file. Shutdown closes admission,
drains accepted records in order, flushes and joins the dispatcher, then
releases files and discards pending records. Normal shutdown waits for output attempts and
does not guarantee durability against power loss.

Process placement of logger initialization and finalization is defined by
[Runtime Lifecycle](../Application/RuntimeLifecycle.md).

## Related Documentation

- [Runtime Lifecycle](../Application/RuntimeLifecycle.md)
- [Native Crash Diagnostics](NativeCrashDiagnostics.md)

## Related Code

- `Engine/Source/Runtime/Core/Public/Logging/Logger.h`
- `Engine/Source/Runtime/Core/Private/Logging/Logger.cpp`
