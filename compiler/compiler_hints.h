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

// UNPREDICTABLE(condition): the condition is as often true as false, in no pattern, so selecting on it should compile to a conditional move, not a jump
// MSVC has no such hint and decides by its own rules
// No guarantee: Clang on ARM64 ignores it at -O3, and GCC on x86-64 always, see "The selection step" in container/performance.md
// The cast to bool: both built-ins take a long, which would cut off a wider integer or a fraction
#if defined __clang__
#define UNPREDICTABLE(condition) __builtin_unpredictable(static_cast<bool>(condition))
#elif defined __GNUC__
#define UNPREDICTABLE(condition) __builtin_expect_with_probability(static_cast<bool>(condition), 1, 0.5)
#else
#define UNPREDICTABLE(condition) (condition)
#endif

// ALIGN_LOOP for (...): the loop starts at a cache line, so that a change to the code before it doesn't move it within the line. Costs up to 63 bytes of padding
// Clang 18 and newer on x86-64 only: MSVC and GCC have no such attribute
// Helps few loops: measure one at several addresses first, see "Code placement of the hot loops" in container/performance.md
#if defined __x86_64__ && __has_cpp_attribute(clang::code_align)
#define ALIGN_LOOP [[clang::code_align(64)]]
#else
#define ALIGN_LOOP
#endif
