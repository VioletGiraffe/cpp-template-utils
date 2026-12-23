# Container performance notes

## chunked_deque

Measured with `tests/test-app/chunked_deque_benchmarks.cpp`; its header has the run command and the element types.
Figures under Improvements are speedups over the previous state. All are from Release builds: 15 samples, two interleaved passes, mean of the fastest third. The lookup, copy, `for_each`, `remove_if` and shifting insert entries, and all under Rejected, use the fastest sample instead: the PC was not fully idle.
x86 is MSVC 19.52 on an i5-12600K, pinned to the P-cores; the Pi is a Raspberry Pi 4 with Clang 22 (GCC 14 for the lookup, copy and `for_each` entries), pinned to one core.

### Against std::vector and std::deque

x86 with MSVC's standard library (2026-12): the fastest sample of two passes. A figure is the other container's time over `chunked_deque`'s: above 1, `chunked_deque` is faster.
A range spans the four element types, and the sizes from 50 to 1'000'000 unless the row names some.

| Case | `std::vector` | `std::deque` |
|---|---|---|
| push_back growth | 0.41-2.8 for `uint64_t`, 2.3-6.1 type-erased | 1.7-8.9 |
| push_front growth | - | 1.3-8.3 |
| Push and pop at opposite ends, up to 1000 elements | - | 0.68-1.05 |
| Push and pop at opposite ends, from 10'000 | - | 1.3-3.3 |
| Fill then drain, up to 1000 elements | - | 0.27-2.1 |
| Fill then drain, from 10'000 | - | 1.4-3.0 |
| Traversal by iterator | 0.09-0.29 for `uint64_t`, 0.24-1.5 for the others | 0.24-1.3 |
| Traversal with `for_each` | 0.29-0.87 for `uint64_t`, 0.58-2.0 for the others | 0.72-2.9 |
| By iterator, after removing 75% at random | 0.02-0.95 | 0.12-0.84 |
| With `for_each`, after removing 75% at random | 0.11-1.2 | 0.43-1.6 |
| Copy construction | 0.13-0.48 for `uint64_t`, 0.53-3.3 for the others | 1.6-18 |
| Random indexed read, 50 elements | 0.10-0.33 | 0.26-0.34 |
| Random indexed read, 10'000 elements | 0.01-0.04 | 0.02-0.04 |
| Insert at an index, 50 elements | 0.39-3.1 | 1.0-2.1 |
| Insert at an index, 10'000 elements | 4.9-77 | 19-42 |
| Doubling by inserts at an index, 1000 elements | 1.7-34 | 8.0-17 |
| Erase at an index, 50 elements | 0.63-7.2 | 1.4-3.7 |
| Erase at an index, 10'000 elements | 17-400 | 44-220 |
| `remove_if` / `std::erase_if` of every 8th | 0.64-1.03 for `uint64_t`, 0.96-4.9 for the others | 1.1-5.3 |
| `remove_if` / `std::erase_if` of a random half | 0.88-5.4 | 1.1-7.8 |

- Below 50 elements, against `std::deque`: growth from 1 to 16 elements is 1.3-11x faster, push and pop at opposite ends 0.53-0.95x. Traversal at 1 element is 0.32-0.50x by iterator, 0.35-0.63x with `for_each`.
- Suits: edits in the middle of a large sequence, elements that are expensive to move, references that must stay valid.
- Does not suit: data that is mostly read, above all small elements, indexed access, and traversal after heavy erasure. `for_each` narrows the gap, but does not close it for small elements.
- "Erase every 8th in one pass" reads up to 1500x, but erases one element at a time: on the other containers `std::erase_if` is the fair comparison.
- clang-cl 22 with the same standard library (2026-12): the same picture, with these differences.
  - `chunked_deque` runs 1.0-2.1x faster than under MSVC in pushes, pops and traversal, most for `payload64`.
  - `std::deque` gains more in small queues: push and pop at opposite ends up to 1000 elements reads 0.30-0.99.
- The leads over `std::deque` in growth and copying come from MSVC's small blocks. libstdc++ holds 512-byte nodes: on the Pi (2026-12, `std::deque` only) it leads for `uint64_t` - push_back growth 2.3-3x, copy construction 2.4-8.5x and traversal 1.7-2.8x faster.

### Improvements

- **Iterator stepping** (2026-12)
  - Slow: every step waited on a shift, an and and a bit scan of the occupancy mask; under MSVC the disassembly shows a 7-instruction dependency chain per step.
  - Fix: when the next slot is live, a step is one increment of the slot.
  - x86: traversal 2.2x (1.82 to 0.80 ns per element); random insert 2.2x and random erase 1.9x, both dominated by the `std::next` walk. Pi: traversal 1.13-1.17x.
- **`operator[]`** (2026-12)
  - Slow: the lookup always counted from the front, and found the slot within a block by clearing up to 63 bits one at a time.
  - Fix: counts from the nearer end; one popcount of the lower 32 bits skips that half of the block.
  - x86 1.54x, faster at every size (1.1x at 50 elements, up to 3x); Pi 1.53x.
  - Rejected: picking the slot top-down with `countl_zero` regressed 50-1000 elements under MSVC, which tests the CPU for lzcnt on every call.
- **Push inlining under Clang** (2026-12)
  - Slow: once the new-block path grew, Clang stopped inlining `emplace_back` into push loops. Marking that path noinline made a local container escape: the members then lived on the stack, and the size went through a load-add-store per push (Pi push_back growth 0.76x).
  - Fix: the pushes link new blocks with two- or three-instruction helpers; the block-shifting insert path stays out of them. Pi push_back growth 0.97x of the state before the new-block path grew.
- **Forced inlining of the hot members, bit-scan intrinsics** (2026-12)
  - Slow: MSVC without `/arch:AVX2` tests the CPU before every `countl_zero` / `countr_zero`, so on every push and pop. MSVC also left `emplace_back` uninlined in some callers.
  - Fix: `FORCE_INLINE` on the small hot members; `_BitScanForward64` / `_BitScanReverse64` under MSVC, `__builtin_ctzll` / `__builtin_clzll` elsewhere. Baseline x86-64 is kept.
  - x86: push and pop at opposite ends 1.15x, erase of every 8th element 1.36x, pushes 1.06x.
- **Iterator fast path without a bound check** (2026-12)
  - Slow: with the hot members forced inline, Clang laid out `_slot + 1 < BlockSize` as its own compare and branch: 12 instructions per step of the walk against 11 before, and random insert on the Pi read 0.90x.
  - Fix: `(mask >> _slot) & 2` needs no bound check: the shift stays below 64, and no mask holds a bit past the last slot.
  - This and the previous entry together, over the state before both: Pi random insert 1.16x; x86 random erase 1.02x, traversal 1.07x, erase of every 8th element 1.48x.

- **`nth()`** (2026-12)
  - Slow: an insertion or erasure at an index had to reach it with `std::next`, one element at a time: most of the time of both at 10'000 elements.
  - Fix: `nth()` returns the iterator through the block count of `operator[]`.
  - x86, 10'000 elements: insertion 21-51x faster (90-220 ns each), erasure 66-166x (28-70 ns each). At 50 elements 1.1-2.4x.

- **Lookup in full and gap-free blocks** (2026-12)
  - Slow: `operator[]` and `nth()` counted every block on their way, and found the slot by clearing bits one at a time. x86 Clang without `-mpopcnt` compiles `std::popcount` to arithmetic.
  - Fix: a full block is neither counted nor searched; in any other block, an element with no gap below it gets its slot from the index.
  - x86, indexed read: clang-cl 1.5-3.2x faster at every size; MSVC 1.7-3.4x up to 1000 elements, 0.95-1.6x above. Erasure at an index under clang-cl: 1.5-2.1x from 10'000 elements. Pi, indexed read: 1.05-3.7x.
  - The full block needs a branch with a result of its own: Clang folds `mask == full ? 64 : popcount(mask)` back into the plain popcount.
  - Rejected: a branch-free (SWAR) selection of the slot. Faster than the bit loop with gaps under MSVC (up to 1.4x), but insertion at an index fell to 0.6-0.9x up to 1000 elements.
  - Rejected: the gap check without the full-block branch. Erasure at an index fell to 0.76-0.87x up to 1000 elements under MSVC, for all types but `string100`.
- **Copy construction by blocks** (2026-12)
  - Slow: a copy pushed the elements one by one.
  - Fix: for trivially copyable types, a block without gaps is copied with `memcpy`. The copy still has no gaps, whatever the source has.
  - x86: `uint64_t` 1.9-4.7x faster, `payload64` 1.5-2.5x, other types unchanged. Pi: 1.4-6.7x, 1.0-2.0x and 1.0-1.2x.
- **`for_each`** (2026-12)
  - Slow: an iterator reloads the block and its mask and tests for a gap at every element.
  - Fix: `for_each` runs a plain loop over a block without gaps, and scans the mask in a register otherwise.
  - x86, against iterating: `uint64_t` 3.0-6.7x faster, the others 1.0-3.9x; after removing 75% at random 3.9-5.1x and 1.0-3.9x. Pi: 0.93-2.7x, with gaps 0.98-2.4x.
  - With gaps, MSVC needs both `tzcnt` in place of `bsf` and the next mask computed before the call. Either alone left `std::function` elements up to 1.7x slower than iterating.
  - Rejected: one loop over each run of adjacent elements, for blocks with and without gaps alike. As fast without gaps, but only 0.6-1.5x against iterating with them.
  - Code placement alone changes `for_each` over `uint64_t` with gaps by up to 1.7x under MSVC, from 500 to 10'000 elements: two builds with identical instructions for it ran at either speed.
- **`remove_if` without a branch per element** (2026-12)
  - Slow: when the matches follow no pattern, the CPU mispredicts the branch on the predicate's result.
  - Fix: the matches of a block are collected as bits without a branch, then destroyed, and the mask and the size are written once per block.
  - x86, a random half removed, from 10'000 elements: `uint64_t` and `payload64` 3.0-5.8x faster, `std::function` 1.6-2.6x, `string100` 1.2-1.4x. Up to 1000 elements 0.79-1.24x.
  - Cost: matches in a regular pattern, which the CPU predicts. Every 8th removed: 0.74-1.1x under MSVC, 0.53-1.0x under clang-cl, about 0.2-0.4 ns per element at the worst.
  - Rejected: one mask write per block with the branch kept. No faster on random matches under MSVC, and 0.41-0.64x on every 8th for `uint64_t` and `payload64` under clang-cl.
- **Insertion by shifting within a block** (2026-12)
  - Slow: an insertion between two adjacent elements always split their block, even one with free slots. Every such insertion added a block, which all later lookups had to pass.
  - Fix: the elements up to the block's nearest free slot are shifted by one; only a full block is split. Types that are not trivially copyable are also split when more than a quarter of a block would have to move.
  - x86, 64 insertions at an index: 1.4-3.4x faster at 16 elements, 0.96-2.2x at 50, 1.06-2.3x at 500 and 1000, 0.95-1.24x above.
  - x86, doubling the container by insertions: 1.5-2.7x at 16 and 50 elements, 2.2-6.2x at 500 and 1000, 6.0-13x at 10'000.
  - Rejected: no limit on the shifted elements. `std::function` at 50 elements fell to 0.35-0.55x.
  - Rejected: a limit of an eighth of a block. Doubling 10'000 `string100` or `std::function` elements gained 3.9-5.3x, against 5.9-8.2x with a quarter.

### Rejected

- **Keeping the last block linked when the container empties** (2026-12), instead of returning it to the reserve and fetching it again for the next push.
  - Saves 0.3-1.4 ns when a queue goes between 0 and 1 elements; nothing clear from 16 elements up, and some `uint64_t` cases down to 0.83x.
  - It would also give up the invariant that an empty container has no blocks in its map.
- **Cached push position** (2026-12): pointer to the last block and its next free slot as members, so that a push needs neither the block map nor a scan of the mask.
  - The mask and the size still need an update on every push. The position must stay correct through every operation that changes the last block or its last element.
  - Recomputed inside the push: `uint64_t` push_back growth 1.1-1.5x under MSVC, but `payload64` 0.33-0.62x under clang-cl.
  - Recomputed by the operations that change it, the better shape:

    | Case | MSVC | clang-cl |
    |---|---|---|
    | push_back + pop_front, `uint64_t` | 1.05-1.18 | 1.03-1.30 |
    | push_back + pop_front, `std::function` | 1.07-1.15 | 1.03-1.18 |
    | push_back growth, `uint64_t` | 0.92-1.08 | 0.96-1.19 |
    | push_back growth, `payload64` | 0.97-1.06 | 0.79-1.01 |
    | Fill then drain, `payload64` | 0.90-0.95 | 0.95-1.08 |
    | push_front + pop_back, `uint64_t` | 0.89-1.04 | 0.95-1.03 |
    | `remove_if` (before it lost its branch), `uint64_t` | 0.82-0.91 | 1.05-1.33 |

  - The queue gain is at most about 0.5 ns per push and pop, and other cases lose as much. Not measured on the Pi.

### Open leads

- Pi, GCC 14: iterating over `std::function` elements after removing 75% at random runs up to 1.3x slower since the lookup, copy and `for_each` changes, up to 1000 elements. The iterator code is the same; x86 does not show it.
- MSVC 19.52 on an i5-12600K: random insert and erase (through `std::next`, not `nth()`) from 10'000 elements up run 3-4% slower than with the hot members left to the inliner and a bound-checked iterator fast path, although the `std::advance` walk that dominates both cases is shorter now.
  - Not code placement: 0-48 bytes of nop ahead of the loop move either build by 2-6% and keep the gap.
  - Next step: VTune on the walk.

## flat_map and flat_set

Measured with `tests/test-app/flat_map_benchmarks.cpp`; its header has the run command and the entry types.
All figures (2026-12) are MSVC 19.52 on an i5-12600K, pinned to the P-cores, Release build: 15 samples, two interleaved passes, the mean of the fastest third, then the faster pass.
The entries on the shared base class and on merging a few entries into many use the fastest sample of two or three passes instead: the PC was not idle.
Containers whose code did not change between two builds read 0.91-1.09x in 90% of the cases, and a few read 1.5x off or more: a difference within that range, or in one size only, means nothing.

### Against the standard maps

A figure is the other container's time over `flat_map`'s: above 1, `flat_map` is faster. A range spans the sizes of its column.
The key and the value have the same type. "One of many" looks up in a random one of 7'800 to 500'000 small containers, mostly outside the L2 cache; the other lookups use one container that stays in the cache.

| Case | Type | `std::map`: 1-16 | 32-256 | 1000, 10'000 | `std::unordered_map`: 1-16 | 32-256 | 1000, 10'000 |
|---|---|---|---|---|---|---|---|
| Find a present key | `int` | 0.54-0.94 | 0.82-0.89 | 0.97-1.4 | 0.12-1.3 | 0.09-0.15 | 0.08-0.09 |
| | string | 0.81-1.0 | 0.96-1.06 | 1.04-1.08 | 0.69-1.9 | 0.44-0.69 | 0.30-0.42 |
| Find in one of many, 1-64 entries | `int` | 1.3-2.2 | 2.2 | | 0.71-2.0 | 0.56 | |
| | string | 1.2-1.7 | 1.6 | | 0.72-1.5 | 0.67 | |
| Iteration | `int` | 1.4-6.4 | 4.3-6.4 | 6.3-13 | 0.84-1.8 | 1.9-3.0 | 2.6-7.0 |
| | string | 1.2-2.6 | 2.5-4.4 | 4.2-5.2 | 0.82-1.3 | 1.3-2.8 | 2.6-3.2 |
| Copy construction | `int` | 0.98-8.6 | 17-110 | 260-350 | 1.4-25 | 17-92 | 220-290 |
| | string | 1.03-2.3 | 1.6-1.9 | 1.6-1.7 | 1.4-2.1 | 2.0-2.3 | 2.0 |
| Fill from a range | `int` | 0.60-2.4 | 2.7-3.7 | 2.6-5.2 | 0.85-2.3 | 2.8-4.5 | 0.99-2.8 |
| | string | 0.70-1.1 | 1.2-1.3 | 1.2-1.3 | 1.01-1.3 | 1.05-1.2 | 0.83-0.88 |
| Fill by single insertions | `int` | 0.59-0.94 | 1.1-2.0 | 0.50-1.3 | 0.70-1.4 | 1.9-2.1 | 0.21-0.78 |
| | string | 0.77-0.98 | 0.68-1.07 | 0.06-0.33 | 0.95-1.4 | 0.59-0.97 | 0.04-0.24 |
| Erase an entry and insert it again | `int` | 2.5-4.4 | 2.0-2.6 | 0.26-1.2 | 1.3-4.9 | 0.66-1.2 | 0.06-0.39 |
| | string | 1.2-1.3 | 0.55-1.09 | 0.03-0.19 | 0.90-1.9 | 0.27-0.72 | 0.01-0.10 |

- `erase_if` is 6.4-40x faster than on `std::map` for `int`, 1.4-1.9x for strings.
- `flat_set` against `std::set`: the same picture. Filling is relatively faster (1.2-8.3x from a range), erasing and inserting too (up to 9.7x for `int`).
- Iterating a `flat_map` of 32 or 64 `int` entries takes about 0.3 ns per entry in some builds and 0.45 in others, although the compiled loop is the same. The table has the slower figure.
- A vector of pairs in no order, searched from the front, finds a present key faster up to about 128 `int` or 16 string entries.
- Suits:
  - data that is mostly iterated or copied, at any size
  - many small containers
  - containers that change one entry at a time, up to about 1000 `int` or 32 string entries
- Does not suit:
  - large containers that keep changing one entry at a time
  - filling with strings by single insertions: use a range or a batch
  - lookups alone, from about 16 entries: `std::unordered_map` is faster

### Improvements

- **Batch sort and merge by the comparator alone** (2026-12)
  - Slow: sorting and merging also compared keys with `==`.
  - Fix: a stable sort, and a merge that uses the comparator only.
  - `flat_map`: filling from a range 1.1-1.5x faster from 32 entries, a range into a filled map 1.15-1.4x from 128.
- **No `try` block for types whose move can't throw** (2026-12)
  - Slow: MSVC doesn't inline a function that has a `try` block, not even with `__forceinline`. Every `erase` made one more call, with its arguments in memory.
  - Fix: `move_entries()`, `insert_key()` and `append_key()` have the block only for the types that need it.
  - Erasing and inserting in `flat_set<int>`: 1.75x faster at 1 entry, 1.2x at 16, nothing from 64 up. Strings and `flat_map`: no clear change.
- **Shared base class of `flat_map` and `flat_set`** (2026-12): no clear change, after two corrections. Under MSVC, code moved one function deeper can lose its inlining.
  - `erase_if` on strings, every 8th entry: 0.77-0.83x while the move assignment of `std::string` was a call. `FORCE_INLINE_CALLS` in `move_entry()` restored it.
  - `erase_if` on `int`: 0.62-0.84x while the predicate was a lambda passed by reference, whose captures were read from memory for every entry. `erase_entries_if()` takes the predicate itself.
- **`erase_if` without a branch per entry** (2026-12), for keys and values that are trivially copyable and up to 16 bytes each
  - Slow: when the erased entries follow no pattern, the CPU mispredicts the branch on the predicate's result.
  - Fix: every entry is copied to the write position, which only a kept entry advances.
  - `int`, the fastest of four passes. A figure is the speedup over the loop it replaced ("replaced"), or over the simpler loop from before the exception guarantees ("original"):

    | Case, entries | `flat_set`: replaced | original | `flat_map`: replaced | original |
    |---|---|---|---|---|
    | Random half, 16 | 1.02 | 0.77 | 0.85 | 0.93 |
    | Random half, 128 and 1000 | 1.9-2.3 | 1.3-1.8 | 1.2-1.3 | 1.1-1.2 |
    | Random half, 10'000 | 6.7 | 5.9 | 3.6 | 4.0 |
    | Every 8th, 16 | 0.98 | 0.81 | 1.18 | 0.92 |
    | Every 8th, 128 and 1000 | 1.0-1.4 | 0.87-1.0 | 0.90-0.98 | 0.87-0.93 |
    | Every 8th, 10'000 | 1.16 | 0.84 | 0.89 | 0.94 |

  - Cost against the replaced loop: about 0.06 ns per entry in `flat_map` from 1000 entries when the pattern is regular, so that the CPU predicts it.
- **Capacity kept and grown by half** (2026-12)
  - Slow: `insert(first, last)` reserved exactly what the range needed, so every range reallocated. A merge that interleaves entries dropped the reserved capacity.
  - Fix: a range that doesn't fit grows the capacity by at least half; a merge reserves the old capacity again.
  - Ranges of ten entries at the end: nothing at 16 entries, 1.2-1.3x faster at 128, 2.8-3.7x at 1000, 10-22x at 10'000.
  - Eight merges into reserved capacity, with an insertion at the end after each: 1.1-1.8x.
  - Cost: a merge into new storage (see the next entry) allocates the reserved capacity again, however little of it is used: up to 2.4x slower with 100 times more than needed.
- **Merging a few entries into many** (2026-12): `merge()`, `insert_sorted()`, ranges and batches
  - Slow: every merge walked through all entries and moved them into new storage.
  - Fix: with at least 16 existing entries per incoming one, the place of each is searched for, starting at the previous one. The entries behind the first place then shift within the storage, if it has room.
  - Eight merges of eight entries into reserved capacity, with an insertion at the end after each: 1.5-1.7x faster at 128 entries, 2.8-5.4x at 1000, 4.1-13x at 10'000. With 100 times more capacity than needed 2.5-31x.
  - Merges of more entries still walk, at the same speed as before. Searching there was up to 3.6x slower for `int`: several comparisons and a separate block move for every entry.
  - The limit, one new key per N existing ones at random places, from 128 to 10'000 entries. A figure is the time of the walk over that of the search:

    | N | 2 | 4 | 8 | 16 | 32 | 64 |
    |---|---|---|---|---|---|---|
    | `int`, with room | 0.33-0.60 | 0.41-0.62 | 0.76-0.99 | 1.2-1.6 | 2.0-2.5 | 2.4-4.5 |
    | `int`, without | 0.31-0.47 | 0.34-0.53 | 0.64-0.73 | 0.98-1.2 | 1.1-2.2 | 1.0-3.5 |
    | string, with room | 0.84-1.03 | 0.91-1.2 | 1.0-1.4 | 1.3-1.7 | 1.6-2.3 | 2.0-2.5 |
    | string, without | 0.75-0.88 | 0.77-0.92 | 0.81-1.0 | 0.90-1.1 | 1.1-1.3 | 1.0-1.4 |

- **Elements of a range read once** (2026-12)
  - Slow: `flat_map` read every element twice, once for the key and once for the value. An iterator that builds its entries built each one twice.
  - Range of computed entries: 1.4-1.8x faster for strings, no clear change for `int`.
