# Container performance notes

## chunked_deque

Measured with `tests/test-app/chunked_deque_benchmarks.cpp`; its header has the run command and the element types.
Figures under Improvements are speedups over the previous state. All are from Release builds: 15 samples, two interleaved passes, mean of the fastest third. The lookup, copy and `for_each` entries use the fastest sample instead: the PC was not fully idle.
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
| Insert at an index, 50 elements | 0.19-1.9 | 0.73-1.3 |
| Insert at an index, 10'000 elements | 5.0-61 | 17-32 |
| Erase at an index, 50 elements | 0.63-7.2 | 1.4-3.7 |
| Erase at an index, 10'000 elements | 17-400 | 44-220 |
| `remove_if` / `std::erase_if` of every 8th | 0.50-0.62 for `uint64_t`, 1.1-4.6 for the others | 1.2-5.4 |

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
- **Copy construction by blocks** (2026-12)
  - Slow: a copy pushed the elements one by one.
  - Fix: for trivially copyable types, a block without gaps is copied with `memcpy`. The copy still has no gaps, whatever the source has.
  - x86: `uint64_t` 1.9-4.7x faster, `payload64` 1.5-2.5x, other types unchanged. Pi: 1.4-6.7x, 1.0-2.0x and 1.0-1.2x.
- **`for_each`** (2026-12)
  - Slow: an iterator reloads the block and its mask and tests for a gap at every element.
  - Fix: `for_each` runs a plain loop over a block without gaps, and scans the mask in a register otherwise.
  - x86, against iterating: `uint64_t` 3.0-6.7x faster, the others 1.0-3.9x; after removing 75% at random 3.9-5.1x and 1.0-3.9x. Pi: 0.93-2.7x, with gaps 0.98-2.4x.
  - With gaps, MSVC needs both `tzcnt` in place of `bsf` and the next mask computed before the call. Either alone left `std::function` elements up to 1.7x slower than iterating.
  - Rejected: the same loop order in `remove_if`, 0.75-0.86x for `uint64_t` and `std::function` under MSVC.

### Open leads

- MSVC 19.52 on an i5-12600K: random insert and erase (through `std::next`, not `nth()`) from 10'000 elements up run 3-4% slower than with the hot members left to the inliner and a bound-checked iterator fast path, although the `std::advance` walk that dominates both cases is shorter now.
  - Not code placement: 0-48 bytes of nop ahead of the loop move either build by 2-6% and keep the gap.
  - Next step: VTune on the walk.
