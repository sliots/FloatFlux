/* FloatFlux - frame codec
 *
 * Encoder pipeline for one frame (all channels interleaved):
 *   1. float32 -> integer: every sample is truncated onto a per-block (4096 frames)
 *      power-of-two grid derived from the block's max exponent. The integer part X
 *      is coded losslessly; mantissa bits below the grid ("extra bits") are stored raw.
 *      Integer PCM goes straight to X. Common trailing zero bits are removed per block.
 *   2. Prediction cascade on X (each stage predicts from its own history only):
 *        s1  fixed first-order difference
 *        hp  1-2 normalised LMS stages, int64 fixed point, stereo cross taps
 *        nn  0-3 long sign-data LMS stages on int16 inputs (SIMD)
 *        fin 2-tap sign-sign LMS cleanup
 *   3. Residual (on the block grid) -> adaptive Golomb parameter, unary part and the
 *      top remainder bit coded with an adaptive binary range coder, rest raw.
 * All arithmetic is integer, so the decoder is bit-exact on every platform. */
#include "ffx.h"
#include "ffx_internal.h"
#include "ffx_tables.h"
#include <stdlib.h>
#ifdef FFX_TUNE
#include <stdio.h>
static int T(const char*n,int d){const char*v=getenv(n);return v?atoi(v):d;}
#define TUNE(n,d) ({static int c_=-999; if(c_==-999)c_=T(#n,d); c_;})
#else
#define TUNE(n,d) (d)
#endif

#if defined(__ARM_NEON) || defined(__aarch64__) || defined(_M_ARM64) || defined(_M_ARM64EC)
#include <arm_neon.h>
#define FFX_NEON 1
#elif defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define FFX_SSE2 1
#endif

/* x86: this file is compiled twice. ffx_codec_avx2.c includes it with
 * FFX_AVX2_BUILD and AVX2 code generation enabled; the normal build renames its
 * entry points to *_base and dispatches at run time (see the end of the file).
 * Both builds produce bit-identical output. */
#if defined(FFX_AVX2_BUILD)
#include <immintrin.h>
#define FFX_AVX2 1
#define FFX_SECONDARY 1
#define FFX_ENC_NAME ffx_frame_encode_avx2
#define FFX_DEC_NAME ffx_frame_decode_avx2
#elif defined(FFX_SSE2) && !defined(FFX_NO_AVX2)
#define FFX_DISPATCH 1
#define FFX_ENC_NAME ffx_frame_encode_base
#define FFX_DEC_NAME ffx_frame_decode_base
#else
#define FFX_ENC_NAME ffx_frame_encode
#define FFX_DEC_NAME ffx_frame_decode
#endif

/* ------------------------------------------------------------------ */
/* Profiles                                                            */
/* ------------------------------------------------------------------ */
#ifndef FFX_SECONDARY
const ffx_profile ffx_profiles[FFX_LEVELS] = {
    /* 0 fast    */ { 2, {4, 16}, {6, 4}, 3, 0, {0, 0, 0},        {0, 0, 0} },
    /* 1 normal  */ { 2, {4, 16}, {6, 4}, 3, 1, {32, 0, 0},       {11, 0, 0} },
    /* 2 high    */ { 2, {4, 16}, {6, 4}, 3, 2, {256, 16, 0},     {14, 11, 0} },
    /* 3 extra   */ { 2, {4, 16}, {6, 4}, 3, 2, {256, 16, 0},     {14, 11, 0} },
    /* 4 insane  */ { 2, {4, 16}, {6, 4}, 3, 2, {256, 16, 0},     {14, 11, 0} },
};
#endif

/* ------------------------------------------------------------------ */
/* CRC32                                                               */
/* ------------------------------------------------------------------ */
#ifndef FFX_SECONDARY
uint32_t ffx_crc32(uint32_t crc, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    crc = ~crc;
    while (len >= 8) {
        uint32_t a = crc ^ ffx_rd32(p), b = ffx_rd32(p + 4);
        crc = crc_table[7][a & 0xFF] ^ crc_table[6][(a >> 8) & 0xFF] ^ crc_table[5][(a >> 16) & 0xFF] ^ crc_table[4][a >> 24] ^
              crc_table[3][b & 0xFF] ^ crc_table[2][(b >> 8) & 0xFF] ^ crc_table[1][(b >> 16) & 0xFF] ^ crc_table[0][b >> 24];
        p += 8; len -= 8;
    }
    while (len--) crc = crc_table[0][(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}
#endif

/* ------------------------------------------------------------------ */
/* Raw bit I/O (LSB first)                                             */
/* ------------------------------------------------------------------ */
typedef struct { uint8_t *p, *end; uint64_t acc; int n; int overflow; } bw_t;

FFX_INLINE void bw_put(bw_t *b, uint32_t v, int nbits) {      /* nbits <= 32 */
    if (!nbits) return;
    b->acc |= (uint64_t)(v & (uint32_t)(0xFFFFFFFFu >> (32 - nbits))) << b->n;
    b->n += nbits;
    if (b->n >= 32) {
        if (b->p + 4 <= b->end) { ffx_wr32(b->p, (uint32_t)b->acc); b->p += 4; }
        else b->overflow = 1;
        b->acc >>= 32; b->n -= 32;
    }
}
FFX_INLINE void bw_put64(bw_t *b, uint64_t v, int nbits) {
    if (nbits > 32) { bw_put(b, (uint32_t)v, 32); bw_put(b, (uint32_t)(v >> 32), nbits - 32); }
    else bw_put(b, (uint32_t)v, nbits);
}
static void bw_flush(bw_t *b) {
    while (b->n > 0) {
        if (b->p < b->end) *b->p++ = (uint8_t)b->acc; else b->overflow = 1;
        b->acc >>= 8; b->n -= 8;
    }
    b->n = 0;
}

typedef struct { const uint8_t *p, *end; uint64_t acc; int n; } br_t;
FFX_INLINE void br_refill(br_t *b) {
    if (b->p + 8 <= b->end) {
        uint64_t v = ffx_rd64(b->p);
        b->acc |= v << b->n;
        int take = (63 - b->n) >> 3;
        b->p += take; b->n += take << 3;
    } else {
        while (b->n <= 56) {
            uint64_t v = b->p < b->end ? *b->p++ : 0;
            b->acc |= v << b->n; b->n += 8;
        }
    }
}
FFX_INLINE uint32_t br_get(br_t *b, int nbits) {             /* nbits <= 32 */
    if (!nbits) return 0;
    if (b->n < nbits) br_refill(b);
    uint32_t v = (uint32_t)b->acc & (uint32_t)(0xFFFFFFFFu >> (32 - nbits));
    b->acc >>= nbits; b->n -= nbits;
    return v;
}
FFX_INLINE uint64_t br_get64(br_t *b, int nbits) {
    if (nbits > 32) { uint64_t lo = br_get(b, 32); return lo | ((uint64_t)br_get(b, nbits - 32) << 32); }
    return br_get(b, nbits);
}

/* ------------------------------------------------------------------ */
/* Binary adaptive range coder (carry-less "LZMA style")               */
/* ------------------------------------------------------------------ */
#define PB 12
#define PONE (1u << PB)
typedef uint16_t prob_t;

typedef struct { uint64_t low; uint32_t range; uint8_t cache; uint64_t csize; uint8_t *p, *end; int overflow; } rce_t;
static void rce_init(rce_t *r, uint8_t *p, uint8_t *end) {
    r->low = 0; r->range = 0xFFFFFFFFu; r->cache = 0; r->csize = 1; r->p = p; r->end = end; r->overflow = 0;
}
FFX_INLINE void rce_out(rce_t *r, uint8_t c) { if (r->p < r->end) *r->p++ = c; else r->overflow = 1; }
FFX_INLINE void rce_shift(rce_t *r) {
    if ((uint32_t)r->low < 0xFF000000u || (r->low >> 32) != 0) {
        uint8_t carry = (uint8_t)(r->low >> 32);
        uint8_t c = r->cache;
        do { rce_out(r, (uint8_t)(c + carry)); c = 0xFF; } while (--r->csize);
        r->cache = (uint8_t)(r->low >> 24);
    }
    r->csize++;
    r->low = (r->low & 0x00FFFFFFu) << 8;
}
FFX_INLINE void rce_bit(rce_t *r, prob_t *pr, int bit, int sh) {
    uint32_t bound = (r->range >> PB) * *pr;
    if (!bit) { r->range = bound; *pr += (PONE - *pr) >> sh; }
    else { r->low += bound; r->range -= bound; *pr -= *pr >> sh; }
    if (r->range < (1u << 24)) { r->range <<= 8; rce_shift(r); }
}
static void rce_flush(rce_t *r) { for (int i = 0; i < 5; i++) rce_shift(r); }

typedef struct { uint32_t code, range; const uint8_t *p, *end; } rcd_t;
FFX_INLINE uint8_t rcd_in(rcd_t *r) { return r->p < r->end ? *r->p++ : 0; }
static void rcd_init(rcd_t *r, const uint8_t *p, const uint8_t *end) {
    r->p = p; r->end = end; r->code = 0; r->range = 0xFFFFFFFFu;
    for (int i = 0; i < 5; i++) r->code = (r->code << 8) | rcd_in(r);
}
/* branch-free binary decode (selects instead of jumps) */
FFX_INLINE int rcd_bit(rcd_t *r, prob_t *pr, int sh) {
    uint32_t p = *pr;
    uint32_t bound = (r->range >> PB) * p;
    uint32_t bit = r->code >= bound;
    uint32_t mask = 0u - bit;
    r->code -= bound & mask;
    r->range = (bound & ~mask) | ((r->range - bound) & mask);
    uint32_t up = p + ((PONE - p) >> sh), dn = p - (p >> sh);
    *pr = (prob_t)(bit ? dn : up);
    if (r->range < (1u << 24)) { r->range <<= 8; r->code = (r->code << 8) | rcd_in(r); }
    return (int)bit;
}

/* ------------------------------------------------------------------ */
/* Residual entropy model                                              */
/* ------------------------------------------------------------------ */
#define QMAX 24
#define KCTX 6           /* k = 0..4, >=5 */
#define FCTX 4
#define VCTX 3
#define NCTX (KCTX * FCTX * VCTX)
#define BSH TUNE(BSH,1)
#define ASH TUNE(ASH,4)
#define PSH TUNE(PSH,6)

typedef struct {
    uint64_t A;                 /* running mean of |r| scaled by 2^ASH */
    uint64_t B;                 /* fast running mean scaled by 2^BSH */
    prob_t unary[NCTX][QMAX];
    prob_t rem1[NCTX][2];
} ent_t;

static void ent_reset(ent_t *e) {
    e->A = 16u << ASH;
    e->B = 16u << BSH;
    for (int i = 0; i < NCTX; i++) {
        for (int j = 0; j < QMAX; j++) e->unary[i][j] = PONE / 2;
        e->rem1[i][0] = e->rem1[i][1] = PONE / 2;
    }
}

FFX_INLINE int bitlen64(uint64_t v) {
    return (v >> 32) ? 32 + ffx_bitlen32((uint32_t)(v >> 32)) : ffx_bitlen32((uint32_t)v);
}

FFX_INLINE void ent_param(const ent_t *e, int *k, int *ctx) {
    uint64_t t = (e->A >> ASH) + 1;              /* ~ mean + 1 */
    int bl = bitlen64(t);                         /* >= 1 */
    int kk = bl - TUNE(KOFF,1); if (kk < 0) kk = 0;
    int f = bl >= 3 ? (int)((t >> (bl - 3)) & 3) : (int)((t << (3 - bl)) & 3);
    *k = kk;
    uint64_t a = e->A >> ASH, b = e->B >> BSH;
    int v = TUNE(VC,1) ? (b * 2 > a * 3 ? 2 : b * 3 < a * 2 ? 0 : 1) : 1;
    *ctx = ((kk < KCTX - 1 ? kk : KCTX - 1) * FCTX + f) * VCTX + v;
}

FFX_INLINE void ent_update(ent_t *e, uint64_t m) {
    if (m > (1ull << 40)) m = 1ull << 40;
    e->A += m - (e->A >> ASH);
    e->B += m - (e->B >> BSH);
}

static void put_escape(bw_t *bw, uint64_t v) {
    int l = bitlen64(v);           /* 0..64 */
    bw_put(bw, (uint32_t)l, 7);
    bw_put64(bw, v, l);
}
static uint64_t get_escape(br_t *br) {
    int l = (int)br_get(br, 7);
    if (l > 64) l = 64;
    return br_get64(br, l);
}

FFX_INLINE void ent_encode(ent_t *e, rce_t *rc, bw_t *bw, int64_t r) {
    int k, ctx;
    ent_param(e, &k, &ctx);
    uint64_t m = r < 0 ? (uint64_t)(-r) : (uint64_t)r;
    uint64_t q = m >> k;
    prob_t *u = e->unary[ctx];
    int qi = q < QMAX ? (int)q : QMAX;
    for (int j = 0; j < qi; j++) rce_bit(rc, &u[j], 1, PSH);
    if (qi < QMAX) rce_bit(rc, &u[qi], 0, PSH);
    else put_escape(bw, q - QMAX);
    if (k >= 1) {
        int z = q == 0;
        int b1 = (int)((m >> (k - 1)) & 1);
        rce_bit(rc, &e->rem1[ctx][z], b1, PSH);
        if (k >= 2) bw_put64(bw, m, k - 1);
    }
    if (m) bw_put(bw, r < 0, 1);
    ent_update(e, m);
}

FFX_INLINE int64_t ent_decode(ent_t *e, rcd_t *rc, br_t *br) {
    int k, ctx;
    ent_param(e, &k, &ctx);
    prob_t *u = e->unary[ctx];
    uint64_t q = 0;
    while (q < QMAX && rcd_bit(rc, &u[q], PSH)) q++;
    if (q == QMAX) q += get_escape(br);
    uint64_t m = q << k;
    if (k >= 1) {
        int z = q == 0;
        int b1 = rcd_bit(rc, &e->rem1[ctx][z], PSH);
        m |= (uint64_t)b1 << (k - 1);
        if (k >= 2) m |= br_get64(br, k - 1) & ((1ull << (k - 1)) - 1);
    }
    if (m > ((uint64_t)1 << 62)) m = (uint64_t)1 << 62;   /* only reachable on corrupt input */
    int64_t r = (int64_t)m;
    if (m && br_get(br, 1)) r = -r;
    ent_update(e, m);
    return r;
}

/* ------------------------------------------------------------------ */
/* Stage 3: sign-data NLMS filter on int16 inputs                      */
/* ------------------------------------------------------------------ */
#define NN_WIN 4096

typedef struct {
    int order, frac, shift;
    int16_t *w;           /* weights [order] */
    int16_t *in;          /* history  [NN_WIN + order] */
    int16_t *dm;          /* adaption [NN_WIN + order] */
    int pos;
    int32_t avg;
} nn_t;

FFX_INLINE int16_t sat16(int64_t v) { return v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v; }

static int32_t nn_dot(const int16_t *a, const int16_t *b, int n) {
#if defined(FFX_AVX2)
    __m256i s = _mm256_setzero_si256();
    int i = 0;
    for (; i + 32 <= n; i += 32) {
        s = _mm256_add_epi32(s, _mm256_madd_epi16(_mm256_loadu_si256((const __m256i *)(a + i)), _mm256_loadu_si256((const __m256i *)(b + i))));
        s = _mm256_add_epi32(s, _mm256_madd_epi16(_mm256_loadu_si256((const __m256i *)(a + i + 16)), _mm256_loadu_si256((const __m256i *)(b + i + 16))));
    }
    if (i < n) s = _mm256_add_epi32(s, _mm256_madd_epi16(_mm256_loadu_si256((const __m256i *)(a + i)), _mm256_loadu_si256((const __m256i *)(b + i))));
    __m128i t = _mm_add_epi32(_mm256_castsi256_si128(s), _mm256_extracti128_si256(s, 1));
    t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0x4E));
    t = _mm_add_epi32(t, _mm_shuffle_epi32(t, 0xB1));
    return _mm_cvtsi128_si32(t);
#elif defined(FFX_NEON)
    int32x4_t s0 = vdupq_n_s32(0), s1 = vdupq_n_s32(0);
    for (int i = 0; i < n; i += 16) {
        int16x8_t a0 = vld1q_s16(a + i), b0 = vld1q_s16(b + i);
        int16x8_t a1 = vld1q_s16(a + i + 8), b1 = vld1q_s16(b + i + 8);
        s0 = vmlal_s16(s0, vget_low_s16(a0), vget_low_s16(b0));
        s1 = vmlal_s16(s1, vget_high_s16(a0), vget_high_s16(b0));
        s0 = vmlal_s16(s0, vget_low_s16(a1), vget_low_s16(b1));
        s1 = vmlal_s16(s1, vget_high_s16(a1), vget_high_s16(b1));
    }
    return vaddvq_s32(vaddq_s32(s0, s1));
#elif defined(FFX_SSE2)
    __m128i s = _mm_setzero_si128();
    for (int i = 0; i < n; i += 16) {
        s = _mm_add_epi32(s, _mm_madd_epi16(_mm_loadu_si128((const __m128i *)(a + i)), _mm_loadu_si128((const __m128i *)(b + i))));
        s = _mm_add_epi32(s, _mm_madd_epi16(_mm_loadu_si128((const __m128i *)(a + i + 8)), _mm_loadu_si128((const __m128i *)(b + i + 8))));
    }
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0x4E));
    s = _mm_add_epi32(s, _mm_shuffle_epi32(s, 0xB1));
    return _mm_cvtsi128_si32(s);
#else
    uint32_t s = 0;
    for (int i = 0; i < n; i++) s += (uint32_t)((int32_t)a[i] * (int32_t)b[i]);
    return (int32_t)s;
#endif
}

static void nn_adapt(int16_t *w, const int16_t *d, int dir, int n) {
#if defined(FFX_AVX2)
    if (dir > 0) for (int i = 0; i < n; i += 16) _mm256_storeu_si256((__m256i *)(w + i), _mm256_add_epi16(_mm256_loadu_si256((const __m256i *)(w + i)), _mm256_loadu_si256((const __m256i *)(d + i))));
    else         for (int i = 0; i < n; i += 16) _mm256_storeu_si256((__m256i *)(w + i), _mm256_sub_epi16(_mm256_loadu_si256((const __m256i *)(w + i)), _mm256_loadu_si256((const __m256i *)(d + i))));
#elif defined(FFX_NEON)
    if (dir > 0) for (int i = 0; i < n; i += 8) vst1q_s16(w + i, vaddq_s16(vld1q_s16(w + i), vld1q_s16(d + i)));
    else         for (int i = 0; i < n; i += 8) vst1q_s16(w + i, vsubq_s16(vld1q_s16(w + i), vld1q_s16(d + i)));
#elif defined(FFX_SSE2)
    if (dir > 0) for (int i = 0; i < n; i += 8) _mm_storeu_si128((__m128i *)(w + i), _mm_add_epi16(_mm_loadu_si128((__m128i *)(w + i)), _mm_loadu_si128((const __m128i *)(d + i))));
    else         for (int i = 0; i < n; i += 8) _mm_storeu_si128((__m128i *)(w + i), _mm_sub_epi16(_mm_loadu_si128((__m128i *)(w + i)), _mm_loadu_si128((const __m128i *)(d + i))));
#else
    if (dir > 0) for (int i = 0; i < n; i++) w[i] = (int16_t)(uint16_t)((uint16_t)w[i] + (uint16_t)d[i]);
    else         for (int i = 0; i < n; i++) w[i] = (int16_t)(uint16_t)((uint16_t)w[i] - (uint16_t)d[i]);
#endif
}

static void nn_reset(nn_t *f) {
    memset(f->w, 0, sizeof(int16_t) * f->order);
    memset(f->in, 0, sizeof(int16_t) * (NN_WIN + f->order));
    memset(f->dm, 0, sizeof(int16_t) * (NN_WIN + f->order));
    f->pos = f->order;
    f->avg = 0;
}

FFX_INLINE int64_t nn_predict(nn_t *f) {
    int32_t dot = nn_dot(f->in + f->pos - f->order, f->w, f->order);
    return ((int64_t)dot * ((int64_t)1 << f->shift) + ((int64_t)1 << (f->frac - 1))) >> f->frac;
}

FFX_INLINE void nn_update(nn_t *f, int64_t err, int64_t input) {
    if (err) nn_adapt(f->w, f->dm + f->pos - f->order, err > 0 ? 1 : -1, f->order);
    int16_t v = sat16(input >> f->shift);
    int32_t av = v < 0 ? -(int32_t)v : v;
    int16_t d;
    int M = TUNE(NNMUL,12);
    if (av > f->avg * 3) d = 4*M;
    else if (av > (f->avg * 4) / 3) d = 2*M;
    else if (av > 0) d = M;
    else d = 0;
    if (v < 0) d = (int16_t)-d;
    f->avg += (av - f->avg) / 16;
    int p = f->pos;
    f->in[p] = v;
    f->dm[p] = d;
    f->dm[p - 1] >>= 1;
    f->dm[p - 2] >>= 1;
    f->dm[p - 8] >>= 1;
    if (++f->pos == NN_WIN + f->order) {
        memmove(f->in, f->in + NN_WIN, sizeof(int16_t) * f->order);
        memmove(f->dm, f->dm + NN_WIN, sizeof(int16_t) * f->order);
        f->pos = f->order;
    }
}

/* ------------------------------------------------------------------ */
/* Stage 2: high precision fixed-point NLMS (int64), with stereo taps   */
/* ------------------------------------------------------------------ */
#define HP_MAX 32
#define HP_XMAX 4
#define HP_WF 16

#define HP_WIN 512

typedef struct {
    int n, nx, mu, ush, pos;
    int64_t P;                  /* sum of squares of the n newest inputs */
    int32_t w[HP_MAX + HP_XMAX];
    int32_t hb[HP_WIN + HP_MAX];/* input history; newest at hb[pos] (scaled by ush) */
} hp_t;

static void hp_reset(hp_t *f, int n, int nx, int mu, int ush) {
    memset(f, 0, sizeof(*f));
    if (n > HP_MAX) n = HP_MAX;
    if (nx > HP_XMAX) nx = HP_XMAX;
    f->n = n; f->nx = nx; f->mu = mu; f->ush = ush;
    f->pos = HP_WIN;
}

FFX_INLINE int64_t hp_predict(const hp_t *f, const hp_t *pf) {
    const int32_t *h = f->hb + f->pos;
    int64_t acc = 0;
    for (int i = 0; i < f->n; i++) acc += (int64_t)f->w[i] * h[i];
    if (pf) {
        const int32_t *ph = pf->hb + pf->pos;
        for (int j = 0; j < f->nx; j++) acc += (int64_t)f->w[HP_MAX + j] * ph[j];
    }
    acc = (acc + (1 << (HP_WF - 1))) >> HP_WF;
    return acc * ((int64_t)1 << f->ush);
}

FFX_INLINE int32_t clamp32(int64_t v) { return v > INT32_MAX ? INT32_MAX : v < INT32_MIN ? INT32_MIN : (int32_t)v; }

/* w[i] += round(G * h[i] / 2^S), wrapping int32 (bit-exact on every platform) */
FFX_INLINE void hp_adapt(int32_t *w, const int32_t *h, int n, int32_t G, int S) {
    const int64_t rnd = (int64_t)1 << (S - 1);
    for (int i = 0; i < n; i++)
        w[i] = (int32_t)((uint32_t)w[i] + (uint32_t)(((int64_t)G * h[i] + rnd) >> S));
}

FFX_INLINE void hp_update(hp_t *f, const hp_t *pf, int64_t err, int64_t input) {
    int64_t eu = err >> f->ush;
    int32_t *h = f->hb + f->pos;
    if (eu) {
        const int32_t *ph = pf ? pf->hb + pf->pos : NULL;
        int64_t P = f->P + 64 * f->n + 1;
        if (pf) for (int j = 0; j < f->nx; j++) P += (int64_t)ph[j] * ph[j];
        if (eu > ((int64_t)1 << 40)) eu = (int64_t)1 << 40;
        if (eu < -((int64_t)1 << 40)) eu = -((int64_t)1 << 40);
        int b = bitlen64((uint64_t)P);
        uint32_t t = b >= 8 ? (uint32_t)(P >> (b - 8)) : (uint32_t)(P << (8 - b));
        /* eu = em * 2^ex with |em| < 2^15 */
        uint64_t ae = (uint64_t)(eu < 0 ? -eu : eu);
        int ex = bitlen64(ae) - 15; if (ex < 0) ex = 0;
        int64_t em = eu >> ex;   /* floor; symmetric enough at 15 bits */
        int64_t G = em * (int64_t)hp_rec[t];          /* |G| < 2^31 */
        /* dw_i = G * h_i * 2^-(S),  S = b + 15 + mu - WF - ex */
        int S = b + 15 + f->mu - HP_WF - ex;
        if (S < 1) S = 1;          /* error far above input energy (start-up) */
        if (S > 62) S = 62;
        hp_adapt(f->w, h, f->n, (int32_t)G, S);
        if (pf) hp_adapt(f->w + HP_MAX, ph, f->nx, (int32_t)G, S);
    }
    int32_t v = clamp32(input >> f->ush);
    if (v > (1 << 26)) v = 1 << 26; else if (v < -(1 << 26)) v = -(1 << 26);
    if (f->n) {
        int32_t old = h[f->n - 1];
        f->P += (int64_t)v * v - (int64_t)old * old;
    }
    if (f->pos == 0) {
        memmove(f->hb + HP_WIN + 1, f->hb, sizeof(int32_t) * (HP_MAX - 1));
        f->pos = HP_WIN + 1;
    }
    f->hb[--f->pos] = v;
}

/* ------------------------------------------------------------------ */
/* Final stage: 2-tap sign-sign LMS on the residual (cheap cleanup)     */
/* ------------------------------------------------------------------ */
typedef struct { int32_t w[2]; int64_t h[2]; } fin_t;
FFX_INLINE int64_t fin_predict(const fin_t *f) { return ((int64_t)f->w[0] * f->h[0] + (int64_t)f->w[1] * f->h[1] + 512) >> 10; }
FFX_INLINE void fin_update(fin_t *f, int64_t err, int64_t input) {
    if (err) {
        int se = err > 0 ? 1 : -1;
        f->w[0] += se * ((f->h[0] > 0) - (f->h[0] < 0)) * 2;
        f->w[1] += se * ((f->h[1] > 0) - (f->h[1] < 0)) * 2;
    }
    const int64_t lim = (int64_t)1 << 40;
    f->h[1] = f->h[0]; f->h[0] = input > lim ? lim : input < -lim ? -lim : input;
}

typedef struct chan_state {
    int64_t x_prev;
    int hp_count, nn_count;
    hp_t hp[2];
    nn_t nn[FFX_MAX_NN];
    fin_t fin;
    ent_t ent;
} chan_state;

/* ------------------------------------------------------------------ */
/* Codec working state                                                 */
/* ------------------------------------------------------------------ */
typedef struct {
    chan_state ch[FFX_MAX_CHANNELS];
    int16_t *nnmem;
} codec_t;

FFX_INLINE int partner_of(int ch, int channels) {
    int p = ch ^ 1;
    return p < channels ? p : -1;
}

static int codec_init(codec_t *c, const ffx_profile *pf, int channels, const int *nnsh, const int *hpsh) {
    size_t per = 0;
    for (int i = 0; i < pf->nn_count; i++) per += (size_t)pf->nn_order[i] + 2 * (NN_WIN + (size_t)pf->nn_order[i]);
    c->nnmem = per ? (int16_t *)malloc(sizeof(int16_t) * per * channels + 64) : NULL;
    if (per && !c->nnmem) return -1;
    int16_t *mp = c->nnmem;
    for (int ch = 0; ch < channels; ch++) {
        chan_state *s = &c->ch[ch];
        s->x_prev = 0;
        s->hp_count = pf->hp_count;
        hp_reset(&s->hp[0], pf->hp_order[0], partner_of(ch, channels) >= 0 ? pf->hp_cross : 0, pf->hp_mu[0], hpsh[ch]);
        hp_reset(&s->hp[1], pf->hp_order[1], 0, pf->hp_mu[1], hpsh[ch]);
        memset(&s->fin, 0, sizeof(s->fin));
        s->nn_count = pf->nn_count;
        for (int i = 0; i < pf->nn_count; i++) {
            nn_t *f = &s->nn[i];
            f->order = pf->nn_order[i];
            f->frac = pf->nn_frac[i];
            f->shift = nnsh[ch];
            f->w = mp; mp += f->order;
            f->in = mp; mp += NN_WIN + f->order;
            f->dm = mp; mp += NN_WIN + f->order;
            nn_reset(f);
        }
        ent_reset(&s->ent);
    }
    return 0;
}
static void codec_free(codec_t *c) { free(c->nnmem); c->nnmem = NULL; }

#define S1C TUNE(S1, 32)

/* Total prediction: every stage predicts from its own history only, so the
 * sum is known before the sample. pred[] keeps the per-stage terms. */
typedef struct { int64_t s1, hp[2], nn[FFX_MAX_NN], fin; } preds_t;

FFX_INLINE int64_t chain_predict(chan_state *s, const chan_state *ps, preds_t *pr) {
    /* wrapping sum: well-formed streams never wrap, corrupt ones must not invoke UB */
    uint64_t P = (uint64_t)(pr->s1 = (s->x_prev * S1C) >> 5);
    for (int k = 0; k < s->hp_count; k++) P += (uint64_t)(pr->hp[k] = hp_predict(&s->hp[k], (k == 0 && ps) ? &ps->hp[0] : NULL));
    for (int k = 0; k < s->nn_count; k++) P += (uint64_t)(pr->nn[k] = nn_predict(&s->nn[k]));
    P += (uint64_t)(pr->fin = fin_predict(&s->fin));
    return (int64_t)P;
}

FFX_INLINE int64_t wsub(int64_t a, int64_t b) { return (int64_t)((uint64_t)a - (uint64_t)b); }

FFX_INLINE void chain_update(chan_state *s, const chan_state *ps, const preds_t *pr, int64_t x) {
    int64_t e = wsub(x, pr->s1);
    s->x_prev = x;
    for (int k = 0; k < s->hp_count; k++) {
        int64_t o = wsub(e, pr->hp[k]);
        hp_update(&s->hp[k], (k == 0 && ps) ? &ps->hp[0] : NULL, o, e);
        e = o;
    }
    for (int k = 0; k < s->nn_count; k++) {
        int64_t o = wsub(e, pr->nn[k]);
        nn_update(&s->nn[k], o, e);
        e = o;
    }
    fin_update(&s->fin, wsub(e, pr->fin), e);
}

/* ------------------------------------------------------------------ */
/* Frame layout                                                        */
/* ------------------------------------------------------------------ */
/* Frame payload:
 *   u8 type (0 verbatim, 1 coded, 2 all-zero)
 * coded:
 *   predictor descriptor (see put_desc)
 *   u8 Q0 (frame common grid shift)
 *   float: u8 emax, u8 mz, u8 flags(1=extra bits, 2=exceptions), u8 SB
 *   per channel: u8 nn_shift, u8 hp_shift
 *   per block (FFX_BLOCK frames) per channel: u8 q   [float: then u8 sbs each]
 *   u32 range-coder byte length, range-coder bytes, raw bit stream        */
#define FFX_BLOCK 4096
#define SBS_MAX 7
enum { FT_VERBATIM = 0, FT_CODED = 1, FT_ZERO = 2 };

static int bytes_per_sample(const ffx_frame_cfg *cfg) {
    return cfg->sample_type == FFX_SAMPLE_FLOAT ? 4 : (cfg->bits + 7) / 8;
}

#ifndef FFX_SECONDARY
size_t ffx_frame_bound(const ffx_frame_cfg *cfg, uint32_t nframes) {
    return (size_t)nframes * cfg->channels * bytes_per_sample(cfg) + 64;
}
#endif

static size_t write_verbatim(const ffx_frame_cfg *cfg, const int32_t *in, uint32_t nframes, uint8_t *out) {
    int bps = bytes_per_sample(cfg);
    size_t n = (size_t)nframes * cfg->channels;
    uint8_t *p = out;
    *p++ = FT_VERBATIM;
    for (size_t i = 0; i < n; i++) {
        uint32_t v = (uint32_t)in[i];
        for (int b = 0; b < bps; b++) *p++ = (uint8_t)(v >> (8 * b));
    }
    return (size_t)(p - out);
}

static size_t put_desc(uint8_t *p, const ffx_profile *d) {
    uint8_t *s = p;
    *p++ = (uint8_t)d->hp_count;
    for (int i = 0; i < d->hp_count; i++) { *p++ = (uint8_t)d->hp_order[i]; *p++ = (uint8_t)d->hp_mu[i]; }
    *p++ = (uint8_t)d->hp_cross;
    *p++ = (uint8_t)d->nn_count;
    for (int i = 0; i < d->nn_count; i++) { ffx_wr16(p, (uint32_t)d->nn_order[i]); p += 2; *p++ = (uint8_t)d->nn_frac[i]; }
    return (size_t)(p - s);
}

static long get_desc(const uint8_t *p, const uint8_t *end, ffx_profile *d) {
    const uint8_t *s = p;
    memset(d, 0, sizeof(*d));
    if (p >= end) return -1;
    d->hp_count = *p++;
    if (d->hp_count > 2 || end - p < 2 * d->hp_count + 2) return -1;
    for (int i = 0; i < d->hp_count; i++) {
        d->hp_order[i] = *p++; d->hp_mu[i] = *p++;
        if (d->hp_order[i] < 1 || d->hp_order[i] > HP_MAX || d->hp_mu[i] > 24) return -1;
    }
    d->hp_cross = *p++;
    if (d->hp_cross > HP_XMAX) return -1;
    d->nn_count = *p++;
    if (d->nn_count > FFX_MAX_NN || end - p < 3 * d->nn_count) return -1;
    for (int i = 0; i < d->nn_count; i++) {
        d->nn_order[i] = (int)ffx_rd16(p); p += 2; d->nn_frac[i] = *p++;
        if (d->nn_order[i] < 16 || d->nn_order[i] > 2048 || (d->nn_order[i] & 15) || d->nn_frac[i] < 8 || d->nn_frac[i] > 20) return -1;
    }
    return (long)(p - s);
}

/* float analysis: frame max exponent of finite values (NaN/Inf become exceptions) */
static int float_emax(const int32_t *in, size_t n, int *emax_out) {
    int emax = 0;
    size_t special = 0;
    for (size_t i = 0; i < n; i++) {
        int e = (int)(((uint32_t)in[i] >> 23) & 0xFF);
        if (e == 255) { special++; continue; }
        if (e > emax) emax = e;
    }
    *emax_out = emax;
    return special > n / 4 ? -1 : 0;   /* mostly NaN/Inf: store verbatim */
}

FFX_INLINE uint32_t uabs32(int32_t v) { return v < 0 ? (uint32_t)(-(int64_t)v) : (uint32_t)v; }
/* round(v / 2^q), half up; overflow-free for any v (corrupt streams) */
FFX_INLINE int64_t rshift_round(int64_t v, int q) {
    if (!q) return v;
    uint64_t u = (uint64_t)v;
    uint64_t fl = (u >> q) | (v < 0 ? ~(UINT64_MAX >> q) : 0);   /* arithmetic shift */
    return (int64_t)(fl + ((u >> (q - 1)) & 1));
}

FFX_INLINE void ent_rescale(ent_t *e, int qold, int qnew) {
    if (qnew > qold) { e->A >>= (qnew - qold); e->B >>= (qnew - qold); }
    else if (qnew < qold) {
        int d = qold - qnew; if (d > 20) d = 20;
        if (e->A < (1ull << 40)) e->A <<= d;
        if (e->B < (1ull << 40)) e->B <<= d;
    }
}

/* Analysed frame, shared by all predictor variants */
typedef struct {
    const ffx_frame_cfg *cfg;
    const int32_t *in;
    uint32_t nframes, nblk;
    int isf, has_exc, has_extra, mz, SB, Q0, emax;
    int32_t *x;          /* integer signal on the frame grid (>> Q0) */
    uint8_t *excf;       /* float exception flags */
    uint8_t *qb, *sbsb;  /* per block/channel grid and float block shift */
    int nnsh[FFX_MAX_CHANNELS], hpsh[FFX_MAX_CHANNELS];
} frame_an;

static void an_free(frame_an *a) { free(a->x); free(a->excf); free(a->qb); }

/* returns 0 ok, 1 = all zero, -1 = must be verbatim */
static int analyse(frame_an *a, const ffx_frame_cfg *cfg, const int32_t *in, uint32_t nframes) {
    const int C = cfg->channels;
    const size_t n = (size_t)nframes * C;
    memset(a, 0, sizeof(*a));
    a->cfg = cfg; a->in = in; a->nframes = nframes;
    a->isf = cfg->sample_type == FFX_SAMPLE_FLOAT;
    a->nblk = (nframes + FFX_BLOCK - 1) / FFX_BLOCK;
    const uint32_t nblk = a->nblk;
    { size_t i = 0; while (i < n && in[i] == 0) i++; if (i == n) return 1; }
    if (a->isf && float_emax(in, n, &a->emax) < 0) return -1;

    a->x = (int32_t *)malloc(sizeof(int32_t) * n);
    a->excf = a->isf ? (uint8_t *)calloc(n, 1) : NULL;
    a->qb = (uint8_t *)malloc((size_t)nblk * C * 2);
    if (!a->x || (a->isf && !a->excf) || !a->qb) return -1;
    a->sbsb = a->qb + (size_t)nblk * C;
    int32_t *x = a->x;

    if (a->isf) {
        const int emax = a->emax;
        uint32_t mor = 0;
        int SB = 0;
        for (uint32_t b = 0; b < nblk; b++) {
            uint32_t i0 = b * FFX_BLOCK, i1 = i0 + FFX_BLOCK < nframes ? i0 + FFX_BLOCK : nframes;
            for (int c = 0; c < C; c++) {
                int eb = 0;
                for (uint32_t i = i0; i < i1; i++) {
                    int e = (int)(((uint32_t)in[(size_t)i * C + c] >> 23) & 0xFF);
                    if (e > eb && e != 255) eb = e;
                }
                int sbs = eb ? emax - eb : 0;
                if (sbs > SBS_MAX) sbs = SBS_MAX;
                a->sbsb[(size_t)b * C + c] = (uint8_t)sbs;
                if (sbs > SB) SB = sbs;
            }
        }
        for (uint32_t b = 0; b < nblk; b++) {
            uint32_t i0 = b * FFX_BLOCK, i1 = i0 + FFX_BLOCK < nframes ? i0 + FFX_BLOCK : nframes;
            for (int c = 0; c < C; c++) {
                int sbs = a->sbsb[(size_t)b * C + c];
                int eg = emax - sbs;          /* grid exponent of this block */
                for (uint32_t i = i0; i < i1; i++) {
                    size_t idx = (size_t)i * C + c;
                    uint32_t bits = (uint32_t)in[idx];
                    int e = (int)((bits >> 23) & 0xFF);
                    if (bits == 0) { x[idx] = 0; continue; }
                    if (e == 0 || e == 255 || eg - e >= 24) { x[idx] = 0; a->excf[idx] = 1; a->has_exc = 1; continue; }
                    uint32_t m = (bits & 0x7FFFFF) | 0x800000;
                    int sh = eg - e;
                    if (m & ((1u << sh) - 1)) a->has_extra = 1;
                    mor |= m;
                    int32_t v = (int32_t)((m >> sh) << (SB - sbs));
                    x[idx] = (bits >> 31) ? -v : v;
                }
            }
        }
        a->mz = mor ? ffx_ctz32(mor) : 0;
        a->SB = SB;
    } else {
        memcpy(x, in, sizeof(int32_t) * n);
        memset(a->sbsb, 0, (size_t)nblk * C);
    }

    /* per block/channel grid shift (wasted bits); frame-common part Q0 removed */
    int qmin = 32;
    for (uint32_t b = 0; b < nblk; b++) {
        uint32_t i0 = b * FFX_BLOCK, i1 = i0 + FFX_BLOCK < nframes ? i0 + FFX_BLOCK : nframes;
        for (int c = 0; c < C; c++) {
            uint32_t o = 0;
            for (uint32_t i = i0; i < i1; i++) o |= (uint32_t)x[(size_t)i * C + c];
            int q = o ? ffx_ctz32(o) : 255;
            a->qb[(size_t)b * C + c] = (uint8_t)q;
            if (q < qmin) qmin = q;
        }
    }
    a->Q0 = qmin == 32 ? 0 : qmin;
    for (int c = 0; c < C; c++) {
        int last = 0;
        for (uint32_t b = 0; b < nblk; b++) {
            uint8_t *qq = &a->qb[(size_t)b * C + c];
            if (*qq == 255) *qq = (uint8_t)last; else { *qq = (uint8_t)(*qq - a->Q0); last = *qq; }
        }
    }
    if (a->Q0) for (size_t i = 0; i < n; i++) x[i] >>= a->Q0;

    for (int c = 0; c < C; c++) {
        uint64_t sum = 0; int32_t prev = 0; uint32_t pk = 0;
        for (uint32_t i = 0; i < nframes; i++) {
            int32_t v = x[(size_t)i * C + c];
            int64_t d = (int64_t)v - prev; prev = v;
            sum += (uint64_t)(d < 0 ? -d : d);
            uint32_t av = uabs32(v); if (av > pk) pk = av;
        }
        int s = bitlen64(sum / nframes) - TUNE(NNSH, 12);
        a->nnsh[c] = s < 0 ? 0 : s > 24 ? 24 : s;
        int h = ffx_bitlen32(pk) - 24;
        a->hpsh[c] = h < 0 ? 0 : h;
    }
    return 0;
}

/* Encode the analysed frame with descriptor d into out (cap bytes).
 * raw: scratch for the raw bit stream. Returns size or 0 on overflow. */
static size_t encode_body(const frame_an *a, const ffx_profile *d, uint8_t *out, size_t cap, uint8_t *raw, size_t rawcap) {
    const int C = a->cfg->channels;
    const uint32_t nframes = a->nframes, nblk = a->nblk;
    const int isf = a->isf;
    uint8_t *p = out, *end = out + cap;
    if (C < 1 || C > FFX_MAX_CHANNELS) return 0;
    if (cap < 64 + (size_t)nblk * C * 2 + 4 * (size_t)C) return 0;
    *p++ = FT_CODED;
    p += put_desc(p, d);
    *p++ = (uint8_t)a->Q0;
    if (isf) { *p++ = (uint8_t)a->emax; *p++ = (uint8_t)a->mz; *p++ = (uint8_t)((a->has_extra ? 1 : 0) | (a->has_exc ? 2 : 0)); *p++ = (uint8_t)a->SB; }
    for (int c = 0; c < C; c++) { *p++ = (uint8_t)a->nnsh[c]; *p++ = (uint8_t)a->hpsh[c]; }
    memcpy(p, a->qb, (size_t)nblk * C); p += (size_t)nblk * C;
    if (isf) { memcpy(p, a->sbsb, (size_t)nblk * C); p += (size_t)nblk * C; }
    uint8_t *rclen_p = p; p += 4;

    codec_t cs;
    if (codec_init(&cs, d, C, a->nnsh, a->hpsh) < 0) return 0;
    rce_t rc; rce_init(&rc, p, end);
    bw_t bw = { raw, raw + rawcap, 0, 0, 0 };
    int qcur[FFX_MAX_CHANNELS] = {0};
    const int32_t *x = a->x, *in = a->in;
    const int Q0 = a->Q0, SB = a->SB, mz = a->mz, has_exc = a->has_exc, has_extra = a->has_extra;

    for (uint32_t i = 0; i < nframes; i++) {
        uint32_t b = i / FFX_BLOCK;
        for (int c = 0; c < C; c++) {
            size_t idx = (size_t)i * C + c;
            chan_state *s = &cs.ch[c];
            int pc = partner_of(c, C);
            const chan_state *ps = pc >= 0 ? &cs.ch[pc] : NULL;
            int q = a->qb[(size_t)b * C + c];
            if (q != qcur[c]) { ent_rescale(&s->ent, qcur[c], q); qcur[c] = q; }
            preds_t pr;
            int64_t P = chain_predict(s, ps, &pr);
            int64_t X = x[idx];
            ent_encode(&s->ent, &rc, &bw, (X >> q) - rshift_round(P, q));
            chain_update(s, ps, &pr, X);
            if (isf) {
                if (X == 0) {
                    if (has_exc) { bw_put(&bw, a->excf[idx], 1); if (a->excf[idx]) bw_put(&bw, (uint32_t)in[idx], 32); }
                } else if (has_extra) {
                    int sbs = a->sbsb[(size_t)b * C + c];
                    uint32_t av = (uint32_t)((X < 0 ? -X : X) << Q0) >> (SB - sbs);
                    int sh = 24 - ffx_bitlen32(av);
                    if (sh > mz) bw_put(&bw, ((uint32_t)in[idx] & 0x7FFFFF) >> mz, sh - mz);
                }
            }
        }
        if (rc.overflow || bw.overflow) break;
    }
    rce_flush(&rc);
    bw_flush(&bw);
    codec_free(&cs);
    if (rc.overflow || bw.overflow) return 0;
    size_t rclen = (size_t)(rc.p - p), rawlen = (size_t)(bw.p - raw);
    size_t total = (size_t)(p - out) + rclen + rawlen;
    if (total > cap) return 0;
    ffx_wr32(rclen_p, (uint32_t)rclen);
    memcpy(p + rclen, raw, rawlen);
    return total;
}

/* Predictor variants tried by the higher levels (applied on top of the level profile). */
static int level_variants(int level, ffx_profile *v) {
    const ffx_profile *b = &ffx_profiles[level];
    int n = 0;
    v[n++] = *b;
    if (level >= 3) {
        v[n] = *b; v[n].hp_order[0] = 2; n++;
        v[n] = *b; v[n].hp_order[0] = 8; v[n].hp_mu[0] = 7; n++;
    }
    if (level >= 4) {
        v[n] = *b; v[n].hp_mu[0] = 5; v[n].hp_mu[1] = 5; n++;
        v[n] = *b; v[n].nn_count = 1; v[n].nn_order[0] = 32; v[n].nn_frac[0] = 11; n++;
        v[n] = *b; v[n].hp_order[1] = 32; v[n].hp_mu[1] = 5; n++;
    }
    return n;
}

size_t FFX_ENC_NAME(const ffx_frame_cfg *cfg, int level, const int32_t *in, uint32_t nframes,
                    uint8_t *out, size_t cap) {
    const size_t n = (size_t)nframes * cfg->channels;
    if (level < 0) level = 0;
    if (level >= FFX_LEVELS) level = FFX_LEVELS - 1;
    if (cap < ffx_frame_bound(cfg, nframes)) return 0;
    if (nframes == 0) { out[0] = FT_ZERO; return 1; }

    frame_an a;
    int r = analyse(&a, cfg, in, nframes);
    if (r == 1) { an_free(&a); out[0] = FT_ZERO; return 1; }
    size_t vsize = 1 + n * (size_t)bytes_per_sample(cfg);
    if (r < 0) { an_free(&a); return write_verbatim(cfg, in, nframes, out); }

    ffx_profile vars[8];
    int nv = level_variants(level, vars);
#ifdef FFX_TUNE
    {
        ffx_profile *t = &vars[0];
        t->hp_count = TUNE(HPC, t->hp_count);
        t->hp_order[0] = TUNE(HPN0, t->hp_order[0]); t->hp_mu[0] = TUNE(HPMU0, t->hp_mu[0]);
        t->hp_order[1] = TUNE(HPN1, t->hp_order[1]); t->hp_mu[1] = TUNE(HPMU1, t->hp_mu[1]);
        t->hp_cross = TUNE(HPX, t->hp_cross);
        t->nn_count = TUNE(NNC, t->nn_count);
        t->nn_order[0] = TUNE(NNO0, t->nn_order[0]); t->nn_frac[0] = TUNE(NNF0, t->nn_frac[0]);
        t->nn_order[1] = TUNE(NNO1, t->nn_order[1]); t->nn_frac[1] = TUNE(NNF1, t->nn_frac[1]);
        t->nn_order[2] = TUNE(NNO2, t->nn_order[2]); t->nn_frac[2] = TUNE(NNF2, t->nn_frac[2]);
    }
#endif
    size_t rawcap = n * 8 + 64;
    uint8_t *raw = (uint8_t *)malloc(rawcap);
    uint8_t *tmp = nv > 1 ? (uint8_t *)malloc(cap) : NULL;
    size_t best = 0;
    if (raw && (nv == 1 || tmp)) {
        for (int i = 0; i < nv; i++) {
            size_t lim = best ? best : (vsize < cap ? vsize : cap);
            uint8_t *dst = best ? tmp : out;
            size_t sz = encode_body(&a, &vars[i], dst, lim, raw, rawcap);
            if (sz && (!best || sz < best)) {
                if (dst != out) memcpy(out, dst, sz);
                best = sz;
            }
        }
    }
    free(raw); free(tmp); an_free(&a);
    if (!best || best >= vsize) return write_verbatim(cfg, in, nframes, out);
    return best;
}

long FFX_DEC_NAME(const ffx_frame_cfg *cfg, const uint8_t *in, size_t len, int32_t *out, uint32_t nframes) {
    const int C = cfg->channels;
    const size_t n = (size_t)nframes * C;
    const int isf = cfg->sample_type == FFX_SAMPLE_FLOAT;
    const uint32_t nblk = (nframes + FFX_BLOCK - 1) / FFX_BLOCK;
    if (len < 1 || C < 1 || C > FFX_MAX_CHANNELS) return -1;
    const uint8_t *p = in, *end = in + len;
    int type = *p++;
    if (type == FT_ZERO) { memset(out, 0, sizeof(int32_t) * n); return (long)nframes; }
    if (type == FT_VERBATIM) {
        int bps = bytes_per_sample(cfg);
        if ((size_t)(end - p) < n * (size_t)bps) return -1;
        int sh = 32 - 8 * bps;
        for (size_t i = 0; i < n; i++) {
            uint32_t v = 0;
            for (int b = 0; b < bps; b++) v |= (uint32_t)*p++ << (8 * b);
            out[i] = isf ? (int32_t)v : (sh ? (int32_t)(v << sh) >> sh : (int32_t)v);
        }
        return (long)nframes;
    }
    if (type != FT_CODED) return -1;
    ffx_profile d;
    long dl = get_desc(p, end, &d);
    if (dl < 0) return -1;
    p += dl;
    size_t hdr = 1 + (isf ? 4 : 0) + 2 * (size_t)C + (size_t)nblk * C * (isf ? 2 : 1) + 4;
    if ((size_t)(end - p) < hdr) return -1;
    int emax = 0, mz = 0, has_extra = 0, has_exc = 0, SB = 0;
    int Q0 = *p++;
    if (Q0 > 31) return -1;
    if (isf) {
        emax = *p++; mz = *p++;
        int fl = *p++;
        has_extra = fl & 1; has_exc = (fl >> 1) & 1;
        SB = *p++;
        if (emax > 254 || mz > 23 || SB > SBS_MAX) return -1;
    }
    int nnsh[FFX_MAX_CHANNELS], hpsh[FFX_MAX_CHANNELS];
    for (int c = 0; c < C; c++) {
        nnsh[c] = *p++; hpsh[c] = *p++;
        if (nnsh[c] > 24 || hpsh[c] > 16) return -1;
    }
    const uint8_t *qb = p; p += (size_t)nblk * C;
    const uint8_t *sbsb = isf ? p : NULL;
    if (isf) p += (size_t)nblk * C;
    for (size_t i = 0; i < (size_t)nblk * C; i++) if (qb[i] > 31 || (isf && sbsb[i] > SB)) return -1;
    size_t rclen = ffx_rd32(p); p += 4;
    if (rclen > (size_t)(end - p)) return -1;
    codec_t cs;
    if (codec_init(&cs, &d, C, nnsh, hpsh) < 0) return -1;
    rcd_t rc; rcd_init(&rc, p, p + rclen);
    br_t br = { p + rclen, end, 0, 0 };
    int qcur[FFX_MAX_CHANNELS] = {0};

    for (uint32_t i = 0; i < nframes; i++) {
        uint32_t b = i / FFX_BLOCK;
        for (int c = 0; c < C; c++) {
            size_t idx = (size_t)i * C + c;
            chan_state *s = &cs.ch[c];
            int pc = partner_of(c, C);
            const chan_state *ps = pc >= 0 ? &cs.ch[pc] : NULL;
            int q = qb[(size_t)b * C + c];
            if (q != qcur[c]) { ent_rescale(&s->ent, qcur[c], q); qcur[c] = q; }
            preds_t pr;
            int64_t P = chain_predict(s, ps, &pr);
            int64_t r = ent_decode(&s->ent, &rc, &br);
            /* P may be anything on corrupt input: keep every step defined */
            int64_t v = (int64_t)((uint64_t)rshift_round(P, q) + (uint64_t)r);
            if (v > ((int64_t)INT32_MAX >> (q + Q0)) || v < ((int64_t)INT32_MIN >> (q + Q0))) { codec_free(&cs); return -1; }
            int64_t X = v * ((int64_t)1 << q);
            chain_update(s, ps, &pr, X);
            X *= (int64_t)1 << Q0;
            if (isf) {
                uint32_t bits;
                if (X == 0) {
                    bits = 0;
                    if (has_exc && br_get(&br, 1)) bits = br_get(&br, 32);
                } else {
                    int sbs = sbsb[(size_t)b * C + c];
                    uint32_t av = uabs32((int32_t)X);
                    if (av & ((1u << (SB - sbs)) - 1)) { codec_free(&cs); return -1; }
                    av >>= (SB - sbs);
                    int bl = ffx_bitlen32(av);
                    if (bl > 24) { codec_free(&cs); return -1; }
                    int sh = 24 - bl;
                    uint32_t m = av << sh;
                    if (has_extra && sh > mz) m |= br_get(&br, sh - mz) << mz;
                    int ex = emax - sbs - sh;
                    if (ex < 1) { codec_free(&cs); return -1; }
                    bits = ((uint32_t)(X < 0) << 31) | ((uint32_t)ex << 23) | (m & 0x7FFFFF);
                }
                out[idx] = (int32_t)bits;
            } else {
                if (cfg->bits < 32) {
                    int64_t lim = (int64_t)1 << (cfg->bits - 1);
                    if (X >= lim || X < -lim) { codec_free(&cs); return -1; }
                }
                out[idx] = (int32_t)X;
            }
        }
    }
    codec_free(&cs);
    return (long)nframes;
}

/* ------------------------------------------------------------------ */
/* Run-time dispatch (x86)                                             */
/* ------------------------------------------------------------------ */
#if defined(FFX_DISPATCH)
#include <stdlib.h>
#if !defined(_MSC_VER)
#include <cpuid.h>
#endif
size_t ffx_frame_encode_avx2(const ffx_frame_cfg *, int, const int32_t *, uint32_t, uint8_t *, size_t);
long ffx_frame_decode_avx2(const ffx_frame_cfg *, const uint8_t *, size_t, int32_t *, uint32_t);

/* AVX2 in the CPU and enabled by the OS (XSAVE of YMM state). Cheap enough to
 * evaluate per frame, which avoids shared mutable state. FFX_SIMD=sse2 in the
 * environment forces the baseline path (testing). */
static int use_avx2(void) {
    const char *e = getenv("FFX_SIMD");
    if (e && (e[0] == 's' || e[0] == 'S')) return 0;
#if defined(_MSC_VER)
    int r[4];
    __cpuid(r, 0);
    if (r[0] < 7) return 0;
    __cpuid(r, 1);
    if (!(r[2] & (1 << 27)) || !(r[2] & (1 << 28))) return 0;
    if ((_xgetbv(0) & 6) != 6) return 0;
    __cpuidex(r, 7, 0);
    return (r[1] >> 5) & 1;
#else
    unsigned a, b, c, d;
    if (!__get_cpuid(0, &a, &b, &c, &d) || a < 7) return 0;
    __get_cpuid(1, &a, &b, &c, &d);
    if (!(c & (1u << 27)) || !(c & (1u << 28))) return 0;
    unsigned lo, hi;
    __asm__ __volatile__("xgetbv" : "=a"(lo), "=d"(hi) : "c"(0));
    (void)hi;
    if ((lo & 6) != 6) return 0;
    __cpuid_count(7, 0, a, b, c, d);
    return (b >> 5) & 1;
#endif
}

size_t ffx_frame_encode(const ffx_frame_cfg *cfg, int level, const int32_t *in, uint32_t nframes, uint8_t *out, size_t cap) {
    return use_avx2() ? ffx_frame_encode_avx2(cfg, level, in, nframes, out, cap)
                      : ffx_frame_encode_base(cfg, level, in, nframes, out, cap);
}
long ffx_frame_decode(const ffx_frame_cfg *cfg, const uint8_t *in, size_t len, int32_t *out, uint32_t nframes) {
    return use_avx2() ? ffx_frame_decode_avx2(cfg, in, len, out, nframes)
                      : ffx_frame_decode_base(cfg, in, len, out, nframes);
}
const char *ffx_simd(void) { return use_avx2() ? "AVX2" : "SSE2"; }
#elif !defined(FFX_SECONDARY)
const char *ffx_simd(void) {
#if defined(FFX_NEON)
    return "NEON";
#elif defined(FFX_SSE2)
    return "SSE2";
#else
    return "scalar";
#endif
}
#endif
