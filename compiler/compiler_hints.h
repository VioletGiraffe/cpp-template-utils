#pragma once

// FORCE_INLINE: inlines the function past the compiler's inlining budget, so that an unrelated change cannot turn a hot inlined function back into a call
#if defined _MSC_VER
#define FORCE_INLINE __forceinline
#else
#define FORCE_INLINE inline __attribute__((always_inline))
#endif
