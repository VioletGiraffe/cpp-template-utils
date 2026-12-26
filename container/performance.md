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
| push_back growth | 0.39-2.4 for `uint64_t`, 2.4-6.5 type-erased | 1.7-12 |
| push_front growth | - | 1.3-11 |
| Push and pop at opposite ends, up to 1000 elements | - | 0.72-1.2 |
| Push and pop at opposite ends, from 10'000 | - | 1.3-3.5 |
| Fill then drain, up to 1000 elements | - | 0.28-2.4 |
| Fill then drain, from 10'000 | - | 1.5-3.4 |
| Traversal by iterator | 0.11-0.35 for `uint64_t`, 0.23-1.7 for the others | 0.26-1.3 |
| Traversal with `for_each` | 0.28-0.93 for `uint64_t`, 0.61-2.1 for the others | 0.78-3.1 |
| By iterator, after removing 75% at random | 0.02-0.80 | 0.11-0.73 |
| By iterator, after removing 75% regularly | 0.03-0.82 | 0.15-0.77 |
| With `for_each`, after removing 75% at random | 0.11-0.84 | 0.31-0.96 |
| With `for_each`, after removing 75% regularly | 0.14-1.0 | 0.36-1.7 |
| Copy construction | 0.14-0.49 for `uint64_t`, 0.53-2.7 for the others | 1.5-17 |
| Random indexed read, no gaps | 0.20-1.7 | 0.34-2.7 |
| Insert at an index, 50 elements | 0.49-1.7 | 1.1-1.7 |
| Insert at an index, 10'000 elements | 2.6-42 | 12-28 |
| Doubling by inserts at an index, 1000 elements | 1.3-24 | 6.3-14 |
| Erase at an index, 50 elements | 0.73-2.9 | 1.1-2.1 |
| Erase at an index, 10'000 elements | 4.1-140 | 22-84 |
| Drain with `erase(begin())`, up to 100'000 elements | - | 1.0-2.7 |
| `remove_if` / `std::erase_if` of every 8th | 0.60-0.97 for `uint64_t`, 1.0-4.6 for the others | 1.2-4.7 |
| `remove_if` / `std::erase_if` of a random half | 1.8-6.0 | 2.1-8.0 |

- The random data is new for every run: the worst case for the CPU's branch prediction. Real data should lie between the random and the regular rows. Figures from before 2026-12-26 repeated the data, see "Code placement of the hot loops".
- Below 50 elements, against `std::deque`: growth from 1 to 16 elements is 1.4-4.9x faster, push and pop at opposite ends 0.51-1.1x. Traversal at 1 element is 0.34-0.57x by iterator, 0.38-0.66x with `for_each`.
- Suits: edits in the middle of a large sequence, elements that are expensive to move, references that must stay valid.
- Does not suit: data that is mostly read, above all small elements; indexed access, above all with gaps; traversal after heavy erasure. `for_each` narrows the gap, but does not close it for small elements.
- "Erase every 8th in one pass" reads up to 1500x, but erases one element at a time: on the other containers `std::erase_if` is the fair comparison.
- clang-cl 22 with the same standard library (2026-12): the same picture, with these differences.
  - `payload64` is pushed and popped 1.4-3.2x faster than under MSVC. Pushes, pops and traversal of the other types mostly run within 1.4x of it, either way.
  - `std::deque` gains more in small queues: push and pop at opposite ends up to 1000 elements reads 0.26-1.1.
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
- **Constant-time positions without gaps** (2026-12)
  - Slow: `operator[]` and `nth()` counted elements block by block even when no erasure had left a gap.
  - Fix: if the slots from the first element to the last are exactly as many as the elements, the position is computed. Otherwise the blocks are counted as before.
  - Indexed read without gaps, over the state before, MSVC and clang-cl on x86, GCC 14 and Clang 22 on the Pi:

    | Elements | x86 | Pi |
    |---|---|---|
    | 1 and 4 | 0.99-1.16 | 0.86-1.24 |
    | 16 and 50 | 1.0-1.6 | 0.89-1.14 |
    | 500 and 1000 | 1.3-2.4 | 1.1-2.6 |
    | 10'000 | 8.5-12 | 8.8-15 |
    | 100'000 | 97-145 | 149-315 |
    | 1'000'000 | 1250-3350 | 2800-8350 |

  - Cost: with gaps, both the check and the count. From 4 to 1000 elements an indexed read is 0.55-1.17x on x86, mostly 1-2 ns slower, and 0.61-0.89x on the Pi, 3-10 ns. Up to 1000 elements, erasure at an index is 0.74-1.06x on x86 and 0.73-1.06x on the Pi, and insertion under clang-cl 0.57-1.08x.
  - Binary search by index in 16-byte elements without gaps, against `std::vector`, measured with a separate program: x86 1.7-2.7x its time from 1000 to 10'000'000 elements, Pi 1.3-1.9x up to 100'000 and 0.9x at 1'000'000.
- **Permanent block numbers, end blocks never empty** (2026-12)
  - Slow: an erasure left the end blocks it emptied in the map, and `begin()`, `front()`, `back()` and the lookup by index scanned past them. Taking the elements out with `erase(begin())` was quadratic, and a queue used that way never gave a block back until it was empty.
  - Fix: `erase()` and `remove_if()` release those blocks at once, so nothing scans for the ends. Iterators hold a block number that stays the same when blocks are added or released at the front, which also makes them survive `push_front()` and `pop_front()`.
  - A range spans the four element types and all sizes, unless the row names some:

    | Case | x86, MSVC | x86, clang-cl 22 | Pi, GCC 14 | Pi, Clang 22 |
    |---|---|---|---|---|
    | Drain with `erase(begin())`, up to 1000 elements | 0.96-3.1 | 0.82-2.0 | 0.87-2.1 | 0.82-2.9 |
    | Drain with `erase(begin())`, 10'000 | 3.2-24 | 3.5-15 | 3.6-27 | 3.2-30 |
    | Drain with `erase(begin())`, 100'000 | 21-204 | 22-158 | 78-473 | 78-548 |
    | Random indexed read, no gaps | 1.04-2.2 | 1.3-4.3 | 0.93-2.6 | 1.2-5.0 |
    | Random indexed read with gaps, up to 1000 elements | 0.90-1.4 | 1.04-1.6 | 1.07-1.6 | 1.08-1.6 |
    | push_front + pop_back | 0.91-1.4 | 0.81-1.2 | 1.0-1.4 | 0.99-1.8 |
    | push_back + pop_front | 0.82-1.3 | 0.89-1.3 | 0.71-1.3 | 0.97-1.7 |
    | Fill then drain | 1.00-1.5 | 0.67-1.3 | 0.96-1.2 | 1.0-1.7 |
    | Random insert and erase (through `std::next`), from 10'000 | 1.09-1.2 | 0.83-1.1 | 1.2-1.3 | 1.03-1.1 |
    | 90% of all other rows | 0.93-1.2 | 0.93-1.2 | 0.93-1.2 | 0.94-1.2 |

  - The low end of push_back + pop_front under GCC is mostly noise in `uint64_t`: the same binary takes 11 to 17 ns per push and pop from one pass to the next, before the change too.
  - Code placement, not the change: under clang-cl, `for_each` over `uint64_t` with gaps read 0.56-0.62x from 500 to 10'000 elements. The loop over the elements is the same 20 bytes in both builds, at another address. See "Code placement of the hot loops" below.
  - Under MSVC, push_back growth of `uint64_t` reads 0.86-1.14x, while the push loop in a program of its own is as fast as before with 0 to 56 bytes of nop ahead of it.
  - Gotcha: a removal has to test the mask it has just computed, not read it back from the block. The write to `_size` in between can alias the mask, so the compiler loads it again. Reading it back made push_back + pop_front on `uint64_t` 0.67-0.91x under Clang on the Pi, against 1.2-1.7x now.
  - Gotcha: comparing two iterators has to start with the block number. A step over a gap computes the slot last, so a comparison that starts with the slot waits for it. Traversal with gaps up to 10'000 elements was 0.75-0.89x that way for `uint64_t` and `payload64` under Clang on the Pi, against 0.90-1.02x now. Hence also the first block number far from 0, the number of `end()`.

### Code placement of the hot loops

Each loop at 16 positions, 4 bytes apart, within a cache line (2026-12), measured with an earlier version of `tests/codegen/loop_placement.cpp`: 1000 elements, or 100'000 for the counting loop. x86 is clang-cl 22 on the i5-12600K. The slowest position over the fastest:

| Loop | x86 | Pi, Clang 22 |
|---|---|---|
| `for_each`, with gaps | 1.6-1.8 | 1.05-1.08 |
| `for_each`, no gaps, without `ALIGN_LOOP` | 1.01-1.08 | 1.01-1.02 |
| `remove_if`, testing the elements | `uint64_t` 1.00-1.01, `payload64` 1.22-1.25 | 1.01-1.07 |
| `operator[]` with a gap, counting elements by block | 1.08 | 1.00 |
| `operator[]` with many gaps | 1.02-1.07 | 1.00-1.08 |

- The 1.8x of `for_each` with gaps is most likely branch prediction. The program passes over the same container again and again, and at some addresses the CPU learns where the loop ends in each block.
  - `uint64_t`, a quarter of 1000 elements left, by position: 69-124 ns for one container over and over, 68-86 ns with the same number of elements in every block, 235-260 ns with another container on every pass.
  - The 235-260 ns include cache misses: that case took 512 containers in turn, 4 MB. A separate program with the same number of containers for both kinds of gaps, 1000 elements of `uint64_t` (ns per container, the fastest of 58 rounds, clang-cl 22 on the i5-12600K; a range spans two runs of the program):

    | Containers in turn | `for_each`, random gaps | Regular gaps | Iterating, random gaps | Regular gaps |
    |---|---|---|---|---|
    | 1 | 131 | 84 | 312-313 | 399-527 |
    | 128 (1 MB, within the L2 cache) | 188 | 98-100 | 835-897 | 401-460 |
    | 512 (4 MB) | 248-256 | 152-159 | 911-976 | 437-658 |

  - So gaps that the CPU cannot predict cost 1.9x in `for_each` and about 2x in iterating. When they are repeated, the CPU learns the gaps of up to about 500 blocks, and in part up to about 2000. On the Pi, random gaps cost 1.2x and 1.6x, with 64 containers in turn (512 KB, half its L2 cache).
  - The benchmark took one container over and over until 2026-12-26, so its figures for traversal and `for_each` after a removal at random, up to 10'000 elements, measured a learned pattern. Since then it takes up to 1 MB of containers in turn, and new random positions and matches for every run.
  - In the benchmark under MSVC, random gaps in `uint64_t` elements take 1.4-2.4x the time of regular ones by iterator, 1.2-2.3x with `for_each`. The other types: 0.6-1.7x.
- Before blaming a change for a slowdown in a loop this short: compare the machine code of the loop, move it with padding, and repeat with fresh data on every pass.
- Rejected: `[[clang::code_align(64)]]` on that loop. It evens out the benchmark but for one position, which is 2x slower, also with the same number of elements in every block. With another container on every pass it changes nothing: 239-248 ns.
- `for_each` without gaps has the attribute (`ALIGN_LOOP`): on `uint64_t`, the slowest position is then within 1-2% of the fastest, against 6-8% without it.
  - Clang aligns both the vectorized loop and the loop over the remaining elements, up to 63 bytes of padding each. It ignores the attribute at `/O1`.
- On the remaining loops, the attribute does not change `operator[]`. It removes the slow position of `remove_if`, but may slow down the others: not applied.
- Rejected: `/QIntel-jcc-erratum` under MSVC. It moves about as many `chunked_deque` rows down as up: 75 of 628 faster and 67 slower by 3% or more in every pass, geometric mean 0.999. Two runs without the flag differ in 35 and 34 rows. `flat_map` and `flat_set`: 80 of 638 faster and 20 slower, geometric mean 1.014. The i5-12600K does not have the erratum; not measured on a CPU that does.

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
- Pi, Clang 22, since the permanent block numbers: copy construction of `std::function` elements 0.74-0.77x from 50 to 10'000 elements, about 5 ns per element, although the copying loop has fewer instructions and branches than before. Traversal of `uint64_t` with gaps 0.90-0.92x up to 10'000 elements.
- MSVC: iterating over `payload64` with regular gaps takes longer than with random ones, 1.3-1.6x from 16 to 10'000 elements.
- Slower since the permanent block numbers at single sizes, in every pass, not checked for code placement:
  - Pi, GCC 14: traversal of `std::function` elements 0.69x at 10'000, push_back + pop_front of them 0.75x at 1'000'000.
  - x86, clang-cl 22: fill then drain of `uint64_t` 0.67x at 50 elements and 0.86-0.88x at 4 and 16, level or faster from 500.

## flat_map and flat_set

Measured with `tests/test-app/flat_map_benchmarks.cpp`; its header has the run command and the entry types.
All figures (2026-12) are MSVC 19.52 on an i5-12600K, pinned to the P-cores, Release build: 15 samples, two interleaved passes, the mean of the fastest third, then the faster pass.
The entries on the shared base class and on merging a few entries into many use the fastest sample of two or three passes instead: the PC was not idle.
Containers whose code did not change between two builds read 0.91-1.09x in 90% of the cases, and a few read 1.5x off or more: a difference within that range, or in one size only, means nothing.

### Against the standard maps

A figure is the other container's time over `flat_map`'s: above 1, `flat_map` is faster. A range spans the sizes of its column.
The key and the value have the same type. "One of many" looks up in a random one of 7'800 to 125'000 small containers, mostly outside the L2 cache; the other lookups use one container that stays in the cache.
Both tables have the fastest sample of two passes (2026-12-27). Between the passes, 90% of the cases read within 1.08x.

| Case | Type | `std::map`: 2-16 | 32-256 | 1000, 10'000 | `std::unordered_map`: 2-16 | 32-256 | 1000, 10'000 |
|---|---|---|---|---|---|---|---|
| Find a present key | `int` | 2.9-4.5 | 4.6-5.0 | 5.3-5.4 | 0.55-2.3 | 0.57-1.5 | 0.46-0.90 |
|  | string | 1.2-1.3 | 1.1-1.2 | 1.2-1.3 | 0.82-2.8 | 0.54-0.81 | 0.37-0.49 |
| Find an absent key | `int` | 1.07-3.2 | 3.4-4.2 | 5.0-5.8 | 0.26-4.8 | 0.76-1.8 | 0.67-1.2 |
|  | string | 1.08-1.2 | 0.98-1.08 | 1.06-1.1 | 0.70-2.9 | 0.52-0.86 | 0.26-0.43 |
| Find in one of many, 4-64 entries | `int` | 2.5-4.3 | 6.0 |  | 1.4-2.2 | 1.5 |  |
|  | string | 1.9-2.0 | 1.8 |  | 0.86-1.8 | 0.79 |  |
| Iteration | `int` | 2.4-11 | 12-14 | 12-15 | 0.97-3.1 | 3.9-6.0 | 4.7-6.9 |
|  | string | 2.3-3.1 | 3.3-3.8 | 3.6-5.2 | 1.5-2.0 | 2.3-2.4 | 2.3-3.2 |
| Copy construction | `int` | 1.6-9.8 | 19-100 | 260 | 2.0-9.4 | 18-91 | 230-240 |
|  | string | 1.2-1.5 | 1.6-1.8 | 1.6 | 1.8-1.9 | 1.9-2.0 | 2.0 |
| Fill from a range | `int` | 0.93-2.8 | 3.1-3.6 | 2.5-2.8 | 1.07-2.0 | 1.8-3.4 | 1.02-1.5 |
|  | string | 0.88-2.1 | 1.4-1.5 | 1.3 | 1.1-1.2 | 0.97-1.09 | 0.81-0.86 |
| Fill by single insertions | `int` | 0.69-1.3 | 1.6-2.1 | 0.55-1.7 | 0.70-0.95 | 1.2-1.6 | 0.23-0.89 |
|  | string | 0.80-1.5 | 0.73-1.07 | 0.06-0.36 | 0.88-1.1 | 0.54-0.80 | 0.04-0.25 |
| Erase an entry and insert it again | `int` | 2.1-2.5 | 2.0-2.1 | 0.33-1.5 | 0.92-2.0 | 0.63-0.89 | 0.08-0.48 |
|  | string | 1.3-1.4 | 0.55-1.2 | 0.04-0.22 | 0.99-1.8 | 0.28-0.75 | 0.01-0.10 |

Against a vector of pairs in no order, searched from the front:

| Case | Type | Unsorted vector: 2-16 | 32-256 | 1000 |
|---|---|---|---|---|
| Find a present key | `int` | 2.4-3.2 | 3.5-5.5 | 14 |
|  | string | 0.78-1.1 | 1.8-6.8 | 18 |
| Find an absent key | `int` | 0.21-0.92 | 1.9-9.7 | 28 |
|  | string | 0.42-2.0 | 2.7-13 | 33 |
| Find in one of many, 4-64 entries | `int` | 0.91-1.4 | 2.1 |  |
|  | string | 0.90-1.3 | 1.8 |  |
| Iteration | `int` | 0.85-1.6 | 0.99-1.2 | 1.00 |
|  | string | 0.90-1.01 | 0.96-1.04 | 0.86 |
| Copy construction | `int` | 0.52-0.57 | 0.50-0.56 | 0.84 |
|  | string | 0.83-1.01 | 0.95-0.98 | 0.98 |
| Fill by single insertions | `int` | 0.37-0.49 | 0.35-0.91 | 2.0 |
|  | string | 0.71-0.80 | 0.87-1.7 | 2.7 |
| Erase an entry and insert it again | `int` | 0.41-0.46 | 0.53-1.4 | 3.0 |
|  | string | 0.85-1.03 | 1.2-2.0 | 2.5 |

- Every run takes other entries or other random keys, the worst case for the CPU's branch prediction. Until 2026-12-27, most cases repeated one set of entries, which the CPU learns: the figures under Improvements were measured that way.
  - What it learned, as the time with different sets over the time with equally many copies of one set (MSVC, i5-12600K, `int`, a separate program):

    | Case | `flat_map`: 16 | 128 | 1000 | `std::map`: 16 | 128 | 1000 |
    |---|---|---|---|---|---|---|
    | Fill by single insertions | 1.3 | 1.6 | 1.4 | 1.6 | 2.0 | 1.6 |
    | Fill from a range | 1.7 | 2.1 | 2.6 | 1.5 | 2.0 | 1.5 |
    | Merge as many new keys | 1.6 | 2.9 | 3.4 | 2.7 | 3.4 | 1.6 |
    | `erase_if`, a random half | 1.3 | 1.1 | 1.0 | 1.7 | 2.2 | 2.0 |
    | Erase an entry and insert it again | 1.5 | 1.4 | 1.0 | 1.6 | 2.2 | 1.1 |

  - Strings of 16 and 128 entries: 1.1-1.5 for `flat_map`, 1.2-1.9 for `std::map`.
- `erase_if` against `std::map`: 28-43x faster for `int` when a random half goes, 11-18x for every 8th entry; 1.4-1.8x for strings.
- `flat_set` against `std::set`: the same picture. Filling from a range is relatively faster (2.2-6.4x for `int`, 1.3-1.6x for strings), and so is erasing and inserting for `int` (2.3-3.4x up to 256 entries).
- Iterating a `flat_map` of 32 or 64 `int` entries takes about 0.3 ns per entry in some builds and 0.45 in others, although the compiled loop is the same. The table has the faster figure.
- The unsorted vector is faster for an absent `int` key up to 16 entries, for a string key up to 2 to 4, for insertions of `int` up to 256 entries, and for erasing and inserting `int` up to 64.
- Suits:
  - data that is mostly iterated or copied, at any size
  - many small containers
  - lookups in small containers: level with `std::unordered_map` up to about 64 `int` entries (0.55-2.3x), faster up to 8 string entries (1.6-2.8x)
  - lookups wherever the order of the keys is needed: 2.9-5.4x faster than `std::map` for `int`, 1.1-1.3x for strings
  - containers that change one entry at a time, up to about 1000 `int` or 32 string entries
- Does not suit:
  - large containers that keep changing one entry at a time
  - filling with strings by single insertions: use a range or a batch
  - lookups alone in larger containers: `std::unordered_map` finds an `int` 1.1-2.2x faster from 128 entries, a string 1.2-2.7x faster from 16

### Improvements

- **Batch sort and merge by the comparator alone** (2026-12)
  - Slow: sorting and merging also compared keys with `==`.
  - Fix: a stable sort, and a merge that uses the comparator only.
  - `flat_map`: filling from a range 1.1-1.5x faster from 32 entries, a range into a filled map 1.15-1.4x from 128.
- **No `try` block for types whose move can't throw** (2026-12)
  - Slow: MSVC doesn't inline a function that has a `try` block, not even with `__forceinline`. Every `erase` made one more call, with its arguments in memory.
  - Fix: `move_entries()`, `insert_key()` and `append_key()` have the block only for the types that need it.
  - Erasing and inserting in `flat_set<int>`: 1.2x faster at 16 entries, nothing from 64 up. Strings and `flat_map`: no clear change.
- **Shared base class of `flat_map` and `flat_set`** (2026-12): no clear change, after two corrections. Under MSVC, code moved one function deeper can lose its inlining.
  - `erase_if` on strings, every 8th entry: 0.77-0.83x while the move assignment of `std::string` was a call. `FORCE_INLINE_CALLS` in `move_entry()` restores it, but is commented out: with it, MSVC crashes on `QByteArray` under `/GL`.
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

- **Search without a jump on the comparison, for scalar keys** (2026-12): numbers, enumerations and pointers under a standard comparator
  - Slow: `std::lower_bound` under MSVC jumps on the result of every key comparison. clang-cl compiles it to conditional moves, with a number of steps that depends on the key: its `int` lookup was 1.8-5.4x faster than MSVC's.
  - Fix: `first += before ? half : 0`, with a number of steps that depends on the size alone. Every compiler and target must compile the selection to a conditional move: see "The selection step".
  - Measured in an experiment outside the repository: `find()` picked its search by the comparator type, so every variant ran in one binary. The lookup cases with 2 to 1'000'000 entries, MSVC 19.52 and clang-cl 22.1.3, two interleaved passes, the faster one.
  - MSVC: 2.3-5.4x faster for a present key, 1.8-4.7x for an absent one from 8 entries, 1.3-2.6x in one of many.
  - clang-cl compiles the ternary, and a mask in its place, back to a jump: 0.21-0.56x. With `UNPREDICTABLE` on the condition it keeps the conditional move: 1.1-2.3x faster.
  - ARM64: GCC's `std::lower_bound` jumps on every comparison there too, Clang's does not. See "Lookups on ARM64".
  - Cost: a lookup in one of many maps of one entry, 0.76-0.79x: the value's address waits for the key. Judged not to matter; the benchmark has no such size.
  - Not for strings: 0.87-1.03x up to 1000 entries under MSVC, 0.70-0.84x above, 0.63-0.69x in one of many. With a jump the CPU starts on a guessed next key before the comparison ends; with a conditional move the next key's address waits for the whole comparison. Under clang-cl the same source runs either way, by the hint: for strings the conditional move is up to 1.5x slower.
  - Rejected: a mask in place of the ternary. MSVC: 5-15% slower from 8 entries.
  - Rejected: counting the keys smaller than the searched one, in maps of up to 8, 16 or 32 entries. No faster at any size, 1.6x slower at 16 entries and 2.2x at 32; MSVC does not vectorize the loop.
  - Rejected: binary search down to 8 keys, then the count: 0.8-1.1x of the search above.
  - Rejected: the search on the result of `<=>`, in use for small classes. A figure is the time of the search in use over its time.
    - MSVC: 0.34-0.54x for a present key, 0.66-0.70x in one of many; for an absent key 1.1-2.1x up to 16 entries and 0.75-0.87x from 32. With the early exit: 0.46-0.85x for a present key.
    - clang-cl: 0.96-1.25x for a present key, 1.04-2.0x for an absent one; with the early exit 0.44-0.95x for a present key.
- **Three-way search, for keys that are not trivially copyable** (2026-12): under a standard comparator, when `<=>` of the key and the argument gives a strong or weak ordering
  - Slow: `find()` compared once more after the search, to tell a present key from the next larger one.
  - Fix: one `<=>` per step. The search for an argument of the key's own type returns at the first equal key; for another type it goes on to the first of the keys it matches.
  - The same experiment, with strings. With the early exit: MSVC 1.23-1.63x faster for a present key and 1.02-1.42x for an absent one, clang-cl 1.04-1.55x and 1.00-1.24x.
  - Without it: MSVC 1.05-1.38x for a present key, 1.02-1.42x for an absent one, 1.14-1.17x in one of many. clang-cl: 1.01-1.24x up to 64 entries, 0.89-1.01x above, where two runs of the unchanged search differ by up to 1.1x.
  - The loop must select the next position with a jump, see the previous entry. Each compiler turns one shape of the early-exit loop into conditional moves on the position, and that shape loses on large maps:
    - first and last index: MSVC moves conditionally (0.84-0.87x for a present key at 1'000'000 entries, 0.72-0.88x for an absent one from 100'000); clang-cl jumps (1.07-1.59x present at every size, 0.94-1.28x absent).
    - first index and count, the shape in use: MSVC jumps; clang-cl moves conditionally (0.83x present and 0.72x absent at 1'000'000) unless the less-than branch is `[[likely]]`. MSVC's choice ignores the attribute.
  - Against the other three-way loops, the one in use is within 0.9-1.06x at every size, and two builds of the same loop differ that much. One pattern holds across sizes: under clang-cl, the first-and-last loop with the early exit is about 5% faster for a present key at 8 to 256 entries.
- **Search on `<=>` for more class keys** (2026-12): under a standard comparator, when `<=>` of the key and the argument gives a strong or weak ordering
  - Slow: these keys were searched with `std::lower_bound` and one more comparison after it.
  - Fix: ranges, such as `std::string_view`, take the jumping loop of the previous entry. Other keys that are expected to compare quickly take the search without a jump, on the result of `<=>` and with no comparison after it, if the argument is such a type too: see `compares_quickly()`. Larger keys that are copied trivially and are not ranges keep `std::lower_bound`.
  - Measured in the experiment above. Five key shapes, 2 to 1'000'000 entries, the fastest sample of two passes. A figure is the time of `std::lower_bound` over the variant's, for a present key / an absent one.
  - The searches: the three-way loop that jumps, with the early exit; without a jump on `<` (in use for scalars); without a jump on the result of `<=>`; the latter with the early exit.

  | Key | Search | MSVC | clang-cl |
  |---|---|---|---|
  | Struct of one `int` | jump, `<=>`, early exit | 1.02-1.50 / 0.91-1.02 | 0.23-1.33 / 0.19-0.90 |
  | | no jump, `<` | 0.97-2.1 / 0.93-3.5 | 1.07-2.5 / 0.94-1.6 |
  | | no jump, `<=>` | 1.09-2.1 / 1.9-3.9 | 1.2-2.9 / 1.2-3.0 |
  | | no jump, `<=>`, early exit | 1.4-3.0 / 2.4-5.1 | 0.43-1.2 / 1.3-3.1 |
  | Struct of two `int` | jump, `<=>`, early exit | 1.1-1.5 / 0.96-1.2 | 1.00-1.9 / 0.85-1.3 |
  | | no jump, `<` | 1.05-2.2 / 1.07-3.7 | 1.5-3.0 / 0.90-2.8 |
  | | no jump, `<=>` | 1.3-2.4 / 1.6-4.6 | 1.2-1.6 / 0.98-5.5 |
  | | no jump, `<=>`, early exit | 1.3-2.5 / 1.6-4.4 | 1.2-1.7 / 0.82-4.4 |
  | Struct of two `uint64_t` | jump, `<=>`, early exit | 1.02-1.4 / 0.89-1.06 | 0.98-1.6 / 0.89-1.2 |
  | | no jump, `<` | 1.09-2.1 / 1.00-2.6 | 1.5-2.7 / 0.82-2.7 |
  | | no jump, `<=>` | 1.4-2.1 / 1.4-3.4 | 1.2-2.5 / 1.4-4.2 |
  | | no jump, `<=>`, early exit | 1.3-2.4 / 1.5-3.7 | 1.3-2.3 / 1.3-3.3 |
  | `std::array<char, 16>` | jump, `<=>`, early exit | 1.03-1.5 / 1.00-1.2 | 1.02-1.6 / 0.96-1.1 |
  | | no jump, `<` | 0.83-1.2 / 0.75-1.5 | 0.92-1.09 / 0.87-0.99 |
  | | no jump, `<=>` | 0.96-1.4 / 1.1-2.3 | 0.94-1.3 / 0.88-2.6 |
  | | no jump, `<=>`, early exit | 1.1-1.9 / 1.3-2.4 | 1.03-1.8 / 1.3-2.5 |
  | `std::string_view` | jump, `<=>`, early exit | 1.2-1.7 / 1.1-1.4 | 1.06-1.5 / 1.02-1.2 |
  | | no jump, `<` | 0.73-1.02 / 0.72-1.02 | 0.75-0.93 / 0.72-0.88 |
  | | no jump, `<=>` | 0.82-1.4 / 0.84-1.8 | 0.76-1.3 / 0.79-1.9 |
  | | no jump, `<=>`, early exit | 0.90-1.7 / 0.81-2.1 | 0.91-1.5 / 0.80-2.1 |

  - The code in use, measured again after the change against a comparator that keeps `std::lower_bound`, the same way. The "flat keys" cases of the benchmark make this comparison for most of these keys, and for `int`, `std::shared_ptr` and `std::string`, with up to 10'000 entries:

  | Key | MSVC | clang-cl |
  |---|---|---|
  | Struct of one `int` | 1.00-2.1 / 2.0-3.9 | 1.03-2.3 / 1.2-3.7 |
  | Struct of two `int` | 1.2-2.3 / 1.6-4.9 | 1.05-1.5 / 1.1-4.6 |
  | Struct of two `uint64_t` | 0.95-2.1 / 1.4-3.3 | 1.2-2.4 / 1.4-4.4 |
  | `std::array<char, 16>` | 1.03-1.4 / 0.99-1.2 | 1.03-1.5 / 0.99-1.2 |
  | `std::string_view` | 1.1-1.8 / 1.07-1.3 | 1.04-1.6 / 0.95-1.2 |

  - Only the search without a jump on the result of `<=>`, without the early exit, stays at 0.98x or above for every struct under both compilers.
  - The jumping loop makes the struct of one `int` 2-5x slower under clang-cl, which compiles `std::lower_bound` for it to conditional moves. A repeat of the run gave the same figures within 10%.
  - `std::string_view` gains only from the jumping loop; the searches without a jump lose up to 1.4x on large maps.
  - `std::array<char, 16>` gains most from the early exit without a jump. The jumping loop, which it takes as a range, is at 0.96x or above.
  - Listings: the jumping loop is one compare and a jump on its result per step for the struct of one `int`, under both compilers. MSVC computes that struct's `<` from the result of its defaulted `<=>`, with a jump on equality in every step.
  - What decides between a jump and no jump is the length of one comparison, not whether it follows a pointer. Measured the same way, `int` values, 4 to 1'000'000 entries. A figure is the time of the jumping loop over that of the search without a jump, for a present key / an absent one:

  | Key | MSVC | clang-cl |
  |---|---|---|
  | Struct of one `int` | 0.70-1.8 / 2.1-4.0 | 2.4-5.2 / 2.7-7.2 |
  | Struct of a pointer that compares the `int` behind it | 0.96-1.6 / 1.4-2.6 | 1.6-4.2 / 1.8-4.7 |
  | `std::array<char, 40>`, the first 32 the same in every key | 0.77-1.07 / 0.99-1.5 | 0.65-0.94 / 0.92-1.09 |
  | `std::string_view`, 39 characters, the first 31 the same | 0.67-0.79 / 0.76-1.03 | 0.65-0.91 / 0.72-1.07 |
  | Struct of eight `uint64_t`, the first one differs | 0.81-1.8 / 1.9-3.6 | 0.89-1.05 / 1.01-1.2 |
  | `std::tuple<int, int>` | 1.03-1.6 / 1.3-3.4 | 1.10-1.4 / 1.2-2.2 |

  - Small keys that are not copied trivially, by the same figure, the values of the key's type, 2 to 1'000'000 entries:

  | Key | MSVC | clang-cl |
  |---|---|---|
  | `std::shared_ptr` | 0.89-1.8 / 1.8-3.0 | 1.8-4.0 / 1.9-5.1 |
  | `std::tuple<int, int>` | 0.89-1.8 / 1.3-3.8 | 0.61-1.25 / 1.07-3.4 |
  | A handle that compares the string behind its pointer | 0.57-0.83 / 0.63-1.5 | 0.56-0.80 / 0.63-1.6 |

  - `std::tuple` under clang-cl lost for a present key, mostly up to 32 entries, in the second table only. Not explained.
  - The type does not show how long a comparison takes. Rejected: no jump for every small key that is not a range, for the sake of the handle above.
  - Misjudged: a small owner of a number, such as a file descriptor, takes the jumping loop. A small class that is copied trivially and compares text, such as `std::type_index`, takes the search without a jump: at 1'000'000 entries that was up to 1.3x slower than `std::lower_bound` for `std::string_view`, and 1.6x for the handle above, which follows one more pointer.

### The selection step

`advance_without_jump()` moves the search to its next position. Each compiler decides for itself between a jump and a conditional move, by the form of the source, the type of the key, the target and the optimization level; `UNPREDICTABLE` is a hint and no guarantee. Listings, 2026-12, for `int`, `double`, `float`, `unsigned char` and a 16-byte struct compared by its pointer; GCC and MSVC with the key types of `tests/codegen/flat_map_search.cpp` too, in the header itself. An empty cell: not checked.

| Form | GCC 14, ARM64 | GCC 14, x86-64 | Clang 22, ARM64 Linux, `-O3` | Clang 22, x86-64 | MSVC 19.52 |
|---|---|---|---|---|---|
| 1. `first += before ? half : 0`, no hint | jump for `std::pair` at `-O3` | jump, but for structs of two members | jump | jump | no jump |
| 2. The same with the hint | jump for `std::pair` at `-O3` | as 1 | jump | no jump | no jump |
| 3. `first = before ? first + half : first`, hint | jump for keys of two members | | jump | no jump | jump for `std::pair` and `std::tuple` |
| 4. `if (before) first += half`, hint | jump for keys of two members | jump | jump for `float` and `double` | no jump | jump for `std::pair` and `std::tuple` |
| 5. `half * before` | jump for `std::pair` at `-O3`, 2 instructions longer | as 6 | jump | jump | |
| 6. A mask: `(0 - before) & half` | no jump, key types above only | jump for `std::pair` at `-O3` | jump | jump | 5-15% slower than 1 |
| 7. An array of both positions | no jump, key types above only | no jump, 3-5 instructions longer than 6 | jump | jump | |
| 8. `half` made opaque with an empty `asm`, then selected | jump for `float` and `double` | | jump for `float` and `double` | no jump | |
| 9. The mask made opaque | no jump, 2 instructions longer | no jump, up to 3 longer than 6 | no jump, 2 longer | no jump, longer | |
| 10. `before` made opaque, then 2 | no jump, 2 instructions longer | no jump, 1-2 longer than 6 for numbers, up to 6 shorter for keys of two members | | | |
| 11. The next position made opaque, then selected | jump for keys of two members and some others | the same, and for `float` and `double` | no jump | no jump | |

In use: 6 for scalar keys and 10 for class keys with GCC on x86-64, 11 with Clang on ARM64, 2 with all others.

- Clang for ARM64 has no jump at `-O2` for any form, and none at `-O3` when it targets an Apple M1. Apple's own compiler is not checked.
- `unsigned char` keys have no jump in any form on ARM64.
- Clang 20 on x86-64 Linux has no jump with form 2 either.
- `scripts/check_search_codegen.py` finds such jumps. Run it with every compiler after a change to `advance_without_jump()` or to a loop that calls it: `check_search_codegen.py g++ clang++`, or `cl clang-cl` in a Visual Studio command prompt. It compiles `tests/codegen/flat_map_search.cpp`, which has a function for each kind of key, at `-O2` and `-O3`. CI runs it on Linux and macOS.
  - Tried on known cases: it reports the ternary under Clang on ARM64, the `if` statement under MSVC, and the missing hint under clang-cl, and nothing for the code in use.
  - A new kind of key that is searched without a jump needs a line in `flat_map_search.cpp`.
  - It names one known jump and does not fail for it: `std::pair` keys under GCC on ARM64 at `-O3`, see "Open leads".
- Check and time the header itself. A copy of the loop in an experiment got a jump where the header had none, under the same compiler and options.

### Lookups on ARM64

Raspberry Pi 4 (Cortex-A72, 1.8 GHz), GCC 14.2 and Clang 22.1.8, 2026-12. `find()` against a comparator that keeps `std::lower_bound`, `int` values, 4 to 100'000 entries, pinned to one core, two interleaved passes, the fastest of 15 samples in each. A figure is the time before over the time now, for a present key / an absent one:

| Key | GCC `-O3` | Clang `-O3` | Clang `-O2` |
|---|---|---|---|
| `int` | 1.15-2.5 / 0.76-2.2 | 1.15-2.2 / 0.92-1.6 | 1.04-1.5 / 0.83-1.5 |
| Struct of one `int` | 1.2-2.9 / 1.3-2.4 | 1.2-2.3 / 1.2-2.4 | 1.1-2.1 / 1.01-1.6 |
| Struct of two `int` | 1.1-2.0 / 1.2-2.4 | 1.02-2.0 / 1.08-2.1 | 1.03-1.1 / 1.03-2.3 |
| `std::shared_ptr` | 1.3-3.1 / 1.3-2.5 | 1.2-2.3 / 1.3-1.9 | 1.2-2.1 / 1.2-2.2 |
| `std::string_view` | 1.1-1.4 / 1.01-1.1 | 1.1-1.4 / 1.02-1.2 | 1.1-1.7 / 1.00-1.4 |
| `std::string` | 1.09-1.5 / 0.99-1.1 | 1.1-1.4 / 1.02-1.1 | 1.1-1.8 / 1.01-1.4 |

- **Clang at `-O3` needs a selection of its own.** The ternary used elsewhere became a jump there, and the search was slower than `std::lower_bound`, which Clang compiles to conditional selects: 0.53-0.95x for a present key and 0.56-1.4x for an absent one, for `int`, the struct of one `int` and `std::shared_ptr`.
  - With the next position made opaque, see "The selection step": 1.2-3.1x faster than the ternary for a present key of these types, 0.92-2.9x for an absent one, 1.00-1.2x for the struct of two `int`. Timed interleaved with the ternary.
- An absent `int` key in a map of 4 entries: 0.76x with GCC, 0.83-0.92x with Clang. MSVC gains nothing at that size either, see "Open leads".
- The jumping loop is compiled to conditional selects by Clang, with `[[likely]]` in place. That costs nothing here: a jump forced with an empty `asm` statement was 0-5% slower at every size, and the first-and-last loop took the same time within 3%.

### Lookups with GCC on x86-64

GCC 14.2 at `-O3` in a virtual machine with Ubuntu 24.04 on an i5-12600KF, limited to the P-cores, 2026-12. The "flat keys" cases of the benchmark, 2 to 10'000 entries, pinned to one core, the forms interleaved, two passes, the fastest of 15 samples in each. The passes read within 1.10x in 90% of the cases. A figure is the time of `std::lower_bound` over that of the search with this form of the selection step, for a present key / an absent one:

| Key | 2, the ternary | 6, the mask | 10, `before` opaque |
|---|---|---|---|
| `int` | 0.83-1.5 / 0.97-1.5 | **3.2-5.7 / 0.84-5.1** | 3.2-4.5 / 0.95-4.2 |
| Struct of one `int` | 0.75-1.05 / 0.67-0.98 | 2.8-5.5 / 1.7-5.0 | **2.6-4.1 / 1.7-3.6** |
| `std::shared_ptr` | 0.69-1.09 / 0.79-1.7 | 3.1-5.6 / 1.7-5.1 | **2.8-4.9 / 1.6-4.0** |
| Struct of two `int` | 0.93-1.6 / 1.2-2.7 | 1.02-1.5 / 1.09-2.7 | **0.97-1.6 / 1.2-2.7** |

- Bold: in use. The ternary is compiled to a jump for all of these but the struct of two `int`.
- Class keys do not take the mask: the struct of two `int` would be up to 13% slower than with the ternary, and `std::pair` gets a jump. With `before` opaque that struct is level with the ternary, within 7-9% either way.
- An absent `int` key in a map of 4 entries is the one case below `std::lower_bound` by more than that: 0.84x, see "Open leads".
- `std::string_view` and `std::string` do not use the selection step: 1.07-1.5x / 0.97-1.2x.
- The cores matter. An earlier run in the same virtual machine, before it was limited to the P-cores, was presumably on the E-cores: `int` 2.2-3.9x / 1.2-3.8x with the mask, and the struct of two `int` up to 11% slower with `before` opaque than with the ternary. To see which cores a virtual machine runs on, measure the size of the L1 data cache: 48 KB on a P-core, 32 KB on an E-core.
- Not timed: `std::pair`, `std::tuple`, and more than 10'000 entries.

### Working on the searches

- The code, in `flat_map.hpp`:
  - `ComparesInRegisters`, `ThreeWaySearchWithoutJumps` and `ThreeWaySearchWithJumps` choose the search by the key, the argument and the comparator; `compares_quickly()` is the guess behind the last two.
  - `position_of_key()` has the searches on `<=>`. It serves `find()`, `find_value()`, `contains()`, `at()` and the insertion of a single key; also `count()`, `equal_range()` and `erase()` by a key of the container's own type.
  - `lower_bound_index()` has the search for scalar keys, and `std::lower_bound` for all others. It serves `lower_bound()` for every key, and `position_of_key()` for the keys without a search on `<=>`.
  - A debug build compares every result of a search on `<=>` with `lower_bound_index()`. So `lower_bound_index()` must not come to use that search for the same keys.
- Compare variants in one binary: separate builds of the same loop differ by up to 1.1x. The experiments chose the variant by the type of the comparator, in a copy of the header:
  - `template <int Variant> struct tagged_less : std::less<> {};` and a variable template `search_variant<Compare>`, 0 by default and specialized for `tagged_less`; `if constexpr` on it in `position_of_key()`. A variant is then a `flat_map<Key, Mapped, tagged_less<N>>`.
  - A type derived from `std::less<>` is not a standard comparator for `flat_map`, so without a variant it gets `std::lower_bound`: `by_comparator` in the benchmark works that way.
- The benchmark's "flat keys" cases compare the search in use with `std::lower_bound`, up to 10'000 entries. The experiments went up to 1'000'000, where some variants that won in small maps lost: add 100'000 and 1'000'000 to `elementCounts` and raise `maxElementCount` for such a run.
- Measure a present and an absent key, small and large maps, MSVC and clang-cl on x86, GCC at `-O3` on x86-64, GCC and Clang at `-O3` on ARM64. Variants have won under one compiler and lost by 2-5x under another.
- A variant is worth having when it is not slower than the search in use, beyond the noise, for any kind of key it would serve.
- Code placement matters little (2026-12). The slowest of 16 positions within a cache line over the fastest, with `tests/codegen/loop_placement.cpp`:
  - `find()` and `lower_bound()` on `int`: at most 1.03 with clang-cl 22 on the i5-12600K, 1.02 with Clang 22 on the Pi. `find()` on strings: 1.14-1.33 and 1.05.
  - `erase_if()` on `int`: 1.00 on the i5-12600K, 1.01 on the Pi. `insert_sorted()` on `int`: 1.01-1.02 and 1.01-1.13. In one of two builds on the Pi, `insert_sorted()` had one slow position in every run, so the address beyond the cache line matters too.
- `tests/test-app/flat_map_tests.cpp` checks which search each kind of key gets, and `find()`, `contains()` and `lower_bound()` for every place in maps of various sizes up to 1000 entries.

### Open leads

Each is independent of the others. The figures are explained in the entries above.

- **Absent `int` keys in maps of about 4 entries.** The one size where the search in use gains nothing under MSVC (4.4-4.8 ns against 4.7-5.0) and loses on ARM64 (0.76x with GCC, 0.83-0.92x with Clang) and with GCC on x86-64 (0.84x).
  - The search on the result of `<=>` takes 2.1 ns there under MSVC. It compares nothing after the search, so the comparison in `matches_at()` is the suspect: not verified.
  - Idea: tell a present key inside the search for scalars. When the last step finds that `*first` is not before the key, one more `<` on `*first` is enough: no bounds check, and no second load of the key. When it is before the key, so are all keys, and there is nothing to find.
  - It must stay `<` and not become `==`: they disagree on NaN.
- **A shorter loop for small classes under MSVC 19.52.** With an `if` statement in `advance_without_jump()`, a step takes 9 instructions in place of 15 for a struct of one `int`, 15 in place of 21 for one of two, 11 in place of 18 for `std::shared_ptr`. Not timed. MSVC 14.44 gains nothing.
  - `std::pair` and `std::tuple` get a jump with that form and must keep the ternary.
- **Structs larger than two pointers** keep `std::lower_bound`. For the struct of eight `uint64_t` above, the search without a jump takes 0.50-0.94x its time for a present key and 0.28-0.51x for an absent one under MSVC, 0.91-1.03x and 0.73-1.05x under clang-cl.
  - Not measured: keys that differ in a later member only. Many equal members make a long comparison, which favors a jump.
  - Next step: measure 24 to 64 bytes, with the first and with a later member deciding. If both gain, raise the limit in `compares_quickly()`.
- **`lower_bound()` for class keys** still uses `std::lower_bound`, though `position_of_key()` finds the same place faster.
  - `lower_bound_index()` must stay as it is for the debug check, see "Working on the searches": change the public `lower_bound()` functions of `flat_map` and `flat_set` instead.
- **`upper_bound()`, and merges of a few entries,** use the standard algorithms (`upper_bound_index()`, `lower_bound_index_from()`).
  - Idea for scalar keys: the loop of `lower_bound_index()` with the condition `!(key < stored)` gives the upper bound, and the same loop can finish the search after the doubling steps of a merge.
  - No benchmark covers `upper_bound()` yet.
- **`std::array` keys of up to 16 bytes** take the jumping loop, as all ranges do. The search without a jump and with the early exit was the fastest for `std::array<char, 16>`: 1.1-1.9x / 1.3-2.4x under MSVC against 1.03-1.5x / 1.00-1.2x for the loop in use.
  - It would be a third loop on `<=>`, for arrays of scalars only. Decide first whether the gain is worth the code.
- **`std::pair` keys under GCC on ARM64 at `-O3`** get a jump on the order. `std::tuple` and structs of two members do not. Not timed, but no step back: GCC's `std::lower_bound` jumps there too.
  - The forms without that jump, a mask or `before` made opaque, take 10 instructions a step in place of 8 for numbers. They would need to be for such keys only.
  - When it is solved, remove the entry from `KNOWN_JUMPS_OF_GCC_ON_ARM64` in `scripts/check_search_codegen.py`.
- **Structs of one number and smart pointers under GCC on x86-64** would be up to 1.4x faster still with the mask, see "Lookups with GCC on x86-64".
  - It needs a way to tell them from keys of two members: the mask makes the struct of two `int` up to 13% slower, and `std::pair` gets a jump.
- **Hash maps with open addressing** are not in the comparison: `boost::unordered_flat_map` and `ankerl::unordered_dense` are both in `3rdparty`. They are the likelier alternative to `flat_map` than `std::unordered_map` where the order of the keys is not needed.
