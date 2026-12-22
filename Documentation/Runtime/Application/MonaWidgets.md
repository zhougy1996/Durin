# Mona Widgets

Summary: MonaCore retains widget geometry and logical paint output per surface and routes input through the same tree.

Modules: MonaCore, Mona

Last reviewed: 2026-12-22

## Ownership and window modes

An application-thread [FMonaWidgetRoot](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MonaWidgetRoot.h) holds one shared content widget. Panels own ordered children and compound widgets own one slot. Each [MWidget](../../../Engine/Source/Runtime/MonaCore/Public/Widgets/MWidget.h) tracks its parent weakly and its root separately. Detach before moving a subtree between roots. Internal child links survive detachment. A native window can be the root content but cannot occupy a child slot.

[MWindow](../../../Engine/Source/Runtime/Mona/Private/Widgets/MWindow.cpp) accepts either a retained tree or a persistent immediate callback. Clear the current mode before switching. Immediate dispatch keeps the same closure alive through self-removal. The editor uses this path and `MViewport::DrawImmediate` for live previews. Retained output currently ends at logical boxes. A root needs no application, active backend or GPU.

## Layout and publication

Call `SetSurface` with logical extent and positive pixels per logical unit. Measurement runs bottom-up and arrangement runs top-down. A collapsed subtree contributes no size, paint or hit entries. Effective clips intersect ancestor bounds and include minimum edges while excluding maximum edges. Picking searches in reverse paint order.

Use change-aware setters outside traversal. Size, tree, collapse or surface changes invalidate the whole root's layout and paint. Color changes invalidate paint alone. `Pick` and input dispatch refresh stale geometry without publishing paint. `Update` returns the same immutable snapshot while clean. `GetSnapshot` only reads the last publication. Snapshot reuse says nothing about GPU uploads or presentation.

## Input and cancellation

Send physical pointer coordinates to `Dispatch`. Widgets receive logical coordinates. A captured pointer continues outside bounds. Key input starts at focus. Events bubble through weak parents until handled. Structural edits during dispatch are queued and validated when applied. A queued request can become invalid before it runs.

Replies request focus, capture or release. A normal pointer up releases capture silently. Detachment, collapse, host cancellation and root teardown clear affected owners before notifying them. Call `CancelInteraction` on host focus loss. A widget owning both devices can receive both loss notifications and must terminate its gesture once. The control decides whether Escape cancels. Editor adapters own transaction history.
