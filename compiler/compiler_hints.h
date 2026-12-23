#pragma once

// FORCE_INLINE: inlines the function past the compiler's inlining budget, so that an unrelated change cannot turn a hot inlined function back into a call
#if defined _MSC_VER
#define FORCE_INLINE __forceinline
#else
#define FORCE_INLINE inline __attribute__((always_inline))
#endif

// FORCE_INLINE_CALLS { ... }: MSVC inlines every function called in the block, also those that can't be marked, as in the standard library
#if defined _MSC_VER && !defined __clang__
#define FORCE_INLINE_CALLS [[msvc::forceinline_calls]]
#else
#define FORCE_INLINE_CALLS
#endif

// NO_UNIQUE_ADDRESS: an empty data member takes no space. MSVC ignores the standard attribute, so that the layout of existing types doesn't change
// Must be the last member of a class that has a base class: MSVC 14.44 places the member after it at offset 0, over the data of the base
// Not for an empty type with an alignas of its own: MSVC drops the alignment, and optimized code can crash
#if defined _MSC_VER
#define NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#else
#define NO_UNIQUE_ADDRESS [[no_unique_address]]
#endif
