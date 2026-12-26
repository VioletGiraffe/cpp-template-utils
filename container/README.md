# Container utilities

Algorithms, adapters, and containers for STL-compatible code.

## Facilities

| Header | Facility |
|---|---|
| `algorithms.hpp` | `ContainerAlgorithms::erase_if()` applies the remove/erase idiom to sequence containers. |
| `chunked_deque.hpp` | `chunked_deque` holds elements in fixed-size blocks, each with an occupancy bitmask, so an erasure anywhere in the sequence clears a bit instead of relocating anything. Push and pop at both ends and insertion anywhere; references survive everything but an insertion between two adjacent slots of one block, which relocates some of its elements: into its nearest free slot, or into a new block. Pushes, pops and erasures leave the iterators to other elements valid. `operator[]` and `nth()`, which returns an iterator, compute the position while there are no gaps between the elements, and are linear in the block count otherwise. `for_each()` visits every element faster than iterators do. `reserve()` pre-allocates blocks and keeps them across a drain. Measurements: [performance.md](performance.md). |
| `flat_map.hpp` | Vector-backed sorted `flat_map` and `flat_set` with heterogeneous lookup, forward and reverse random-access iteration, ordinary insertion/erasure, sorted-range merging, batched unsorted insertion, and whole-vector handover in and out. |
| `static_flat_map.hpp` | `static_flat_map` and `static_flat_set`: read-only maps and sets built at compile time, with the lookups and iterators of the flat containers. |
| `iterator_helpers.hpp` | `const_forward_iterator_wrapper` retains both an iterator and its parent container, so `endReached()` needs no second iterator. `isBound()` reports whether a container was supplied, not whether the iterator is still valid. Factories provide wrapped `cbegin`/`cend`. |
| `multi_index.hpp` | `MultiIndexSet` owns values uniquely by one member and maintains a non-unique secondary-member index with exact and range lookup. |
| `multimap_helpers.hpp` | `multimap_value_iterator` adapts a multimap iterator to expose only its mapped value while retaining access to the native iterator. |
| `ordered_containers.hpp` | `ordered_container` adds explicit sorting and lower-bound lookup to sequence containers. |
| `set_operations.hpp` | Common-prefix, deduplication, difference, three-way diff, and order-insensitive equality algorithms. |
| `std_container_helpers.hpp` | Begin/end pair macros, transparent `std::set`, and helpers selecting `push_back`/`insert` or member/linear lookup according to container capabilities. |
| `tracking_allocator.hpp` | Standard allocator wrapper that reports the bytes currently allocated through that allocator instance. |

## Flat associative containers

`flat_map` stores keys and mapped values in separate vectors and exposes pair-like proxy iterators with `first`/`second` and `key()`/`value()` access. Map dereference returns its proxy by value: `auto entry` and `const auto& entry` work in range loops, but `auto& entry` does not. A `reference` converts to a `const_reference`, and an entry to a `std::pair` when its key and value can be copied. Keys remain immutable, so read-only standard algorithms and construction of ordinary pair containers, `std::map` included, work while algorithms that reorder entries are intentionally ill-formed. The `std::ranges` algorithms accept move-only keys and values too, unless they copy or move entries. The callables of these algorithms should take `const auto&` or `auto&&`: a `const_reference` parameter is rejected for any `flat_map`, because the algorithms require callables that also accept a `std::pair`. `erase_if(container, predicate)` compacts in one pass, so the predicate must not keep references to entries it has already seen; it is a container operation because that same immutability rules out the remove/erase idiom.

Lookups with a standard comparator (`std::less`, `std::greater`, and their `std::ranges` forms) pick their search by the types of the key and the argument. Numbers, enumerations and pointers are searched without a jump on the comparison. For class keys, such as strings, a search for one key may compare with `<=>` in place of the comparator, when the key and the argument support it with a strong or weak ordering: `<=>` must then give the same order as the comparator, which a debug build asserts. If the key and the argument are both expected to compare quickly, that search has no jump on the result either. That is a guess from the type: a class of up to two pointers in size that is not a range, and is copied trivially, compares with `nullptr` and converts to `bool` as smart pointers do, or is a `std::pair` or `std::tuple` of such types. For a class it misjudges, such as `std::type_index`, which compares names, the search is slower than the comparator in large containers. Measurements: [performance.md](performance.md).

`find_value()` of a map returns a pointer to the value, or null when there is no such key. `flat_map` does not have it for `bool` values, which `std::vector<bool>` stores without an address.

`keys()` returns the backing key vector as a const reference, and `flat_map::values()` the mapped vector, indexed in lockstep with it and with iteration. Both are const: a write through a mutable handle would break the sort order, or desynchronize the map's two vectors.

Whole vectors also move in and out without an element-by-element pass. `std::move(container).extract()` empties the container and returns its storage with capacity intact: a `containers` aggregate of `keys` and `values` for the map, the key vector itself for the set. `replace()` and the vector constructors take storage back. The `sorted_unique` overloads adopt it untouched and assert the caller's ordering and uniqueness; the untagged ones sort and deduplicate in place. `replace()` keeps the container's comparator, which assigning a whole new container would replace.

`merge()` folds another container of the same type in, moving its entries across in one pass and leaving it empty. Existing entries win the collisions, as they do when a batch ends, and unlike `std::map::merge` the colliding entries are dropped rather than left behind in the source.

Both flat containers support ordinary insertion, merging a sorted range, inserting a range in any order, `append_sorted_unique()`, and batched unsorted appends. Between `begin_batch()` and `end_batch()`, ordered operations and iteration are invalid. Finalization sorts only the appended tail and merges it with the existing prefix. A tail or sorted range starting past the last existing key skips the merge entirely, so growing a container by repeated appends never rebuilds it. Existing entries win conflicts with a batch, and the first batch entry wins duplicates within that batch. `insert(first, last)` and the initializer-list `insert()` sort and merge a range under those same rules. `insert_sorted()` is the cheaper path when the range is known to be ordered. `abort_batch()` instead discards the appended tail and restores the state from before `begin_batch()`; `clear()` ends an open batch by discarding the container. Insertions and merges keep the capacity reserved so far, except `merge()` and `insert_sorted()` into an empty container, which take over the storage of the new entries.

Iterators and references are invalidated by more operations than those of `std::map` and `std::set`:

- **References** to keys and values, and `flat_set` iterators, are those of `std::vector`: an insertion or erasure invalidates those at and after its position. An insertion that reallocates invalidates all of them. So may a merge, a range or a batch that puts entries between existing ones, even within the reserved capacity.
- **`flat_map` iterators** hold a pointer to the map and an index. After an insertion or erasure at or before its position, an iterator silently refers to another entry. Moving or swapping maps leaves an iterator with the map object it came from.
- **`map[a] = map[b]`** is unsafe when `a` may be new: `map[b]` is evaluated first, and inserting `a` can invalidate its result. The same holds for any reference into the map assigned to `map[a]`; `insert_or_assign(a, map.at(b))` is safe.

An operation that throws leaves the container unchanged, or empty if existing entries had already moved. Keys and values never get out of step.

- **Keys or values whose move can throw:** a failed insertion or merge may clear the container although no existing entry has moved yet, even when only an allocation failed. Telling the two apart would mean copying every entry when the storage grows.
- **During a batch:** it stays open while the entries from before `begin_batch()` are intact, so `abort_batch()` can still restore them. If the container was cleared, the batch is closed; `batch_open()` tells the two apart.
- **`merge()`:** the source is empty after a throw, also when the destination is unchanged.
- **`insert_or_assign()` on an existing key:** if assigning the mapped value throws, that value is left as its own assignment operator leaves it.
- **A value moved from another entry of the same map** (`map.try_emplace(key, std::move(map[other]))`) can be lost when the insertion fails: only if it appends to a full map, and the value type can be copied but its move can throw.

A moved-from container is empty and has no open batch. Its comparator has been moved too: if that leaves the comparator unusable, as with `std::function`, assign a new container before using it again.

`bool` keys are rejected at compile time, because `std::vector<bool>` has no `bool` objects to refer to. `bool` values work through the same proxy references as in `std::vector<bool>`: `auto value = entry.value()` can write to the map, `auto& value` does not compile.

Two keys are the same when the comparator orders neither before the other; a key's own `operator==` is never used to find or deduplicate. As in `std::map`, NaN is not a valid key or argument: it ties with every number, so erasing it would erase them all.

An argument of another type than the key is handled by these rules:

- **The comparator has no `is_transparent`:** the argument is converted to the key type once, implicitly, and the converted key is used. A comparator that accepts other types itself needs the tag.
- **Transparent comparator, lookup:** the argument is compared as it is. With the default `std::less<>`, `std::greater<>` and their `std::ranges` counterparts, signed and unsigned integers are compared by value. One query can match several keys; `equal_range()`, `count()` and `erase()` cover all of them.
- **Transparent comparator, insertion:** a number is converted first when the key is a number. Any other argument is searched for as it is and converted only when inserted, so the converted key must belong at the same place.
- **Braces** construct a key: `contains({ 1, 2 })` works for a key with two fields. With `std::string` keys, `contains({ "a", "b" })` takes the literals as the begin and end of one string, which is undefined behavior, as in `std::set`.

Comparing two containers ignores `Compare`: `operator==` and `operator<=>` use the stored elements' own `==` and `<=>`, falling back to `<`, as `std::map` and `std::set` do. Each is absent when a stored type lacks the operator it needs, so a comparator-only key leaves the containers neither equality- nor three-way-comparable.

### Compile-time tables

`static_flat_map` and `static_flat_set` hold entries known at compile time, in a sorted `std::array`: no allocation and no work at startup. Lookups and iteration are those of the flat containers, and work in constant expressions too.

```cpp
constexpr auto kinds = make_static_flat_map<std::string_view, Kind>({ { "png", Kind::Image }, { "mp4", Kind::Video } });
const Kind* kind = kinds.find_value(suffix); // null when there is no such key
```

- Entries can be listed in any order. A key listed twice does not compile.
- They can only be constructed at compile time. The constructors take a `std::array`, for entries that a constant expression puts together.
- Keys and values must work in constant expressions: `std::string_view` instead of `std::string`.
- Nothing can be changed after construction: there is no `insert()`, `erase()`, batch or assignment. A move is a copy.
- About 1000 entries is the most that Clang and MSVC sort within their default limits for a constant expression. `-fconstexpr-steps` and `/constexpr:steps` raise the limits.

## Set operations

- `longestCommonStart()` returns the longest shared prefix of a container of ordered containers: `std::vector<std::string>{"Hello", "Heat", "Home"}` produces `"H"`.
- `uniqueElements<ItemOrder>()` removes duplicates, optionally retaining the first or last occurrence order. A container with a comparator or hash of its own compares keys by it. One that can't hold duplicates, such as `std::set`, comes back as it is: by reference, or moved from a temporary.
- `setTheoreticDifference<OutputContainer>()` returns the elements present only in the first of two containers, each of them once and in sorted order. The containers can be of different kinds, as in `setTheoreticDifference<std::set>(vector, list)`; `flat_map` is not supported.
- `calculateDiff()` returns `common_elements`, `elements_from_a_not_in_b`, and `elements_from_b_not_in_a`, each without duplicates and in the order of the input. One comparator, `operator<` by default, decides for both inputs which elements are equal.
- `is_equal_sets()` compares compatible containers without regard to order or to the number of duplicates; it leaves the inputs unchanged.
