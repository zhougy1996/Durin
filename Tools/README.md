# Repository Tools

Use `.\DevTool.bat` on Windows or `./DevTool` on macOS and Linux for setup,
dependencies, worktrees, builds, tests, runtime, and scaffolding.
Use `.\DocTool.bat` or `./DocTool` for [documentation commands](../Documentation/Development/Tooling/DocTool.md),
including tasks, plans, and roadmaps. Both tools share `durin_cli` for
command definitions and argument parsing.

For offline crash diagnostics, run `python Tools/CrashTool --help`.
`DevTool run` only locates artifacts. See [Native crash analysis](../Documentation/Development/Build/BuildAndRun.md#native-crash-analysis).

Keep implementation-private data, third-party manifests, and focused tests
beside the owning implementation. Repository-level templates consumed by one
or more workflows live under `../Templates` and are selected through
`DurinDevTool/DevTool.json`. Engine build-time programs and helpers invoked
directly by CMake remain under `Engine`.
