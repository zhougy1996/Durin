# macOS Native Crash Symbolication Plan

Summary: Connect Durin crash contexts to Apple incident reports and recover source stacks from archived symbols.

Last reviewed: 2026-12-27

Status: Active
Completed:

## Current Status

At `6ed01528e` with the disabled Debug probe, main PID 67725 reported
EXC_CRASH in dyld instead of the protected write. Worker 67750 retained
EXC_BAD_ACCESS at the write. Abort 67763 reported SIGABRT. Restore default
delivery and retry synchronous memory faults at the original PC. Use
thread-directed redelivery for software signals. Apple redacted external
volume paths, so cache LC_UUID at installation and require matching slice
identity for redacted paths. The protected page raised SIGBUS on arm64.

Stage 0 passed on the same base with the capture changes. Debug
MacOSProcessCrashHandlerTests passed. Direct isolated disabled probes
(PIDs 68651, 68662, 68673, 68684, 15 s deadline) produced markers, contexts
and same-UUID IPS files. Independent dsymutil and atos resolved both
EXC_BAD_ACCESS top frames to MacOSProcessCrashHandlerTests.cpp:57 on the
main queue and DurinFaultWorker respectively. Abort resolved to line 68
and terminate to the handler. Receipts in `Build/CrashProbe`.

Stage 1 on `07098c91d` with the backend split passed 13 portable
crash diagnostics tests, including CDB regression and a POSIX context
without a dump. Stage 2 on `33a276c9c` plus incident changes passed 22
portable tests and matched all four retained Stage 0 PIDs using the
standalone CLI.

Stage 3 on `5b3f07e8f` plus build/export changes passed Debug
SandboxGameReceipt, ExportComponent, DurinLauncher and GameExportContractTests.
Rebuilding the Game receipt after changing GameExport aligned Cook fingerprints.
DebugDelivery under `Build/CrashProbe` contains 20 UUID/arm64-verified private
bundles for 22 images. External Tracy and Vulkan were absent as expected.
Neither the delivery nor its zip contains dSYMs. Optimized probe PIDs 72469
and 72514 retained source lines.

Stage 4 on `fb086ed87` with the analyzer passed replay of all four Stage 0
reports against their original renamed dSYM. Both memory faults resolved
to line 57. A deliberate Debug bundle mismatch on Release PID 72514
returned status 1, zero source lines and preserved offsets. The matching
archive returned six source frames.

Stage 5 on `19b02ed45` with DevTool recovery passed 122 portable
diagnostics and GameExport tests, including both recovery commands.
[macOS analysis](../Development/Build/MacOSCrashAnalysis.md) owns usage.


Stage 6 macOS gates passed on `3b39cb903` plus the final qualification,
archive entry point and arm64 caller changes. On macOS arm64, Debug and
Release MacOSProcessCrashHandlerTests passed. The opt-in driver recovered
all 14 main/worker protected and unmapped, library, abort and terminate
incidents. Same-name reports stopped appearing during repeated trials,
so each case uses a named executable copy with unchanged UUID. No system
policy was changed. The build entry point now lives in Engine/Scripts/Build.

The two Editor launches, two source Game launches and two relocated Sandbox
exports passed in startup waits. Release main tail-branches into Launch
(confirmed by otool), so require Main.cpp when present and always in Debug.
For line-zero arm64 return PCs, atos on the preceding call within the same
function recovered MacOSPlatformProcess.cpp:209. Both configurations also
resolved ApplicationRunner.cpp:191. Both final zip files exclude dSYMs.
Each export matched all 20 owned images, with Tracy and Vulkan unbundled.
Raw results: `Build/CrashProbe/{Debug,Release}-final-{products,probes}.log`
and the linked CrashQualification directories. Portable diagnostics and
GameExport suites passed 124 tests. The remaining gate is real Windows CDB
execution with a matching minidump and PDB on Windows.

## Goal

A developer can analyze a copied crash from Debug or Release Editor and Game,
including exported Game, without the original checkout or a symbol server.
Launch owns capture, build and export own symbol preservation, CrashTool owns
offline analysis, and DevTool points to it. Keep the Windows CDB interface.
Exclude remote collection, system policy changes and production crash switches.

## Implementation Stages

Follow the [build](../Agents/BuildAndRun.md) and [test](../Agents/Testing.md)
workflows. Each stage consumes the preceding evidence. Preserve raw receipts
under Build and record the revision, configuration and limitations here.

### Stage 0: Verify native fault fidelity

- [x] In isolated test processes exercise main and worker invalid memory
  accesses through the real handler. Check bounded termination, context,
  marker, matching incident, thread and original instruction against source.
- [x] If redelivery obscures the fault, correct capture and repeat both probes
  before accepting system stacks. Characterize abort separately.

### Stage 1: Separate offline analysis backends

- [x] Dispatch by artifact, preserve context-only and Windows CDB behavior,
  and test shared output and missing inputs without platform tools.

### Stage 2: Correlate Apple incident reports

- [x] Parse modern IPS metadata and payload, validate thread and image
  references, match PID, normalized executable and UTC capture window.
  Reject conflicting identities and ambiguous matches. Support explicit
  reports, retained copies and bounded retry without modifying originals.
- [x] Cover malformed, delayed, absent and consecutive incidents with fixtures.

### Stage 3: Preserve build and export symbols

- [x] Keep Release optimization with debug information. Generate dSYMs while
  object files exist, verify each owned Mach-O UUID and architecture, and
  archive independently of rebuilt outputs. Avoid unchanged Debug work.
- [x] Verify final export identities, preserve a separate manifest with
  symbols and exclude private symbols from the distributed Game.

### Stage 4: Symbolicate and report threads

- [x] Group addresses by image, use matching DWARF and ASLR load bases with
  atos, emit text and JSON with thread, module, function and available lines.
  Keep raw offsets with diagnostics for missing tools or mismatched symbols.
- [x] Prove source recovery on the Stage 0 reports and reject incorrect dSYMs.

### Stage 5: Integrate developer workflows

- [x] Point DevTool at explicit offline analysis, document copied crash and
  symbol archive workflows, and verify Windows recovery behavior.

### Stage 6: Qualify native crashes and regression coverage

- [x] Automate opt-in isolated fault, abort, terminate and dynamic module
  probes with deadlines. Verify Debug and optimized source recovery.
- [x] Exercise Editor and Game in both configurations and relocated exported
  Game with independent symbols. Run portable regression tests.
- [ ] Check Windows CDB with a matching native dump and PDB on a Windows host.
