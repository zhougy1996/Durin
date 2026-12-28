# Gameplay Tags Foundation Plan

Summary: Add a native GameplayTags module with a validated tag dictionary, hierarchical containers, composable queries and deterministic value serialization.

Last reviewed: 2026-12-27

Status: Archived
Completed: 2026-12-27

## Current Status

All five stages passed. The [native gameplay tags contract](../../../Runtime/Gameplay/GameplayTags.md)
covers declaration, membership, query compilation and persistence.
Actor markers, Asset Registry metadata and existing gameplay roles are unchanged.

Verification uses macOS arm64, MacOS-arm64-Debug-DurinEditor and
`./DevTool test GameplayTagsTests`. Reports are in `Build/Tags<N>.xml`.
The Editor root enables the module for native development. Game projects
select it through module dependencies. The standalone tests follow target
availability. Name matching ignores ASCII case. Numeric suffixes follow
FName identity, so Fire_0 and Fire_01 remain distinct. Unknown or invalid
tags do not match even themselves. The tables below define the remaining
oracles independently of the implementation.

Stage 0 (5349cc8c9 plus this change): Both grammar tests passed. Names allow 255 bytes and 32 segments.
Native batches and dictionaries allow 4096 distinct declarations. Queries
allow 32 levels and 4096 total nodes plus operands. Collection limits are
tested as each corresponding API becomes available.

Stage 1 (5cea1df39 plus this change): All six cases passed, including 4096 declarations, rollback,
owned source spelling, numeric suffix identity, concurrent readers and
unknown-name pool stability. Immutable tags retain parent nodes directly.

Stage 2 (27956b579 plus this change): Eight cases passed. All 64 explicit subsets of a six-name hierarchy
were compared with a segment oracle before and after successive removals.
Insertion order, copy, reset, exact match and leaf promotion passed.

Stage 3 (0cb7716a7 plus this change): Twelve cases passed. A typed variant excludes mixed operands.
The private instruction sequence matched a counting oracle across 144
nested cases. Depth 32 and 4096 items passed, and one beyond each failed.
Queries require the same finalized dictionary as the facts.

Stage 4 (a8bebdcd7 plus this change): All 16 GameplayTagsTests cases passed, including
archive rebinding, canonical bytes, truncation, invalid operators, depth,
duplicates and failed-load preservation. This is the only direct consumer.
Mach-O inspection showed only Core among Durin libraries linked by GameplayTags.
The MacOS-arm64-Debug-DurinGame builds of DurinGame and SandboxGameReceipt
passed with ./DevTool build --preset MacOS-arm64-Debug-DurinGame. The final
receipt lists GameplayTags in build inputs only, absent from all 29 modules,
24 products and two prerequisites. No package launch was required.

## Goal

A native gameplay consumer can declare a vocabulary once, look up a name
without creating a tag, and repeatedly evaluate rules over explicit facts.
For example, allow an action when any `Equipment.Key` is held and no
`State.Disabled` is present. A brass key qualifies. Adding a stunned state
blocks the action. Removing it restores access without rebuilding the rule.
Demonstrate this in a native test without a World, editor or asset loader.

## UE 5.8.4 source comparison

Checked `Engine/Build/Build.version`. Paths below are relative to
`Engine/Source/Runtime/GameplayTags/`. Follow observable behavior, with
Durin-specific choices for ownership, dependencies and storage.

| UE reference | Decision for Durin |
| --- | --- |
| `GameplayTags.Build.cs`, `Private/NativeGameplayTags.cpp`, `Private/GameplayTagsManager.cpp` — `ConstructGameplayTagTree`, `AddTagTableRow`, `DoneAddingNativeTags`, `RequestGameplayTag` | Collect source-labelled native declarations explicitly, derive ancestors and finalize before use. Keep settings, asset discovery, static module constructors and unload callbacks outside the foundation. |
| `Classes/GameplayTagContainer.h`, `Private/GameplayTagContainer.cpp` — `MatchesTag`, `HasTagExact`, `FillParentTags`, `AddLeafTag`, `RemoveTag` | Distinguish exact explicit membership from parent matches. Derive parent coverage from surviving explicit entries. |
| `FGameplayTagQuery::Build`, `Matches`, `FQueryEvaluator` in `Private/GameplayTagContainer.cpp` | Build once, evaluate read-only. Support hierarchical Any/All/No tag leaves, exact Any/All leaves and Any/All/No groups. Express exact exclusion by negating an exact Any leaf. |
| `Private/Tests/GameplayTagTests.cpp` and `GameplayTagQueryTests.cpp` | Use the empty-expression truth table and directional matching as regression oracles. Add Durin tests for isolated dictionaries, malformed input and stable bytes. |

## Selected boundaries

- Put `GameplayTags` under `Engine/Source/Runtime/` as a shared module
  depending only on Core. Follow [module registration](../../../Development/Build/BuildSystem.md)
  and the existing PhysicsCore pattern. Consumers link downward. No dependency
  from Core to gameplay, or from GameplayTags to Engine, Sandbox or Mona.
- An explicit `FGameplayTagsManager` builder collects names and returns an
  immutable dictionary. The caller owns its lifetime. Use one dictionary
  per evaluation context. Independent tests and simultaneous sessions must
  not mutate process-wide gameplay state. Keep owned copies of declarations,
  never pointers into a contributing module. No automatic startup hooks.
- `FGameplayTag` represents a validated full name. Use Durin `FName`
  equality, including its numeric suffix rules. Use canonical dictionary
  spelling for diagnostics and persistence. Internal node indices are local
  accelerators only. Reject unknown operands at construction or resolution,
  including names from a different vocabulary. Never compare local indices
  across dictionaries. Do not retain dangling node pointers.
- Keep project vocabulary out of Engine. No new Pawn, Character, PlayerState
  or GameState fields. No Actor marker conversion, asset metadata migration,
  DHT changes, editor picker, import, Cook, rendering or network protocol work.
  Reflection, configuration sources, redirects, live reload, replicated IDs,
  counted grants and ability ownership need separate consumers and tests.

## Required behavior

| Input or operation | Result |
| --- | --- |
| Declare `Damage.Fire.Burn` | `Damage` and `Damage.Fire` become resolvable ancestors. A later explicit parent declaration is legal. |
| Held `Damage.Fire.Burn`, requested `Damage.Fire` | Hierarchical match succeeds. Exact match fails unless the parent was explicitly added. |
| Held `Damage.Fire`, requested `Damage.Fire.Burn` or `Damage.Fir` | Both fail. Match whole segments in the child-to-parent direction. |
| Ordinary add of a parent and child | Keep both explicit. Removing either leaves the other intact. |
| Leaf add | An existing exact tag succeeds unchanged. Reject adding an ancestor of a held descendant. Adding a descendant removes only its explicit ancestors. |
| Two children share an ancestor | Removing one retains coverage. Removing the last drops implied coverage unless the ancestor is explicit. |
| No query root | False for every container. |
| Empty operand list on a constructed leaf or group | Any is false. All and No are true. A malformed operand must never be discarded to produce an empty list. |

## Implementation Stages

### Stage 0: Freeze the vocabulary and module boundary

- [x] Recheck Engine and Sandbox in `Durin.dworkspace` for existing tag
  semantics and module consumers. Record exact module, native test registration
  and ownership changes. Add an ordinary `GameplayTagsTests` target with a
  minimal external consumer of the exported headers.
- [x] Specify the initial native grammar as nonempty dot-separated ASCII
  letters, digits or underscores. Reject empty segments, whitespace, embedded
  NUL, reserved `None` segments and over-limit names before interning. Pin
  practical limits for name bytes, depth, declarations and query size against
  Core constraints. Test name limits here and collection/query limits with
  their owning stages.
- [x] Record expected results for case variants, numeric suffixes, implicit
  parents, invalid handles and empty rules. Keep this table independent of
  the production implementation.

Exit when the standalone target builds on macOS arm64 without Engine startup
and the accepted inputs and failure policy are executable tests.

### Stage 1: Register native tags and resolve immutable names

Depends on Stage 0.

- [x] Implement native batches with source names and actionable errors.
  Coalesce identical declarations. Reject conflicting case spellings of the
  same path or shared ancestor with both sources identified. A rejected batch
  must leave prior declarations unchanged.
- [x] Finalize the tree in deterministic lexical order. Resolve parents,
  optional lookup and required lookup with diagnostics. A default tag is
  invalid and never matches. Reject late mutation. Failed lookups cannot
  grow the dictionary or intern arbitrary input.
- [x] Test shuffled registration, common prefixes, multiple contributors,
  isolated dictionaries, caller storage release and concurrent read-only
  lookup. Verify exact equality and hashing agree across registration orders.

Exit when equivalent inputs produce the same canonical names and hierarchy,
and independent dictionaries cannot accidentally alias by node number.

### Stage 2: Implement explicit containers and parent matching

Depends on Stage 1.

- [x] Implement `FGameplayTagContainer` with unique explicit entries.
  Provide ordinary and leaf add, remove, reset, enumeration, equality,
  HasTag/Any/All and exact variants. Keep derived parents out of explicit
  counts, equality, iteration and serialization.
- [x] Validate each mutation against a simple segment-based reference
  matcher, including sibling removal, duplicate add, parent promotion,
  copying, invalid input and reset. Test order-independent equality and
  hashing. Start with straightforward parent rebuilding on mutation.

Exit when every row in the membership table passes and repeated reads need
no name splitting or dictionary changes.

### Stage 3: Compile and evaluate gameplay rules

Depends on Stage 2.

- [x] Build `FGameplayTagQuery` from typed tag leaves and expression groups.
  Reject mixed operands, unresolved tags, excessive depth and oversized
  expressions before publishing a query. Keep the compiled form private.
- [x] Evaluate without allocating per match or changing input. Compare
  nested and short-circuited results with a small reference evaluator.
  Include exact versus hierarchical exclusions, empty roots and groups,
  repeated operands and invalid branches hidden behind a true alternative.
- [x] Run the key-and-disabled example against changing containers. Show
  that a second consumer can reuse the same query with independent facts.

Exit when all truth-table and nested-expression tests pass, including
equivalence between optimized and reference evaluation.

### Stage 4: Persist logical values and qualify consumers

Depends on Stage 3.

- [x] Follow [persistent value serialization](../../../Runtime/ObjectSystem/Serialization.md#persistent-value-serialization).
  Use a bounded, versioned bidirectional `FArchive` contract with an explicit
  dictionary context. Store canonical tag names, sorted explicit container
  entries and logical query expressions in authored operand order. Omit
  cached parents, process IDs, hash values and compiled query instructions.
- [x] Resolve into temporary values and publish only on success. Test
  round trips across independent registration orders, identical bytes across
  insertion orders, truncation, duplicates, unknown tags, invalid operators,
  unsupported versions and excessive counts. Never weaken a rule by dropping
  an unknown tag. Distinguish an empty query from an empty expression.
- [x] Run the full standalone suite and affected consumer targets on the
  final revision. Check the module graph and packaged runtime dependencies
  for unintended additions. Record revision, preset, commands and outcomes.
  Keep raw reports under ignored `Build/`.
- [x] Document the implemented contract in Runtime/Gameplay, validate the
  plan and close it only after the standalone example and archive checks pass.
