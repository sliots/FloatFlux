/* Development harness: encode+decode WAV files frame by frame, verify, report ratio/speed. */
#include "../core/ffx_internal.h"
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

int main(int argc, char **argv) {
    int level = 2; uint32_t flen = 16384;
    double te = 0, td = 0; uint64_t tin = 0, tout = 0;
    for (int a = 1; a < argc; a++) {
        if (argv[a][0] == '-' && argv[a][1] == 'l') { level = atoi(argv[a] + 2); continue; }
        if (argv[a][0] == '-' && argv[a][1] == 'f') { flen = (uint32_t)atoi(argv[a] + 2); continue; }
        FILE *f = fopen(argv[a], "rb"); if (!f) { perror(argv[a]); return 1; }
        fseek(f, 0, SEEK_END); long sz = ftell(f); fseek(f, 0, SEEK_SET);
        uint8_t *buf = malloc(sz); fread(buf, 1, sz, f); fclose(f);
        int fmt = 0, ch = 0, bits = 0; uint8_t *data = NULL; uint32_t dlen = 0;
        for (long p = 12; p + 8 <= sz;) {
            uint32_t cl = ffx_rd32(buf + p + 4);
            if (!memcmp(buf + p, "fmt ", 4)) { fmt = ffx_rd16(buf + p + 8); ch = ffx_rd16(buf + p + 10); bits = ffx_rd16(buf + p + 22);
                if (fmt == 0xFFFE) fmt = ffx_rd16(buf + p + 8 + 24); }
            if (!memcmp(buf + p, "data", 4)) { data = buf + p + 8; dlen = cl; if (p + 8 + dlen > sz) dlen = sz - p - 8; break; }
            p += 8 + cl + (cl & 1);
        }
        int bps = bits / 8;
        size_t ns = dlen / bps; uint32_t nf = ns / ch; ns = (size_t)nf * ch;
        int32_t *s = malloc(ns * 4), *d = malloc(flen * ch * 4);
        for (size_t i = 0; i < ns; i++) {
            uint32_t v = 0; for (int b = 0; b < bps; b++) v |= (uint32_t)data[i * bps + b] << (8 * b);
            int sh = 32 - bits; s[i] = fmt == 3 ? (int32_t)v : (sh ? ((int32_t)(v << sh)) >> sh : (int32_t)v);
        }
        ffx_frame_cfg cfg = { fmt == 3 ? FFX_SAMPLE_FLOAT : FFX_SAMPLE_INT, bits, ch };
        size_t cap = ffx_frame_bound(&cfg, flen);
        uint8_t *ob = malloc(cap);
        uint64_t out = 0; double e0 = 0, d0 = 0; int bad = 0;
        for (uint32_t pos = 0; pos < nf; pos += flen) {
            uint32_t n = nf - pos < flen ? nf - pos : flen;
            double t0 = now();
            size_t len = ffx_frame_encode(&cfg, level, s + (size_t)pos * ch, n, ob, cap);
            double t1 = now();
            long r = ffx_frame_decode(&cfg, ob, len, d, n);
            double t2 = now();
            e0 += t1 - t0; d0 += t2 - t1;
            out += len + 16;
            if (r != (long)n || memcmp(d, s + (size_t)pos * ch, (size_t)n * ch * 4)) { if (!bad) fprintf(stderr, "MISMATCH %s frame at %u\n", argv[a], pos); bad = 1; }
        }
        printf("%-24s %6.2f%%  enc %6.1f MB/s  dec %6.1f MB/s%s\n", strrchr(argv[a], '/') ? strrchr(argv[a], '/') + 1 : argv[a],
               100.0 * out / dlen, dlen / e0 / 1e6, dlen / d0 / 1e6, bad ? "  *** FAIL" : "");
        te += e0; td += d0; tin += dlen; tout += out;
        free(buf); free(s); free(d); free(ob);
    }
    printf("TOTAL l%d f%u %6.2f%%  enc %.2fs dec %.2fs\n", level, flen, 100.0 * tout / tin, te, td);
    return 0;
}
