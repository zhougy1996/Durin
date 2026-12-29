# AGENTS.md

Repository entrypoint for agents. Read task-relevant guidance once; reread only
when it changes or needed context is unavailable.

## Engineering Priorities

- Durin is in active development. Prioritize a coherent architecture over a
  small diff. Before choosing an approach, identify which module should own
  the behavior and which way dependencies should flow.
- If a local fix would duplicate a rule or cross a module boundary in the
  wrong direction, fix the underlying design and migrate affected callers.
  Honor required compatibility and keep unrelated refactors separate.
- As soon as an obstacle threatens the design, scope, or validation, list it
  in a progress update with the evidence, impact, and recommended next step.
  Flag any decision needed before adopting a workaround. Continue work that
  does not depend on that decision.

## Task Routing

- Start from the task and affected code. If guidance is unknown, search matching
  rows in `Documentation/README.md` or run `.\DocTool.bat find "<task terms>" --limit 5`
  with the host DocTool launcher. Do not print the full routing table.
- If module ownership is unclear, search matching rows in
  `Documentation/Workspace/CodeModules.md` and search only those source roots.
- For reference documents, locate headings or symbols before reading the needed
  sections. Keep reads bounded; do not concatenate long documents. If output is
  truncated, narrow the query or range instead of repeating the full read.
  Read applicable `AGENTS.md` files and required agent workflows in full; follow
  contract dependencies when the selected section does not resolve the task.
- When changing a shared API, search its symbols across the source and test
  roots of every project declared in `Durin.dworkspace`; migrate all consumers.
  Validate the owning module and affected consumer targets across those projects.
- For code changes and reviews, apply the relevant
  [code quality principles](Documentation/Development/Standards/CodeQuality.md).
  Before handoff, [review the diff](Documentation/Development/Standards/CodeQuality.md#review-the-diff)
  for unnecessary complexity and duplicated guarantees.

## Validation Strategy

- Protect required behavior with minimal maintenance cost. Existing tests can
  fully validate a change. Use temporary tests freely during development.
  Apply the [test admission rules](Documentation/Development/Standards/CodeQuality.md#test-observable-behavior)
  only to tests and support code retained in the repository.
- Choose the smallest target set covering the changed behavior and consumers.
  Combine compatible targets per preset in one `build A B` or `test ATests BTests`
  invocation. Tests build their dependencies. Build only uncovered artifacts
  separately. Let Ninja and CTest schedule parallel work under one checkout lock.
- Keep case filters and isolation scoped to one target. Split runs when preset,
  environment, or explicit gates require different execution conditions.
- Require an `all` build for explicit acceptance gates or when broad ABI,
  foundational-header, or build-graph changes prevent reliable bounded coverage.
  Apply the same scope rule to `test all` independently. A build of `all` excludes
  native tests.
  Explain the uncovered risk before expanding build or test scope; reuse passing
  results when relevant inputs and environment are unchanged. Follow the
  [build](Documentation/Agents/BuildAndRun.md) and
  [test](Documentation/Agents/Testing.md) workflows for selection.

## Repository Rules

- Use `.\DevTool.bat` for development and `.\DocTool.bat` for documentation on
  Windows. On macOS/Linux use `./DevTool` and `./DocTool` respectively.
  Translate documented commands to the host launcher.
- Each checkout has one source/build writer; use separate worktrees for concurrency.
- Run Git operations with the checkout's absolute path supplied command-locally,
  for example `git -c safe.directory=<absolute-checkout-path> status`; do not
  modify the user's global `safe.directory` configuration.
- Configure, build, run, or recovery: read `Documentation/Agents/BuildAndRun.md` first.
- C++ header dependencies: follow the
  [include contract](Documentation/Development/Standards/CodingStandards.md#includes);
  do not rely on PCH or repeat the standard-library headers supplied by `CoreStd.h`.
- Native-test selection or execution: read `Documentation/Agents/Testing.md` first.
- Documentation maintenance: read `Documentation/Agents/Documentation.md` first.
- Do not start another build while an earlier CMake, Ninja, compiler, or linker
  process tree may still be running.

## Agent Handoff

- In each final response about code, suggest one concrete next step when it would help the user.
- Include a concrete code simplification suggestion in the handoff when one is worth pursuing.
- After successful validation, stage and commit the task's changes unless the
  user explicitly requests an uncommitted handoff or the commit cannot be
  isolated from existing changes; request elevated permission if Git metadata
  writes are blocked.
- Use `<type>(<scope>): <imperative summary>` with a short lowercase scope and
  no trailing period; describe the outcome, and add a body only for non-obvious
  motivation, tradeoffs, or incomplete/non-standard validation.
- For active-plan work, update required status/checklists in the same commit and
  add exact `Plan` and `Stage` provenance using `git commit --trailer`; use
  `Documentation/Plans/<Plan>.md` and `Stage <N>: <stage title>` as their values
  and do not invent provenance.
