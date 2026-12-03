/* FloatFlux - lossless PCM / IEEE float audio codec
 * Internal definitions shared by the frame codec and the container. */
#ifndef FFX_INTERNAL_H
#define FFX_INTERNAL_H

#include <stdint.h>
#include <stddef.h>
#include <string.h>

#if defined(_MSC_VER)
#include <intrin.h>
#define FFX_INLINE static __forceinline
#else
#define FFX_INLINE static inline __attribute__((always_inline))
#endif

#define FFX_MAX_CHANNELS 32
#define FFX_MAX_NN 3

/* Sample representation inside the codec: interleaved int32.
 * - integer PCM: sign-extended sample value
 * - float PCM  : raw IEEE-754 binary32 bit pattern                     */
enum { FFX_SAMPLE_INT = 0, FFX_SAMPLE_FLOAT = 1 };

typedef struct ffx_profile {
    int hp_count;              /* high precision NLMS stages (0..2)          */
    int hp_order[2];
    int hp_mu[2];              /* step size = 2^-mu                          */
    int hp_cross;              /* stereo partner taps in the first stage     */
    int nn_count;              /* long int16 sign-data LMS stages (0..3)     */
    int nn_order[FFX_MAX_NN];  /* multiple of 16                             */
    int nn_frac[FFX_MAX_NN];
} ffx_profile;

#define FFX_LEVELS 5
extern const ffx_profile ffx_profiles[FFX_LEVELS];

typedef struct ffx_frame_cfg {
    int sample_type;   /* FFX_SAMPLE_INT / FFX_SAMPLE_FLOAT */
    int bits;          /* integer bit depth (8..32), 32 for float */
    int channels;
} ffx_frame_cfg;

/* Worst case encoded frame size (verbatim fallback + header). */
size_t ffx_frame_bound(const ffx_frame_cfg *cfg, uint32_t nframes);

/* Encode `nframes` interleaved samples. Returns bytes written (> 0). */
size_t ffx_frame_encode(const ffx_frame_cfg *cfg, int level,
                        const int32_t *in, uint32_t nframes,
                        uint8_t *out, size_t cap);

/* Decode one frame payload. Returns number of sample frames, or -1 on error.
 * `out` must hold max_frames*channels int32. */
long ffx_frame_decode(const ffx_frame_cfg *cfg, const uint8_t *in, size_t len,
                      int32_t *out, uint32_t max_frames);

uint32_t ffx_crc32(uint32_t crc, const void *data, size_t len);

FFX_INLINE void ffx_wr16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
FFX_INLINE void ffx_wr32(uint8_t *p, uint32_t v) { ffx_wr16(p, v); ffx_wr16(p + 2, v >> 16); }
FFX_INLINE void ffx_wr64(uint8_t *p, uint64_t v) { ffx_wr32(p, (uint32_t)v); ffx_wr32(p + 4, (uint32_t)(v >> 32)); }
FFX_INLINE uint32_t ffx_rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
FFX_INLINE uint32_t ffx_rd32(const uint8_t *p) { return ffx_rd16(p) | (ffx_rd16(p + 2) << 16); }
FFX_INLINE uint64_t ffx_rd64(const uint8_t *p) { return (uint64_t)ffx_rd32(p) | ((uint64_t)ffx_rd32(p + 4) << 32); }

FFX_INLINE int ffx_bitlen32(uint32_t v) {
#if defined(_MSC_VER)
    unsigned long i; return _BitScanReverse(&i, v) ? (int)i + 1 : 0;
#else
    return v ? 32 - __builtin_clz(v) : 0;
#endif
}
FFX_INLINE int ffx_ctz32(uint32_t v) {
#if defined(_MSC_VER)
    unsigned long i; _BitScanForward(&i, v); return (int)i;
#else
    return __builtin_ctz(v);
#endif
}

#endif
