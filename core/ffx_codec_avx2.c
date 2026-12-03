/* FloatFlux - AVX2 build of the frame codec (x86 only).
 * Compiles ffx_codec.c a second time with AVX2 code generation; the normal
 * build selects these entry points at run time when the CPU supports AVX2.
 * On other architectures this file is empty. */
#if (defined(__x86_64__) || defined(_M_X64) || defined(__i386__) || defined(_M_IX86)) && !defined(_M_ARM64EC) && !defined(FFX_NO_AVX2)
/* system headers first, so the target attribute below only covers our code */
#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <immintrin.h>
#define FFX_AVX2_BUILD 1
#if defined(__clang__)
#pragma clang attribute push(__attribute__((target("avx2"))), apply_to = function)
#elif defined(__GNUC__)
#pragma GCC push_options
#pragma GCC target("avx2")
#endif
#include "ffx_codec.c"
#if defined(__clang__)
#pragma clang attribute pop
#elif defined(__GNUC__)
#pragma GCC pop_options
#endif
#else
typedef int ffx_codec_avx2_empty; /* ISO C forbids an empty translation unit */
#endif
