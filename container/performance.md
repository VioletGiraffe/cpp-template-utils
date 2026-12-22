# Container performance notes

## chunked_deque

Measured with `tests/test-app/chunked_deque_benchmarks.cpp`; its header has the run command and the element types.
Figures under Improvements are speedups over the previous state. All are from Release builds: mean of the fastest third of 15 samples, two interleaved passes.
x86 is MSVC 19.52 on an i5-12600K, pinned to the P-cores; the Pi is a Raspberry Pi 4 with Clang 22, pinned to one core.

### Against std::vector and std::deque

x86 with MSVC's standard library (2026-12), best of two passes. A figure is the other container's time over `chunked_deque`'s: above 1, `chunked_deque` is faster.
A range spans the four element types, and the sizes from 50 to 1'000'000 unless the row names some.

| Case | `std::vector` | `std::deque` |
|---|---|---|
| push_back growth | 0.35-2.5 for `uint64_t`, 2.3-5.2 type-erased | 1.8-8.7 |
| push_front growth | - | 1.3-8.8 |
| Push and pop at opposite ends, up to 1000 elements | - | 0.63-1.04 |
| Push and pop at opposite ends, from 10'000 | - | 1.2-3.2 |
| Fill then drain, up to 1000 elements | - | 0.23-2.2 |
| Fill then drain, from 10'000 | - | 1.5-3.1 |
| Traversal | 0.09-0.32 for `uint64_t`, 0.20-1.6 for the others | 0.20-1.3 |
| Traversal after removing 75% at random | 0.02-1.0 | 0.12-0.89 |
| Copy construction | 0.04-0.14 for `uint64_t`, 0.26-1.9 for the others | 1.3-7.8 |
| Random indexed read, 10'000 elements | 0.01-0.04 | 0.02-0.04 |
| Insert at an index, 50 elements | 0.20-2.9 | 0.79-1.9 |
| Insert at an index, 10'000 elements | 5.0-60 | 15-34 |
| Erase at an index, 50 elements | 0.64-7.5 | 1.4-3.8 |
| Erase at an index, 10'000 elements | 14-370 | 41-195 |
| `remove_if` / `std::erase_if` of every 8th | 0.55-0.67 for `uint64_t`, 1.1-4.8 for the others | 1.2-5.9 |

- Suits: edits in the middle of a large sequence, elements that are expensive to move, references that must stay valid.
- Does not suit: data that is mostly read, above all small elements, indexed access, and traversal after heavy erasure.
- "Erase every 8th in one pass" reads up to 1500x, but erases one element at a time: on the other containers `std::erase_if` is the fair comparison.
- clang-cl 22 with the same standard library (2026-12): the same picture, with these differences.
  - `chunked_deque` runs 1.0-2.1x faster than under MSVC in pushes, pops and traversal, most for `payload64`.
  - `std::deque` gains more in small queues: push and pop at opposite ends up to 1000 elements reads 0.30-0.99.
  - `operator[]` and `nth()` take up to 2x longer from 10'000 elements: see Open leads.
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

### Open leads

- x86 Clang without `-mpopcnt` or an `-march` that implies it: `std::popcount` compiles to arithmetic, and `operator[]` and `nth()` count every block on their way with it. MSVC tests the CPU and uses the instruction.
  - `-mpopcnt` makes the indexed read 2.3-3x faster from 10'000 elements (i5-12600K, clang-cl 22), 1.3-1.5x faster than MSVC's.
  - Untried: skipping the count for full blocks, which needs no newer CPU baseline.
- MSVC 19.52 on an i5-12600K: random insert and erase (through `std::next`, not `nth()`) from 10'000 elements up run 3-4% slower than with the hot members left to the inliner and a bound-checked iterator fast path, although the `std::advance` walk that dominates both cases is shorter now.
  - Not code placement: 0-48 bytes of nop ahead of the loop move either build by 2-6% and keep the gap.
  - Next step: VTune on the walk.
