# Design decisions

## D001 Adaptive storage for immutable string collections

Accepted on 2026-12-10 for the optional `AdaptiveImmutableTree` backend. It supports `PackedString` keys with `PackedString`, `UnitValue`, or `double` values. Small versions own their entries in one sorted, reference-counted byte block. Crossing the configured entry or byte limit builds a balanced AVL. A nonempty AVL stays promoted through deletion. Once empty, the next write selects the representation again.

A block avoids allocating one node per short entry. The tradeoff is copying the block on a write and rebuilding once on promotion. Keeping the AVL for a shrinking collection avoids repeated promotion near a limit. Callers can select the existing AVL backend or tune the compile-time policy if their write sizes or snapshot retention change.

Both representations use the caller's comparator. A lookup uses the original query type when the comparator accepts it in both directions. Taking a value view only changes how the result is returned. A strict insert, update or erase can construct its next version with a copy-constructible comparator. The caller retains the version while using a returned string view or score pointer.

Batch input views borrow caller storage for the duration of the call. The new version owns the bytes it retains. Equivalent map keys keep the first key and last assigned value, and equivalent set members occur once. Earlier versions keep their original contents.

[Adaptive tree](immutable_container/include/immutable_container/adaptive_immutable_tree.h) · [Container contract tests](immutable_container/tests/adaptive_immutable_tree_test.cpp)
