# Logging

Summary: Define process log ordering, bounded admission and history, sink durability, and shutdown behavior.

Modules: Core

Last reviewed: 2026-12-29

`FLogger` owns log ordering, sink delivery, and bounded structured history for
one process session. Editor presentation is a consumer of this contract and
does not participate in producer admission or sink completion.

## Ordering And Admission

Every accepted record receives one monotonically increasing, nonzero sequence
before it enters ordered dispatch. Sequence order, not timestamp order, is
authoritative across concurrent producers. Each session starts at
sequence 1. Before initialization, during shutdown and after shutdown,
new messages go only to standard error. They receive no sequence and are
never replayed to sinks or history.

The asynchronous producer queue and retained history are independent bounded
resources. Trace and Debug records may be dropped immediately when the queue is
full; Info and Warn wait only for a bounded interval. Error and Fatal wait for
queue admission while the logger is running. Dropped lower-priority records are
coalesced into an ordered Warn summary when queue capacity becomes available.

## Structured History

History retains accepted records after they reach dispatch, independently of
terminal and file sink thresholds. Oldest-history eviction is normal and cursor
readers receive an explicit gap count instead of a silent discontinuity.

Structured-log consumers call `FLogger::ReadRecords` with the next desired
sequence. Reads return ascending records in a bounded batch, the retained
oldest/newest sequences, the next cursor, and any history-eviction count.
Each batch owns its records and remains usable after eviction or shutdown.
Reads are safe during publication. The logger never calls consumer code when
publishing or reading history. Sink completion and admission do not wait for
the UI to consume a batch.

`FLogRecord::Module` identifies the source module. `GetCategory()` returns the
effective category, defaulting to the module. Presentation and search use
both values and show the label once when they agree.

## Sink Durability And Shutdown

The dispatcher owns terminal and file sink writes. Error and Fatal calls return
after active sink attempts and the intentional flush path complete; they never
wait for editor UI work. Sink failures use the fallback stderr path and still
release reliable producers.

Shutdown wakes producers waiting for capacity or durability. An accepted
reliable call can then return before its sink flush. Shutdown still drains
accepted records in sequence, flushes and releases sinks, and ends the session
history. Log files are closed before shutdown returns, so callers can remove
the log directory while the logger object remains alive. Public flush operations
serialize with initialization and shutdown.
Process placement of logger initialization and finalization is defined by
[Runtime Lifecycle](../Application/RuntimeLifecycle.md).

## Related Documentation

- [Runtime Lifecycle](../Application/RuntimeLifecycle.md)
- [Native Crash Diagnostics](NativeCrashDiagnostics.md)

## Related Code

- `Engine/Source/Runtime/Core/Public/Logging/Logger.h`
- `Engine/Source/Runtime/Core/Private/Logging/Logger.cpp`
