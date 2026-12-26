# Native Gameplay Tags

Summary: Declare a gameplay vocabulary, match explicit facts and persist gameplay rules using a caller-owned dictionary.

Modules: GameplayTags

Last reviewed: 2026-12-27

## Ownership

Declare a dependency on `GameplayTags` in the consuming module's
`.dmodule`. The shared module depends on Core. The Editor configuration
enables it for native development. Game builds include it when selected by
their module graph. There is no World startup hook or process-wide gameplay
registry. Actor markers and Asset Registry metadata keep their own semantics.

Collect native declarations on one thread. The builder copies source labels
and spelling. A batch either succeeds in full or leaves earlier declarations
intact. Finalization is idempotent and closes registration. Share copies of
the finalized dictionary among readers, containers and queries. Individual
tags retain their ancestors. A text view borrows the canonical node's storage.

## Native example

This rule admits any key unless the actor has a disabled state. The caller
can compile the query once and change the facts independently.

```cpp
#include "GameplayTagQuery.h"

namespace Durin
{
    auto CanUseKey() -> std::expected<bool, std::string>
    {
        FGameplayTagsManager Builder;
        const std::string_view Names[] = {"Equipment.Key.Brass", "State.Disabled.Stunned"};
        if (auto Result = Builder.RegisterNativeTags("Inventory", Names); !Result)
            return std::unexpected(Result.error());

        auto Dictionary = Builder.Finalize();
        using Expr = FGameplayTagQueryExpression;
        using Op = EGameplayTagQueryOp;
        auto Rule = FGameplayTagQuery::Build(Dictionary, {Op::All, Expr::FChildren{
            {Op::Any, Expr::FTags{Dictionary.Find("Equipment.Key")}},
            {Op::None, Expr::FTags{Dictionary.Find("State.Disabled")}}}});
        if (!Rule) return std::unexpected(Rule.error());

        FGameplayTagContainer Facts(Dictionary);
        Facts.AddTag(Dictionary.Find("Equipment.Key.Brass"));
        return Rule->Matches(Facts);
    }
}
```

## Identity and membership

- Names have 1–32 dot-separated segments using ASCII letters, digits and
  underscores, with at most 255 bytes total. A segment equal to `None` in
  any case is reserved. Source labels contain 1–255 bytes. A batch accepts
  at most 4096 entries and a builder accepts 4096 distinct explicit names.
- Ancestors are implicit. Identical declarations coalesce. Conflicting case
  spellings, including shared ancestors, fail with both contributors named.
  Lookup folds ASCII case without interning misses. `Find` returns an invalid
  tag on a miss. `Require` returns a diagnostic. Equality and hashing use
  full FName identity, including numeric suffixes. Invalid tags never match.
- `AddTag` reports insertion. `AddLeafTag` also succeeds for an existing
  explicit tag, rejects an implied parent and removes explicit ancestors
  of a new leaf. Removing an explicit tag rebuilds implied ancestry.
  `GetExplicitTags` exposes an unordered read-only set. Parent coverage
  does not affect equality or the in-process hash.
- `Damage.Fire` matches `Damage` in that direction only. Pass
  `EGameplayTagMatch::Exact` to restrict HasTag, HasAny or HasAll to explicit
  entries. Empty requests satisfy All and fail Any.

## Query execution

Build a typed tree of tag lists or child expressions. Any, All and None work
on either kind. Exact matching applies to Any and All leaves. For exact
exclusion use a None group containing an exact Any leaf. An empty query
has no root and always fails. Empty All and None expressions succeed.
Depth starts at one and cannot exceed 32. The sum of nodes and tag operands
cannot exceed 4096. All branches are validated, including those skipped
during evaluation.

Construction resolves operands by name into the supplied dictionary. Unknown
tags fail construction. Matching reads compiled instructions and cached
membership without allocation. Facts must share the query's finalized
dictionary, including for negative tests. Reload the query against a new
dictionary to rebind it. Concurrent readers require immutable facts.

## Persistent values

Call `Value.Serialize(Archive, Dictionary)` on a tag, container or query.
Follow the [archive contract](../ObjectSystem/Serialization.md#persistent-value-serialization).
The enclosing record supplies the value type and checks its own extent.
Version 1 starts each value with a version byte. Tags and queries include
a presence flag. Names use bounded canonical strings. Containers carry a
32-bit count and strictly increasing explicit spellings. Queries use preorder
expressions with an operator, match mode, leaf flag, 32-bit operand count
and the corresponding names or children in authored order.

Loading resolves canonical names and validates limits before replacing the
destination. Unknown or noncanonical spellings, invalid operations and
duplicate container entries fail the archive. Discard failed output.
No name pool index, parent cache, dictionary pointer or jump offset is saved.
