/* Library API test: encode with ffx_encoder (synthesised WAV header, tags),
 * decode with ffx_decoder and compare; then edit tags through the file helpers.
 * usage: api_test workdir */
#include "../core/ffx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

static size_t f_write(void *c, const void *b, size_t n) { return fwrite(b, 1, n, (FILE *)c); }
static int f_seekw(void *c, uint64_t p) { return fseek((FILE *)c, (long)p, SEEK_SET); }
static size_t f_read(void *c, void *b, size_t n) { return fread(b, 1, n, (FILE *)c); }

static uint32_t rs = 12345;
static uint32_t xr(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }

static int run_case(const char *dir, const char *name, int type, int bits, int ch, uint32_t mask, uint32_t n, int level) {
    char path[1024];
    snprintf(path, sizeof path, "%s/%s.ffx", dir, name);
    ffx_info info;
    memset(&info, 0, sizeof info);
    info.sample_type = type; info.bits = bits; info.channels = ch; info.sample_rate = 44100; info.channel_mask = mask;
    info.frame_len = 3000;
    int32_t *pcm = (int32_t *)malloc(sizeof(int32_t) * (size_t)n * ch + 4);
    for (uint32_t i = 0; i < n * (uint32_t)ch; i++) {
        double v = 0.6 * sin(i * 0.01) + ((int)(xr() % 2001) - 1000) * 1e-5;
        if (type == FFX_TYPE_FLOAT) { float f = (float)v; memcpy(&pcm[i], &f, 4); }
        else pcm[i] = (int32_t)(v * ((1 << (bits - 1)) - 1));
    }
    FILE *f = fopen(path, "wb");
    ffx_out out = { f, f_write, f_seekw };
    int e;
    ffx_encoder *enc = ffx_encoder_open(&out, &info, level, NULL, 0, &e);
    if (!enc) { fprintf(stderr, "%s: open %s\n", name, ffx_strerror(e)); return 1; }
    for (uint32_t done = 0; done < n;) {   /* odd write sizes */
        uint32_t k = 1 + xr() % 2500;
        if (k > n - done) k = n - done;
        if (ffx_encoder_write(enc, pcm + (size_t)done * ch, k)) { fprintf(stderr, "%s: write\n", name); return 1; }
        done += k;
    }
    ffx_tags *t = ffx_tags_new();
    ffx_tags_set(t, "Title", name);
    if ((e = ffx_encoder_finish(enc, NULL, 0, t))) { fprintf(stderr, "%s: finish %s\n", name, ffx_strerror(e)); return 1; }
    ffx_tags_free(t);
    fclose(f);

    f = fopen(path, "rb");
    ffx_io io = { f, f_read, f_seekw };
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) { fprintf(stderr, "%s: decoder %s\n", name, ffx_strerror(e)); return 1; }
    const ffx_info *di = ffx_decoder_info(d);
    int32_t *got = (int32_t *)malloc(sizeof(int32_t) * ((size_t)n + 1) * ch);
    long r, tot = 0;
    /* the host may use the same file handle in between (foobar2000 reads the
     * trailing tags after opening); seeking must not rely on a cached position */
    fseek(f, 0, SEEK_END);
    if (ffx_decoder_seek(d, 0)) { fprintf(stderr, "%s: seek\n", name); return 1; }
    while ((r = ffx_decoder_read(d, got + (size_t)tot * ch, 777)) > 0) tot += r;
    int bad = r < 0 || tot != (long)n || di->total_frames != n || di->level != level || di->encoder_version != FFX_VERSION_NUM ||
              memcmp(got, pcm, sizeof(int32_t) * (size_t)n * ch);
    ffx_decoder_close(d);
    fclose(f);
    if (bad) { fprintf(stderr, "%s: decoded data differs\n", name); return 1; }

    ffx_tags *rt = NULL;
    if (ffx_file_read_tags(path, &rt) < 0 || !ffx_tags_get(rt, "title") || strcmp(ffx_tags_get(rt, "TITLE"), name)) { fprintf(stderr, "%s: tags\n", name); return 1; }
    ffx_tags_set(rt, "Artist", "\xe6\xb5\x8b\xe8\xaf\x95");
    static const uint8_t png[] = { 0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n', 1, 2, 3 };
    ffx_tags_set_picture(rt, NULL, "c.png", png, sizeof png);
    if (ffx_file_write_tags(path, rt) < 0) { fprintf(stderr, "%s: write tags\n", name); return 1; }
    ffx_tags_free(rt);
    if (ffx_file_read_tags(path, &rt) < 0 || ffx_tags_count(rt) != 3) { fprintf(stderr, "%s: tags after edit\n", name); return 1; }
    const char *fn; uint32_t ps;
    const uint8_t *pd = ffx_tags_get_picture(rt, NULL, &fn, &ps);
    if (!pd || ps != sizeof png || memcmp(pd, png, ps) || strcmp(fn, "c.png")) { fprintf(stderr, "%s: picture\n", name); return 1; }
    ffx_tags_free(rt);
    free(pcm); free(got);
    printf("ok   api %s\n", name);
    return 0;
}

int main(int argc, char **argv) {
    const char *dir = argc > 1 ? argv[1] : ".";
    int f = 0;
    f += run_case(dir, "api_f32", FFX_TYPE_FLOAT, 32, 2, 0, 20001, 1);
    f += run_case(dir, "api_i24_6ch", FFX_TYPE_INT, 24, 6, 0x3F, 9000, 2);
    f += run_case(dir, "api_i16_mono", FFX_TYPE_INT, 16, 1, 0, 7777, 0);
    f += run_case(dir, "api_i8", FFX_TYPE_INT, 8, 2, 0, 3001, 3);
    f += run_case(dir, "api_empty", FFX_TYPE_FLOAT, 32, 2, 0, 0, 1);
    return f ? 1 : 0;
}
