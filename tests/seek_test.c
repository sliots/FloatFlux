/* Exercises the streaming decoder API the way the foobar2000 component uses it:
 * callback I/O, sequential decoding in small blocks, sample-accurate random seeks,
 * and tolerance of trailing APEv2 tags.
 * usage: seek_test file.fflx [seeks] */
#include "../core/ffx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *p; size_t n, pos; int seekable; } mem_io;
static size_t m_read(void *c, void *b, size_t n) {
    mem_io *m = (mem_io *)c;
    if (m->pos >= m->n) return 0;
    if (n > m->n - m->pos) n = m->n - m->pos;
    memcpy(b, m->p + m->pos, n); m->pos += n;
    return n;
}
static int m_seek(void *c, uint64_t p) { mem_io *m = (mem_io *)c; if (p > m->n) return -1; m->pos = (size_t)p; return 0; }

static uint64_t rng = 88172645463325252ull;
static uint64_t xr(void) { rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17; return rng; }

static int32_t *decode_all(const uint8_t *data, size_t n, int seekable, uint64_t *frames, int *ch, uint32_t block) {
    mem_io m = { data, n, 0, seekable };
    ffx_io io = { &m, m_read, seekable ? m_seek : NULL };
    int e;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) { fprintf(stderr, "open: %s\n", ffx_strerror(e)); return NULL; }
    const ffx_info *i = ffx_decoder_info(d);
    *ch = i->channels;
    size_t cap = 1 << 16, len = 0;
    int32_t *all = (int32_t *)malloc(cap * sizeof(int32_t));
    int32_t *buf = (int32_t *)malloc((size_t)block * i->channels * sizeof(int32_t));
    for (;;) {
        long r = ffx_decoder_read(d, buf, block);
        if (r < 0) { fprintf(stderr, "read: %s\n", ffx_strerror((int)r)); free(all); all = NULL; break; }
        if (!r) break;
        size_t s = (size_t)r * i->channels;
        while (len + s > cap) { cap *= 2; all = (int32_t *)realloc(all, cap * sizeof(int32_t)); }
        memcpy(all + len, buf, s * sizeof(int32_t)); len += s;
    }
    if (all && i->total_frames != UINT64_MAX && len != i->total_frames * (uint64_t)i->channels) { fprintf(stderr, "length mismatch\n"); free(all); all = NULL; }
    *frames = len / (size_t)i->channels;
    free(buf);
    ffx_decoder_close(d);
    return all;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "usage: seek_test file.fflx [seeks]\n"); return 2; }
    int seeks = argc > 2 ? atoi(argv[2]) : 200;
    FILE *f = fopen(argv[1], "rb");
    if (!f) { perror(argv[1]); return 2; }
    fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
    /* append a fake APEv2 tag to make sure trailing tags are ignored */
    static const uint8_t ape[64] = "APETAGEX\xd0\x07\0\0\x20\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0\0APETAGEX\xd0\x07\0\0\x20\0\0\0\0\0\0\0\0\0\0\xa0";
    uint8_t *data = (uint8_t *)malloc((size_t)sz + sizeof ape);
    if (fread(data, 1, (size_t)sz, f) != (size_t)sz) { fprintf(stderr, "read error\n"); return 2; }
    fclose(f);
    memcpy(data + sz, ape, sizeof ape);
    size_t n = (size_t)sz + sizeof ape;

    uint64_t total, t2; int ch, ch2;
    int32_t *ref = decode_all(data, n, 1, &total, &ch, 4096);
    if (!ref) return 1;
    int32_t *ref2 = decode_all(data, n, 0, &t2, &ch2, 1000);   /* non-seekable, odd block size */
    if (!ref2 || t2 != total || memcmp(ref, ref2, (size_t)total * ch * sizeof(int32_t))) { fprintf(stderr, "FAIL: non-seekable decode differs\n"); return 1; }

    mem_io m = { data, n, 0, 1 };
    ffx_io io = { &m, m_read, m_seek };
    int e;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) return 1;
    int32_t *buf = (int32_t *)malloc(5000 * (size_t)ch * sizeof(int32_t));
    for (int k = 0; k < seeks; k++) {
        uint64_t pos = total ? xr() % (total + 10) : 0;
        if (k == 0) pos = 0;
        if (k == 1 && total) pos = total - 1;
        if (ffx_decoder_seek(d, pos) < 0) { fprintf(stderr, "FAIL: seek %llu\n", (unsigned long long)pos); return 1; }
        uint32_t want = (uint32_t)(1 + xr() % 5000);
        long r = ffx_decoder_read(d, buf, want);
        uint64_t expect = pos >= total ? 0 : (total - pos < want ? total - pos : want);
        if (r != (long)expect) { fprintf(stderr, "FAIL: seek %llu read %ld expected %llu\n", (unsigned long long)pos, r, (unsigned long long)expect); return 1; }
        if (r > 0 && memcmp(buf, ref + pos * ch, (size_t)r * ch * sizeof(int32_t))) { fprintf(stderr, "FAIL: data mismatch after seek to %llu\n", (unsigned long long)pos); return 1; }
    }
    printf("ok   %s: %llu samples, %d seeks verified\n", argv[1], (unsigned long long)total, seeks);
    ffx_decoder_close(d);
    free(buf); free(ref); free(ref2); free(data);
    return 0;
}
