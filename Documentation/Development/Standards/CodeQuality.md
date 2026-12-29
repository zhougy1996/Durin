# Code Quality

Choose the simplest design that preserves the required behavior, safety, and
performance. Judge simplicity by how many facts a maintainer must keep in sync
to make a change. A few extra lines that make ownership obvious can save work
across every caller.

Apply these principles to the code being changed or reviewed, including tests
and tools. Keep unrelated cleanup separate. Follow the owning domain's
contracts and the [C++ coding standards](CodingStandards.md) where applicable.

## Start with the required behavior

Identify the caller, the outcome it needs, and the failures it can encounter.
Start with a direct implementation in the module that owns the behavior.
Introduce a separate mechanism when it solves a concrete problem in that flow.

- Keep a local transformation local. A new manager needs a responsibility such
  as coordinating shared resources across independent callers.
- Prefer a clear sequence of calls when every operation runs in the same order
  and has the same lifetime. Split phases when work must be deferred, shared,
  cancelled, or committed independently.
- Keep existing behavior that callers depend on. Before adding a compatibility
  path, identify the supported consumer, stored format, or migration it serves.
  Before removing one, check those obligations as well as in-tree call sites.

## Give each invariant an owner

Identify who establishes a guarantee, how it survives publication, and what
can invalidate it. Express it through construction, ownership, and lifetime
where practical. Keep the rule with the operation that can enforce it.

For example, if every consumer requires unique instance IDs, a collection can
check uniqueness when it takes ownership of the input. Restrict construction
and mutation so every published collection satisfies the rule. Consumers can
then use that guarantee without building their own sets of IDs.

A read-only view alone proves neither prior validation nor exclusive ownership.
An unchecked constructor or a writable alias can invalidate the argument.
Check all creation paths, including loading and direct API calls, before
removing a downstream check.

## Validate at boundaries

Validate input where it enters a domain that relies on a stronger guarantee.
Check again when the guarantee can expire or the consumer needs a different
property. Keep the cost and scope of each check proportional to that risk.

| Situation | What to check |
| --- | --- |
| Reading an asset or cache record | Validate sizes and ranges before allocation or indexing. Handle malformed data according to the format contract. |
| Passing an unchanged, validated snapshot between internal functions | Reuse the established content guarantees while the snapshot remains valid. |
| Executing a queued command | Resolve the target at execution if it can disappear or be replaced while queued. |
| Submitting work to a device | Check device-specific limits and handle backend failures even when the logical input is valid. |

For example, a render command may receive an immutable instance collection
and a component ID. The collection can retain its uniqueness guarantee across
the queue while the component is unregistered. Keep the lookup that handles
the missing component even if the repeated uniqueness scan goes away.

Preserve memory bounds, synchronization, thread affinity, and resource lifetime
guarantees. A successful check on one thread alone cannot prevent concurrent
mutation or keep a GPU resource alive until completion.

## Make failure semantics explicit

Choose a result that tells the caller what it can do next.

- For an expected absence, use the normal lookup convention of the owning API.
  Allow a missing value only where the caller can give it a meaning.
- For recoverable failures, preserve enough context for the layer that can
  retry, discard input, roll back, or report the problem. Intermediate layers
  may need to propagate the failure unchanged.
- For a programming error, identify the broken invariant and follow the
  [assertion rules](CodingStandards.md#assertions). A silent early return can
  hide a bug and leave partially updated state.
- When construction already guarantees success, return the value directly.
  Avoid a success flag that every valid call sets to true.

Keep required work and recoverable input checks active in every supported
configuration. Before removing a guard, check what happens to side effects,
cleanup, and the previously published state on failure.

Report a failure where the diagnostic can explain the affected operation.
Add context on the way up when it helps identify the cause. Avoid logging the
same failure at every layer.

## Keep one source of truth

Derive cheap facts from authoritative state. Store a separate fact only when
it has an independent meaning or a demonstrated cost justifies caching it.

- If readiness means exactly that a resource exists, derive it from the
  resource. If allocation precedes asynchronous initialization, represent
  completion explicitly.
- Use a single phase for mutually exclusive stages. Keep independent properties
  separate when they can change independently.
- Prefer construction and destruction for lifetime transitions owned by one
  object. Keep explicit retirement when work can outlive that object.
- For cached values, identify the source, the owner, and every event that can
  make the value stale. Keep invalidation close to those changes.

## Keep APIs and abstractions small

Expose the operations callers need. Keep intermediate steps private when
callers must always perform them together in a fixed order. Prefer one
operation that leaves the object in a usable state.

An interface with one implementation can still enforce a module boundary,
isolate a platform dependency, or control access to a resource. A forwarding
layer that preserves the same inputs, outputs, lifetime, and dependencies is
a candidate for removal. Check which responsibility would move to callers.

Share logic when the same rule must evolve consistently across consumers.
Similar-looking code in two independently changing domains can be clearer
as separate implementations. Avoid adding modes and callbacks solely to make
those implementations fit a common helper.

## Weigh complexity against its benefit

For an optimization that adds state, scheduling, or a second execution path,
identify the workload and the cost being reduced. Use representative evidence
to compare the benefit with the extra memory, synchronization, invalidation,
and maintenance required. Prefer eliminating redundant work before adding a
cache or parallelizing it.

Apply the same judgment to diagnostics and instrumentation. Collect information
that supports a concrete debugging or measurement decision. Keep temporary
investigation machinery out of permanent production interfaces.

## Test observable behavior

Apply these admission rules only to tests and support code kept in the repository.
Temporary checks during development are unrestricted by these rules.

1. Check existing coverage first. Prefer reusing, updating, or merging tests.
2. Add a test only for a distinct uncovered behavior introduced by a feature,
   exposed by a bug, or missing from existing coverage. Pure refactoring
   normally needs no new tests.
3. Verify observable outcomes, including what remains true after failure.
   Avoid assertions about private state, call order, or implementation structure.
4. Test each guarantee at the lowest practical boundary that owns it. Combine
   similar cases and reserve higher layers for distinct integration risks.
5. Reuse targets and fixtures. Require a concrete need for new targets, shared
   infrastructure, production test hooks, or privileged access.
6. Remove obsolete, redundant, or implementation-bound checks as behavior and
   implementations evolve. Preserve coverage for every surviving guarantee.

Apply the implementation replacement test. If a different implementation meets
every supported caller requirement, including format, lifetime, concurrency
and explicit performance guarantees, the public contract tests should pass
unchanged. Check that the tests would still exercise the intended failure or
race after the replacement. Inputs derived from a private hash or growth rule
can silently lose coverage.

Keep checks of private call order, helper counts or storage layout with the
algorithm they exercise. Replace or retire those tests with the algorithm.
Prefer an existing public operation or a narrow internal test fixture over
exposing mutable production state.

## Review the diff

Use these questions when a change introduces or removes a mechanism. No
separate review report or numerical complexity target is required.

- What current caller or requirement needs this abstraction or compatibility path?
- Which fact does this field own, and can existing state already answer it?
- What reachable input or transition can break this guarantee? Who checks it?
- Who acts on a failure, and what state remains visible afterward?
- If a check disappears, what still protects alternate entry points and delayed use?
- Which observable behavior would the tests catch if it regressed?
