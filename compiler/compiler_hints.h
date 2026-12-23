#pragma once

// FORCE_INLINE: inlines the function past the compiler's inlining budget, so that an unrelated change cannot turn a hot inlined function back into a call
#if defined _MSC_VER
#define FORCE_INLINE __forceinline
#else
#define FORCE_INLINE inline __attribute__((always_inline))
#endif

// NO_UNIQUE_ADDRESS: an empty data member takes no space. MSVC ignores the standard attribute, so that the layout of existing types doesn't change
// Not for an empty type with an alignas of its own: MSVC drops the alignment, and optimized code can crash
#if defined _MSC_VER
#define NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#else
#define NO_UNIQUE_ADDRESS [[no_unique_address]]
#endif
