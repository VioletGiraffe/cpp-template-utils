# C++ template utilities

Header-only C++20 utility library covering generic containers, compile-time programming, hashing, math, and low-level helpers. Add the repository root to the include path; no library target needs to be linked.

## Facilities

### Compiler and language helpers

| Header | Facility |
|---|---|
| `compiler/compiler_hints.h` | `FORCE_INLINE`: a portable forced-inlining attribute for hot functions. `FORCE_INLINE_CALLS`: the same for every call inside a block (MSVC only). `NO_UNIQUE_ADDRESS`: a `[[no_unique_address]]` that also works in MSVC. `UNPREDICTABLE`: marks a condition as true or false in no pattern, so that Clang and GCC select on it with a conditional move instead of a jump. A hint only: Clang on ARM64 ignores it at `-O3`, and GCC on x86-64 at every level. `ALIGN_LOOP`: starts a loop at a cache line, so that a change to the code before it doesn't move it within the line (Clang on x86-64 only). |
| `compiler/compiler_warnings_control.h` | Portable macros for saving/restoring diagnostic state, suppressing all or selected MSVC/Clang/GCC warnings, and marking variables unused. |
| `lang/utils.hpp` | Short move alias plus macros that declare a type non-copyable or fully non-movable. |
| `utility/macro_utils.h` | Expansion-aware token concatenation and stringification macros. |
| `utility/template_magic.hpp` | Intentional compile-failure macros, an `sfinae` alias, compile-time type printer, and overload-set builder for visitors. |

### Containers and algorithms

| Header | Facility |
|---|---|
| `container/algorithms.hpp` | Remove/erase-style `ContainerAlgorithms::erase_if()` for sequence containers. |
| `container/chunked_deque.hpp` | `chunked_deque` over fixed-size blocks with a per-block occupancy bitmask: push/pop at both ends, erasure and insertion anywhere, and no relocation on erasure. A push extends a block's live range but never fills a gap inside it, so sequence order is exact and a block holds its allocation until it drains. Pushes, pops and erasures leave the iterators to other elements valid. `operator[]` and `nth()`, which returns an iterator, compute the position while there are no gaps between the elements, and are linear in the block count otherwise. `for_each()` is faster than iterating. `reserve()` pre-allocates blocks and retains them across drains; `shrink_to_fit()` gives them back. |
| `container/flat_map.hpp` | Vector-backed sorted `flat_map` and `flat_set` with heterogeneous lookup, random-access iteration, ordinary insert/erase, sorted-range merge, and efficient unsorted batch append/finalize. `flat_map` stores keys and values in separate vectors and exposes pair-like proxy references. |
| `container/static_flat_map.hpp` | `static_flat_map` and `static_flat_set`: read-only counterparts of `flat_map` and `flat_set` built at compile time, for tables whose entries are known in advance. |
| `container/iterator_helpers.hpp` | Const forward iterator that retains its parent container and can check for the end without a second iterator, plus `cbegin`/`cend` factories. |
| `container/multi_index.hpp`, `container/multimap_helpers.hpp` | `MultiIndexSet`, owning values uniquely by a primary member and indexing them non-uniquely by a secondary member, with primary, exact-secondary, and secondary-range lookup; includes mapped-value iterator adaptation. |
| `container/ordered_containers.hpp` | Adapter for explicitly sorted sequence containers, adding lower-bound `find` and sorting. |
| `container/set_operations.hpp` | Longest common prefix, stable/configurable deduplication, unordered set difference, three-way diff, and order-insensitive equality across compatible containers. |
| `container/std_container_helpers.hpp` | Begin/end pair macros, transparent `std::set` alias, and helpers that select `push_back` versus `insert` and member `find` versus `std::find`. |
| `container/tracking_allocator.hpp` | Standard allocator wrapper that reports bytes currently allocated through that allocator instance. |

### Compile-time and type utilities

| Header | Facility |
|---|---|
| `parameter_pack/parameter_pack_helpers.hpp` | Pack type lookup, occurrence tests/counts, value/type iteration, and a `type_pack` supporting indexing, append, tuple conversion, and template construction. |
| `tuple/tuple_helpers.hpp` | cv/ref-tolerant tuple size, type index lookup, compile-time size, and value-preserving `for_each`. |
| `utility/constexpr_algorithms.hpp` | `consteval` and fold-based compile-time loops plus bounded dispatch from a runtime value to a non-type template argument. |
| `utility/extra_type_traits.hpp` | Traits for trivial byte serialization, cv/ref removal, template specialization detection, member-pointer value type, equality comparability, and sortable containers. |
| `utility/optional_consteval.hpp` | Small optional-like value restricted to constant evaluation. |

### Hashing, math, and random numbers

| Header | Facility |
|---|---|
| `hash/hash_consteval.hpp` | Seedable compile-time MurmurHash3 x86-32 for string views. |
| `hash/mixers.h` | `mix_moremur()`, a fast 64-bit integer finalizer/mixer. |
| `hash/rapidhash.hpp` | Seeded or default-seed 64-bit rapidhash for byte ranges and whole object representations. |
| `hash/wheathash.hpp` | Seeded or fixed-seed 32/64-bit wheathash for byte ranges and whole object representations. |
| `math/math.hpp` | Typed rounding/floor/ceil, safe integral and floating absolute value, clamp/sign/square/range helpers, arithmetic/geometric means, powers of two, range reduction, and precomputed fast 32-bit modulo. |
| `random/randomnumbergenerator.h` | Explicitly seeded generator-plus-distribution wrapper; thread-local static ranged RNG facades seeding each thread apart from the others, `RNG` reproducibly from a counter and `EntropySeededRNG` differently in every process; printable-character specialization. |

### Strings and regular expressions

| Header | Facility |
|---|---|
| `regex/regex_helpers.hpp` | Callback-driven regex replacement and replacement of a selected capture within one match. |
| `string/string_helpers.hpp` | Operators for `std::string`: `==` with a single character, `<<` appending text, a character or a number, and `+` appending a number. |

### Storage, representation, and lifetime

| Header | Facility |
|---|---|
| `utility/aligned_wrapper.hpp` | Explicitly aligned value wrapper and platform-sized `CacheLinePadded` alias. |
| `utility/callback_caller.hpp` | Non-owning multi-subscriber registry that invokes an interface method for every subscriber without prematurely moving by-value arguments. |
| `utility/heap_optional.hpp` | `heap_optional<T>`, an optional value stored on the heap: one pointer wide, deep-copying, compared by value. |
| `utility/integer_literals.hpp` | `_u64`, `_i64`, `_u16`, `_i16`, and `_z` fixed-type integer literals. |
| `utility/memory_cast.hpp` | Checked reinterpretation between trivially serializable representations, constant-evaluable for a value source, and whole-object zeroing. |
| `utility/named_type_wrapper.hpp` | Lightweight strong-ish named wrapper for trivial values, with macros declaring named types tagged by their own name. |
| `utility/on_scope_exit.hpp` | `EXEC_ON_SCOPE_EXIT`, which calls any callable at the end of the enclosing scope. |

### Catch2 v2 support

| Header | Facility |
|---|---|
| `3rdparty/catch2/test_main.hpp` | A test binary's `main()`, running Catch2 with interactive failure dialogs and Windows power throttling disabled. With `NO_TEST_MAIN`, a hand-written `main()` calls `runCatchSession()`, optionally with its own `Catch::Session` for extra command line options, or a default benchmark warmup time. Both fail without running anything when a test name does not select its test on the command line. |
| `3rdparty/catch2/catch_benchmark_reporter.hpp` | The `fastest` benchmark reporter, registered by the runner in every test binary (`-r fastest`): per benchmark, the mean of the fastest third of the samples, with min, median and iterations per sample. |

## License

Apache License 2.0, see [LICENSE](LICENSE) and [NOTICE](NOTICE). The files in `3rdparty/` and `hash/rapidhash.h` are by others, under the licenses stated in them.
