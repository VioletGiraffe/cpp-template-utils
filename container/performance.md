# Container performance notes

## chunked_deque

Measured with `tests/test-app/chunked_deque_benchmarks.cpp`; its header has the run command and the element types.
Figures are speedups over the previous state: Release, mean of the fastest third of 15 samples, two interleaved passes.
x86 is MSVC 19.52 on an i5-12600K, pinned to the P-cores; the Pi is a Raspberry Pi 4 with Clang 22, pinned to one core.

### Against std::deque

- libstdc++, Clang 22 on a Raspberry Pi 4 (2026-12): `std::deque` holds 512-byte nodes and leads for `uint64_t` - push_back growth 2.3-3x, copy construction 2.4-8.5x and traversal 1.7-2.8x faster.
- `chunked_deque` leads for large elements and for erasure anywhere in the sequence, and keeps references stable.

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

### Open leads

- MSVC 19.52 on an i5-12600K: random insert and erase from 10'000 elements up run 3-4% slower than with the hot members left to the inliner and a bound-checked iterator fast path, although the `std::advance` walk that dominates both cases is shorter now.
  - Not code placement: 0-48 bytes of nop ahead of the loop move either build by 2-6% and keep the gap.
  - Next step: VTune on the walk.
