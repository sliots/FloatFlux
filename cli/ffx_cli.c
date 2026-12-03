/* ffx - FloatFlux command line encoder / decoder */
#define _FILE_OFFSET_BITS 64
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L   /* fseeko, clock_gettime, sysconf */
#endif
#include "../core/ffx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <time.h>
#include <errno.h>
#include "ffx_threads.h"
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#include <fcntl.h>
#define fseeko _fseeki64
#define ftello _ftelli64
#else
#include <sys/stat.h>
#endif

/* ------------------------------------------------------------------ */
static int g_quiet = 0;
static void msg(const char *fmt, ...) {
    if (g_quiet) return;
    va_list ap; va_start(ap, fmt); vfprintf(stderr, fmt, ap); va_end(ap);
}
static void err(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "ffx: "); vfprintf(stderr, fmt, ap); fprintf(stderr, "\n");
    va_end(ap);
}
static double now_sec(void) {
#ifdef _WIN32
    return (double)clock() / CLOCKS_PER_SEC;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9;
#endif
}
static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (rd16(p + 2) << 16); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }

static FILE *open_in(const char *path) {
    if (!strcmp(path, "-")) {
#ifdef _WIN32
        _setmode(_fileno(stdin), _O_BINARY);
#endif
        return stdin;
    }
    return ffx_fopen(path, "rb");
}
static int file_exists(const char *p) { FILE *f = ffx_fopen(p, "rb"); if (f) { fclose(f); return 1; } return 0; }
/* stdin is always treated as a stream (seeking pipes is undefined on Windows) */
static int is_seekable(FILE *f) { return f != stdin && fseeko(f, 0, SEEK_CUR) == 0; }

/* buffered growable byte array */
typedef struct { uint8_t *p; size_t n, cap; } bytes;
static int bytes_add(bytes *b, const void *d, size_t n) {
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 256;
        while (c < b->n + n) c *= 2;
        uint8_t *q = (uint8_t *)realloc(b->p, c);
        if (!q) return -1;
        b->p = q; b->cap = c;
    }
    memcpy(b->p + b->n, d, n); b->n += n;
    return 0;
}
static int read_into(FILE *f, bytes *b, size_t n) {
    uint8_t tmp[65536];
    while (n) {
        size_t k = n < sizeof tmp ? n : sizeof tmp;
        size_t r = fread(tmp, 1, k, f);
        if (bytes_add(b, tmp, r)) return -1;
        if (r < k) return -1;
        n -= r;
    }
    return 0;
}

/* ------------------------------------------------------------------ */
/* WAV / RF64 input                                                    */
/* ------------------------------------------------------------------ */
typedef struct {
    FILE *f;
    ffx_info info;
    bytes head;
    uint64_t data_len;        /* bytes of audio data, UINT64_MAX if unknown */
    uint64_t frames_left;     /* whole frames left, UINT64_MAX if unknown */
    uint32_t leftover;        /* partial-frame bytes at the end of the data chunk */
    uint8_t partial[256];     /* partial-frame bytes already consumed (streamed input) */
    uint32_t partial_n;
    int block_align;
} wav_in;

static int wav_open(wav_in *w, FILE *f, char *e, size_t el) {
    memset(w, 0, sizeof(*w));
    w->f = f;
    uint8_t h[12];
    if (fread(h, 1, 12, f) != 12) { snprintf(e, el, "file too short"); return -1; }
    int rf64 = 0;
    if (!memcmp(h, "RF64", 4) || !memcmp(h, "BW64", 4)) rf64 = 1;
    else if (memcmp(h, "RIFF", 4)) { snprintf(e, el, "not a RIFF/RF64 WAVE file"); return -1; }
    if (memcmp(h + 8, "WAVE", 4)) { snprintf(e, el, "not a WAVE file"); return -1; }
    bytes_add(&w->head, h, 12);
    uint64_t ds64_data = UINT64_MAX;
    int have_fmt = 0, fmt_tag = 0, ch = 0, bits = 0, align = 0;
    uint32_t rate = 0, mask = 0;
    for (;;) {
        uint8_t c[8];
        if (fread(c, 1, 8, f) != 8) { snprintf(e, el, "no data chunk"); return -1; }
        bytes_add(&w->head, c, 8);
        uint32_t sz = rd32(c + 4);
        if (!memcmp(c, "data", 4)) {
            if (!have_fmt) { snprintf(e, el, "data chunk before fmt chunk"); return -1; }
            uint64_t dl = sz;
            if (rf64 && sz == 0xFFFFFFFFu) dl = ds64_data;
            if (!rf64 && (sz == 0xFFFFFFFFu || sz == 0)) dl = UINT64_MAX;
            if (dl == UINT64_MAX || dl == 0) {
                /* streamed / unknown size: use remaining file length if seekable */
                if (is_seekable(f)) {
                    int64_t cur = ftello(f);
                    fseeko(f, 0, SEEK_END);
                    int64_t endp = ftello(f);
                    fseeko(f, cur, SEEK_SET);
                    if (dl == UINT64_MAX || sz == 0) dl = (uint64_t)(endp - cur);
                } else dl = UINT64_MAX;
            } else if (is_seekable(f)) {
                int64_t cur = ftello(f);
                fseeko(f, 0, SEEK_END);
                int64_t endp = ftello(f);
                fseeko(f, cur, SEEK_SET);
                if ((uint64_t)(endp - cur) < dl) dl = (uint64_t)(endp - cur);  /* truncated file */
            }
            w->data_len = dl;
            break;
        }
        uint64_t csz = (uint64_t)sz + (sz & 1);
        size_t start = w->head.n;
        if (csz > (64u << 20)) { snprintf(e, el, "chunk too large before audio data"); return -1; }
        if (read_into(f, &w->head, (size_t)csz)) { snprintf(e, el, "truncated chunk"); return -1; }
        const uint8_t *d = w->head.p + start;
        if (!memcmp(c, "ds64", 4) && sz >= 16) ds64_data = rd64(d + 8);
        if (!memcmp(c, "fmt ", 4)) {
            if (sz < 16) { snprintf(e, el, "bad fmt chunk"); return -1; }
            fmt_tag = (int)rd16(d); ch = (int)rd16(d + 2); rate = rd32(d + 4);
            align = (int)rd16(d + 12); bits = (int)rd16(d + 14);
            if (fmt_tag == 0xFFFE && sz >= 40) { mask = rd32(d + 20); fmt_tag = (int)rd16(d + 24); }
            have_fmt = 1;
        }
    }
    if (fmt_tag != 1 && fmt_tag != 3) { snprintf(e, el, "unsupported WAVE format tag 0x%x (need PCM or IEEE float)", fmt_tag); return -1; }
    if (ch < 1 || ch > 32) { snprintf(e, el, "unsupported channel count %d", ch); return -1; }
    if (align <= 0 || align % ch) { snprintf(e, el, "bad block align"); return -1; }
    int cbits = align / ch * 8;
    ffx_info *i = &w->info;
    i->channels = ch;
    i->sample_rate = rate;
    i->channel_mask = mask;
    if (fmt_tag == 3) {
        if (cbits != 32) { snprintf(e, el, "%d-bit float is not supported (32-bit float only)", cbits); return -1; }
        i->sample_type = FFX_TYPE_FLOAT; i->bits = 32;
    } else {
        if (cbits != 8 && cbits != 16 && cbits != 24 && cbits != 32) { snprintf(e, el, "unsupported PCM container size %d", cbits); return -1; }
        if (bits > cbits || bits < 1) { snprintf(e, el, "bad bits per sample"); return -1; }
        i->sample_type = FFX_TYPE_INT; i->bits = cbits;
    }
    if (rate == 0) { snprintf(e, el, "bad sample rate"); return -1; }
    w->block_align = align;
    if (w->data_len == UINT64_MAX) { w->frames_left = UINT64_MAX; w->leftover = 0; }
    else { w->frames_left = w->data_len / (uint64_t)align; w->leftover = (uint32_t)(w->data_len % (uint64_t)align); }
    return 0;
}

/* read up to n frames of raw bytes; returns frames read */
static uint32_t wav_read(wav_in *w, uint8_t *buf, uint32_t n) {
    if (w->frames_left != UINT64_MAX && n > w->frames_left) n = (uint32_t)w->frames_left;
    size_t want = (size_t)n * w->block_align;
    size_t got = fread(buf, 1, want, w->f);
    uint32_t frames = (uint32_t)(got / w->block_align);
    uint32_t partial = (uint32_t)(got % w->block_align);
    if (w->frames_left != UINT64_MAX) w->frames_left -= frames;
    if (got < want) {
        /* EOF inside data: keep partial bytes as leftover (restored via tail) */
        if (partial) memcpy(w->partial, buf + (size_t)frames * w->block_align, partial);
        w->partial_n = partial;
        w->leftover = 0;
        w->frames_left = 0;
    }
    return frames;
}

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    const ffx_info *info;
    int level, verify;
    uint8_t *raw;          /* input bytes */
    int32_t *pcm, *chk;
    uint32_t n;            /* frames */
    uint8_t *out; size_t out_cap, out_len;
    int failed;
    ffx_thread th;
} enc_job;

static void *enc_worker(void *p) {
    enc_job *j = (enc_job *)p;
    size_t ns = (size_t)j->n * j->info->channels;
    ffx_unpack(j->info, j->raw, j->pcm, ns);
    j->out_len = ffx_encode_frame(j->info, j->level, j->pcm, j->n, j->out, j->out_cap);
    if (!j->out_len) { j->failed = 1; return NULL; }
    if (j->verify) {
        long r = ffx_decode_frame(j->info, j->out, j->out_len, j->chk, j->n);
        if (r != (long)j->n || memcmp(j->chk, j->pcm, ns * sizeof(int32_t))) j->failed = 2;
    }
    return NULL;
}

/* ------------------------------------------------------------------ */
/* Tags                                                                */
/* ------------------------------------------------------------------ */
enum { TAG_SET, TAG_PICTURE, TAG_REMOVE, TAG_CLEAR };
typedef struct { int kind; const char *key, *val; } tag_op;

static const char *base_name(const char *p) {
    const char *a = strrchr(p, '/'), *b = strrchr(p, '\\');
    const char *s = a > b ? a : b;
    return s ? s + 1 : p;
}

static int read_whole(const char *path, uint8_t **data, size_t *len) {
    FILE *f = ffx_fopen(path, "rb");
    if (!f) return -1;
    bytes b = {0};
    uint8_t tmp[65536]; size_t r;
    while ((r = fread(tmp, 1, sizeof tmp, f)) > 0) if (bytes_add(&b, tmp, r) || b.n > (16u << 20)) { free(b.p); fclose(f); return -1; }
    fclose(f);
    *data = b.p; *len = b.n;
    return 0;
}

static int apply_tag_ops(ffx_tags *t, const tag_op *ops, int n) {
    for (int i = 0; i < n; i++) {
        const tag_op *o = &ops[i];
        if (o->kind == TAG_CLEAR) { while (ffx_tags_count(t)) ffx_tags_remove(t, ffx_tags_key(t, 0)); }
        else if (o->kind == TAG_REMOVE) ffx_tags_remove(t, o->key);
        else if (o->kind == TAG_SET) { if (ffx_tags_set(t, o->key, o->val)) { err("invalid tag key '%s'", o->key); return -1; } }
        else {
            uint8_t *d = NULL; size_t n2 = 0;
            if (read_whole(o->val, &d, &n2)) { err("%s: cannot read picture (max 16 MB)", o->val); return -1; }
            int r = ffx_tags_set_picture(t, o->key, base_name(o->val), d, (uint32_t)n2);
            free(d);
            if (r) { err("%s: cannot store picture", o->val); return -1; }
        }
    }
    return 0;
}

/* RIFF LIST/INFO text -> APEv2 keys */
static void import_riff_info(ffx_tags *t, const uint8_t *p, size_t n) {
    static const char *map[][2] = {
        {"INAM", "Title"}, {"IART", "Artist"}, {"IPRD", "Album"}, {"ICMT", "Comment"}, {"ICRD", "Year"},
        {"IGNR", "Genre"}, {"ITRK", "Track"}, {"IPRT", "Track"}, {"ICOP", "Copyright"}, {"ICMS", "Commissioned"},
        {"IENG", "Engineer"}, {"ISRC", "Source"}, {"ISBJ", "Subject"}, {"IKEY", "Keywords"}, {"ICOM", "Composer"},
    };
    for (size_t i = 0; i + 12 <= n; i++) {
        if (memcmp(p + i, "LIST", 4) || memcmp(p + i + 8, "INFO", 4)) continue;
        size_t end = i + 8 + rd32(p + i + 4);
        if (end > n) end = n;
        for (size_t q = i + 12; q + 8 <= end;) {
            uint32_t sz = rd32(p + q + 4);
            if (sz > end - q - 8) break;
            const uint8_t *v = p + q + 8;
            size_t vl = sz;
            while (vl && (v[vl - 1] == 0 || v[vl - 1] == ' ')) vl--;
            for (size_t m = 0; vl && m < sizeof map / sizeof map[0]; m++) {
                if (memcmp(p + q, map[m][0], 4) || ffx_tags_get(t, map[m][1])) continue;
                /* keep UTF-8, otherwise treat as Latin-1 */
                char *u = (char *)malloc(vl * 2 + 1);
                if (!u) return;
                size_t k = 0, j = 0;
                int utf8 = 1;
                while (j < vl) {
                    uint8_t c = v[j];
                    int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
                    if (!len || j + len > vl) { utf8 = 0; break; }
                    for (int z = 1; z < len; z++) if ((v[j + z] & 0xC0) != 0x80) utf8 = 0;
                    if (!utf8) break;
                    j += len;
                }
                if (utf8) { memcpy(u, v, vl); k = vl; }
                else for (j = 0; j < vl; j++) {
                    if (v[j] < 0x80) u[k++] = (char)v[j];
                    else { u[k++] = (char)(0xC0 | (v[j] >> 6)); u[k++] = (char)(0x80 | (v[j] & 0x3F)); }
                }
                u[k] = 0;
                ffx_tags_set(t, map[m][1], u);
                free(u);
                break;
            }
            q += 8 + (size_t)sz + (sz & 1);
        }
    }
}

typedef struct { int level, threads, verify, force, keep_going, no_wav_tags; uint32_t frame_len; const tag_op *ops; int nops; } enc_opts;

/* read up to T frames into jobs; sets *eof after the last (short or empty) frame */
static int read_batch(wav_in *w, enc_job *jobs, int T, uint32_t frame_len, ffx_md5 *md5, uint64_t *in_bytes, int *eof) {
    int nj = 0;
    while (nj < T && !*eof) {
        uint32_t n = wav_read(w, jobs[nj].raw, frame_len);
        if (n < frame_len) *eof = 1;
        if (!n) break;
        jobs[nj].n = n;
        jobs[nj].failed = 0;
        ffx_md5_update(md5, jobs[nj].raw, (size_t)n * w->block_align);
        *in_bytes += (size_t)n * w->block_align;
        nj++;
    }
    return nj;
}

static int write_all(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n ? 0 : -1; }

static int encode_file(const char *inpath, const char *outpath, const enc_opts *o) {
    char e[256];
    FILE *fi = open_in(inpath);
    if (!fi) { err("%s: %s", inpath, strerror(errno)); return 1; }
    wav_in w;
    if (wav_open(&w, fi, e, sizeof e)) { err("%s: %s", inpath, e); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }
    if (!o->force && file_exists(outpath)) { err("%s exists (use -y to overwrite)", outpath); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }
    FILE *fo = ffx_fopen(outpath, "wb");
    if (!fo) { err("%s: %s", outpath, strerror(errno)); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }

    ffx_info info = w.info;
    info.frame_len = o->frame_len ? o->frame_len : ffx_default_frame_len(info.sample_rate, info.channels);
    info.total_frames = UINT64_MAX;
    info.md5_valid = 0;
    info.level = o->level;
    info.encoder_version = FFX_VERSION_NUM;
    uint32_t head_len = (uint32_t)w.head.n;
    size_t hsz = ffx_header_size(head_len);
    uint8_t *hbuf = (uint8_t *)malloc(hsz);
    int rc = 1;
    int T = o->threads;
    /* two batches of T jobs: one being encoded by workers while the main
       thread reads (and hashes) the next one */
    enc_job *jobs = (enc_job *)calloc((size_t)T * 2, sizeof(enc_job));
    uint64_t *offs = NULL; size_t noffs = 0, coffs = 0;
    if (!hbuf || !jobs) { err("out of memory"); goto done; }
    ffx_write_header(hbuf, &info, w.head.p, head_len, 0, 0, 0);
    if (write_all(fo, hbuf, hsz)) { err("%s: write error", outpath); goto done; }
    uint64_t pos = hsz;

    size_t fsamples = (size_t)info.frame_len * info.channels;
    for (int t = 0; t < 2 * T; t++) {
        jobs[t].info = &info; jobs[t].level = o->level; jobs[t].verify = o->verify;
        jobs[t].raw = (uint8_t *)malloc((size_t)info.frame_len * w.block_align);
        jobs[t].pcm = (int32_t *)malloc(fsamples * sizeof(int32_t));
        jobs[t].chk = o->verify ? (int32_t *)malloc(fsamples * sizeof(int32_t)) : NULL;
        jobs[t].out_cap = ffx_frame_max_bytes(&info, info.frame_len);
        jobs[t].out = (uint8_t *)malloc(jobs[t].out_cap);
        if (!jobs[t].raw || !jobs[t].pcm || !jobs[t].out || (o->verify && !jobs[t].chk)) { err("out of memory"); goto done; }
    }
    ffx_md5 md5; ffx_md5_init(&md5);
    uint64_t total = 0;
    double t0 = now_sec();
    uint64_t in_bytes = 0;
    int last_pct = -1, eof = 0;
    int cur = 0;
    int nj = read_batch(&w, jobs, T, info.frame_len, &md5, &in_bytes, &eof);
    while (nj) {
        enc_job *B = jobs + (size_t)cur * T;
        if (T > 1) for (int k = 0; k < nj; k++) if (ffx_thread_create(&B[k].th, enc_worker, &B[k])) { enc_worker(&B[k]); B[k].th = 0; }
        int next = eof ? 0 : read_batch(&w, jobs + (size_t)(cur ^ 1) * T, T, info.frame_len, &md5, &in_bytes, &eof);
        if (T > 1) { for (int k = 0; k < nj; k++) if (B[k].th) ffx_thread_join(B[k].th); }
        else for (int k = 0; k < nj; k++) enc_worker(&B[k]);
        for (int k = 0; k < nj; k++) {
            if (B[k].failed) { err("%s: %s at sample %llu", inpath, B[k].failed == 2 ? "VERIFY FAILED" : "encoding failed", (unsigned long long)total); goto done; }
            if (noffs == coffs) { coffs = coffs ? coffs * 2 : 1024; uint64_t *q = (uint64_t *)realloc(offs, coffs * sizeof(uint64_t)); if (!q) { err("out of memory"); goto done; } offs = q; }
            offs[noffs++] = pos;
            if (write_all(fo, B[k].out, B[k].out_len)) { err("%s: write error", outpath); goto done; }
            pos += B[k].out_len;
            total += B[k].n;
        }
        if (w.data_len != UINT64_MAX && w.data_len && !g_quiet) {
            int pct = (int)(100.0 * (double)in_bytes / (double)w.data_len);
            if (pct != last_pct) { msg("\r  %3d%%", pct); last_pct = pct; }
        }
        cur ^= 1; nj = next;
    }
    /* tail: partial frame bytes + everything after the data chunk */
    bytes tail = {0};
    if (w.partial_n) bytes_add(&tail, w.partial, w.partial_n);
    if (w.leftover) {
        uint8_t tmp[256];
        size_t r = fread(tmp, 1, w.leftover, fi);
        bytes_add(&tail, tmp, r);
    }
    if (w.data_len != UINT64_MAX) {
        uint8_t tmp[65536]; size_t r;
        while ((r = fread(tmp, 1, sizeof tmp, fi)) > 0) {
            if (bytes_add(&tail, tmp, r) || tail.n > (64u << 20)) { err("%s: too much trailing data", inpath); free(tail.p); goto done; }
        }
    }
    uint64_t seek_off = pos;
    size_t stsz = ffx_seek_table_size((uint32_t)noffs);
    uint8_t *st = (uint8_t *)malloc(stsz);
    if (!st) { err("out of memory"); free(tail.p); goto done; }
    ffx_write_seek_table(st, offs, (uint32_t)noffs);
    if (write_all(fo, st, stsz)) { err("%s: write error", outpath); free(st); free(tail.p); goto done; }
    free(st);
    pos += stsz;
    uint64_t tail_off = pos;
    if (tail.n && write_all(fo, tail.p, tail.n)) { err("%s: write error", outpath); free(tail.p); goto done; }
    pos += tail.n;
    {   /* APEv2 tag: RIFF INFO from the source, then --tag / --picture */
        ffx_tags *tg = ffx_tags_new();
        if (!tg) { err("out of memory"); free(tail.p); goto done; }
        if (!o->no_wav_tags) { import_riff_info(tg, w.head.p, w.head.n); import_riff_info(tg, tail.p, tail.n); }
        if (apply_tag_ops(tg, o->ops, o->nops)) { ffx_tags_free(tg); free(tail.p); goto done; }
        size_t tn = 0;
        uint8_t *tb = ffx_tags_serialize(tg, &tn);
        ffx_tags_free(tg);
        if (tn && write_all(fo, tb, tn)) { err("%s: write error", outpath); free(tb); free(tail.p); goto done; }
        free(tb);
        pos += tn;
    }
    info.total_frames = total;
    info.md5_valid = 1;
    ffx_md5_final(&md5, info.md5);
    ffx_write_header(hbuf, &info, w.head.p, head_len, seek_off, tail_off, (uint32_t)tail.n);
    free(tail.p);
    if (fseeko(fo, 0, SEEK_SET) || write_all(fo, hbuf, FFX_HEADER_FIXED)) { err("%s: cannot update header", outpath); goto done; }
    if (fclose(fo)) { fo = NULL; err("%s: write error", outpath); goto done; }
    fo = NULL;
    double dt = now_sec() - t0;
    uint64_t src_size = w.head.n + in_bytes + tail.n;
    msg("\r%s -> %s  %.2f%%  %.1fx realtime  %.1f MB/s%s\n", inpath, outpath,
        src_size ? 100.0 * (double)pos / (double)src_size : 0.0,
        dt > 0 ? (double)total / info.sample_rate / dt : 0.0, dt > 0 ? in_bytes / dt / 1e6 : 0.0,
        o->verify ? "  verified" : "");
    rc = 0;
done:
    if (fo) { fclose(fo); ffx_remove(outpath); }
    if (fi && fi != stdin) fclose(fi);
    for (int t = 0; jobs && t < 2 * T; t++) { free(jobs[t].raw); free(jobs[t].pcm); free(jobs[t].chk); free(jobs[t].out); }
    free(jobs); free(offs); free(hbuf); free(w.head.p);
    return rc;
}

/* ------------------------------------------------------------------ */
/* Decoder                                                             */
/* ------------------------------------------------------------------ */
typedef struct { FILE *f; } sio;
static size_t sio_read(void *c, void *b, size_t n) { sio *s = (sio *)c; size_t r = fread(b, 1, n, s->f); return (r == 0 && ferror(s->f)) ? (size_t)-1 : r; }
static int sio_seek(void *c, uint64_t p) { sio *s = (sio *)c; return fseeko(s->f, (int64_t)p, SEEK_SET); }

typedef struct {
    const ffx_info *info;
    uint8_t *in; size_t in_len;
    int32_t *pcm; uint8_t *raw;
    uint64_t first; uint32_t nf;
    long n;
    ffx_thread th;
} dec_job;

static void *dec_worker(void *p) {
    dec_job *j = (dec_job *)p;
    size_t ns = (size_t)j->nf * j->info->channels;
    j->n = j->in_len ? ffx_decode_frame(j->info, j->in, j->in_len, j->pcm, j->info->frame_len) : FFX_ERR_CORRUPT;
    if (j->n != (long)j->nf) {             /* lost or damaged: conceal with silence */
        if (j->n >= 0) j->n = FFX_ERR_CORRUPT;
        memset(j->pcm, 0, ns * sizeof(int32_t));
    }
    ffx_pack(j->info, j->pcm, j->raw, ns);
    return NULL;
}

/* read up to T compressed frames; returns count, -1 on I/O error */
static int read_cbatch(ffx_decoder *d, dec_job *jobs, int T, size_t cap, int *end) {
    int nj = 0;
    while (nj < T && !*end) {
        dec_job *j = &jobs[nj];
        int r = ffx_decoder_read_frame(d, j->in, cap, &j->in_len, &j->first, &j->nf);
        if (r < 0) return -1;
        if (r == 0) { *end = 1; break; }
        nj++;
    }
    return nj;
}

/* damaged sample ranges, merged when adjacent */
typedef struct { uint64_t *a; size_t n, cap; } ranges;
static void ranges_add(ranges *r, uint64_t first, uint64_t len) {
    if (r->n && r->a[2 * r->n - 2] + r->a[2 * r->n - 1] == first) { r->a[2 * r->n - 1] += len; return; }
    if (r->n == r->cap) {
        size_t c = r->cap ? r->cap * 2 : 16;
        uint64_t *q = (uint64_t *)realloc(r->a, c * 2 * sizeof(uint64_t));
        if (!q) return;
        r->a = q; r->cap = c;
    }
    r->a[2 * r->n] = first; r->a[2 * r->n + 1] = len; r->n++;
}

static void fmt_time(char *o, size_t on, uint64_t samples, uint32_t rate) {
    uint64_t ms = (uint64_t)((double)samples * 1000.0 / rate + 0.5);
    unsigned h = (unsigned)(ms / 3600000), m = (unsigned)(ms / 60000 % 60), s = (unsigned)(ms / 1000 % 60), f = (unsigned)(ms % 1000);
    if (h) snprintf(o, on, "%u:%02u:%02u.%03u", h, m, s, f);
    else snprintf(o, on, "%u:%02u.%03u", m, s, f);
}

static void report_damage(const char *path, const ranges *rg, const ffx_info *info) {
    uint64_t tot = 0;
    for (size_t k = 0; k < rg->n; k++) tot += rg->a[2 * k + 1];
    fprintf(stderr, "%s: DAMAGED  %zu range%s, %.3f s replaced with silence\n", path, rg->n, rg->n == 1 ? "" : "s",
            (double)tot / info->sample_rate);
    for (size_t k = 0; k < rg->n && k < 50; k++) {
        char a[32], b[32];
        fmt_time(a, sizeof a, rg->a[2 * k], info->sample_rate);
        fmt_time(b, sizeof b, rg->a[2 * k] + rg->a[2 * k + 1], info->sample_rate);
        fprintf(stderr, "  %s - %s  (%.3f s, samples %llu-%llu)\n", a, b, (double)rg->a[2 * k + 1] / info->sample_rate,
                (unsigned long long)rg->a[2 * k], (unsigned long long)(rg->a[2 * k] + rg->a[2 * k + 1] - 1));
    }
    if (rg->n > 50) fprintf(stderr, "  ... %zu more\n", rg->n - 50);
}

/* Decode (or test) one file. Damaged frames are replaced by silence and listed;
 * the output keeps its full length. Exit status: 0 if the audio is bit-exact
 * (decode) or the file is fully intact (test), 1 otherwise. */
static int decode_file(const char *inpath, const char *outpath, int threads, int test, int force) {
    FILE *fi = open_in(inpath);
    if (!fi) { err("%s: %s", inpath, strerror(errno)); return 1; }
    sio s = { fi };
    ffx_io io = { &s, sio_read, is_seekable(fi) ? sio_seek : NULL };
    int e = 0;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) { err("%s: %s", inpath, ffx_strerror(e)); if (fi != stdin) fclose(fi); return 1; }
    const ffx_info *info = ffx_decoder_info(d);
    uint32_t head_len; const uint8_t *head = ffx_decoder_head(d, &head_len);
    FILE *fo = NULL;
    int rc = 1, keep = 0;
    dec_job *jobs = NULL;
    ranges rg = {0};
    if (!test) {
        if (!strcmp(outpath, "-")) {
#ifdef _WIN32
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            fo = stdout;
        } else {
            if (!force && file_exists(outpath)) { err("%s exists (use -y to overwrite)", outpath); goto done; }
            fo = ffx_fopen(outpath, "wb");
            if (!fo) { err("%s: %s", outpath, strerror(errno)); goto done; }
        }
        if (head_len && write_all(fo, head, head_len)) { err("write error"); goto done; }
    }
    int T = threads;
    jobs = (dec_job *)calloc((size_t)T * 2, sizeof(dec_job));
    if (!jobs) goto done;
    size_t cap = ffx_frame_max_bytes(info, info->frame_len);
    size_t fs = (size_t)info->frame_len * info->channels;
    for (int t = 0; t < 2 * T; t++) {
        jobs[t].info = info;
        jobs[t].in = (uint8_t *)malloc(cap);
        jobs[t].pcm = (int32_t *)malloc(fs * sizeof(int32_t));
        jobs[t].raw = (uint8_t *)malloc(fs * ffx_bytes_per_sample(info));
        if (!jobs[t].in || !jobs[t].pcm || !jobs[t].raw) { err("out of memory"); goto done; }
    }
    ffx_md5 md5; ffx_md5_init(&md5);
    uint64_t total = 0;
    double t0 = now_sec();
    int end = 0, fatal = 0;
    int cur = 0, prev = -1, prev_nj = 0;
    int nj = read_cbatch(d, jobs, T, cap, &end);
    if (nj < 0) { err("%s: read error", inpath); goto done; }
    for (;;) {
        dec_job *B = jobs + (size_t)cur * T;
        if (nj && T > 1) for (int k = 0; k < nj; k++) if (ffx_thread_create(&B[k].th, dec_worker, &B[k])) { dec_worker(&B[k]); B[k].th = 0; }
        if (prev_nj) {   /* hash + write the previous batch while workers run */
            dec_job *P = jobs + (size_t)prev * T;
            for (int k = 0; k < prev_nj && !fatal; k++) {
                if (P[k].n < 0) ranges_add(&rg, P[k].first, P[k].nf);
                size_t bytes_n = (size_t)P[k].nf * info->channels * ffx_bytes_per_sample(info);
                ffx_md5_update(&md5, P[k].raw, bytes_n);
                if (fo && write_all(fo, P[k].raw, bytes_n)) { err("write error"); fatal = 1; break; }
                total += P[k].nf;
            }
        }
        int next = 0;
        if (!end && !fatal && nj) {
            next = read_cbatch(d, jobs + (size_t)(cur ^ 1) * T, T, cap, &end);
            if (next < 0) { err("%s: read error", inpath); fatal = 1; next = 0; }
        }
        if (nj) {
            if (T > 1) { for (int k = 0; k < nj; k++) if (B[k].th) ffx_thread_join(B[k].th); }
            else for (int k = 0; k < nj; k++) dec_worker(&B[k]);
        }
        if (fatal || !nj) break;
        prev = cur; prev_nj = nj;
        cur ^= 1; nj = next;
    }
    if (fatal) goto done;
    keep = 1;   /* from here on the output is complete (possibly with concealed gaps) */
    int damaged = rg.n > 0;
    if (info->total_frames != UINT64_MAX && total != info->total_frames) {
        err("%s: length mismatch (%llu of %llu samples)", inpath, (unsigned long long)total, (unsigned long long)info->total_frames);
        damaged = 1;
    }
    /* restore trailing wrapper bytes */
    uint8_t *tail = NULL; uint32_t tl = 0;
    if (ffx_decoder_read_tail(d, &tail, &tl)) { err("%s: trailer missing or unreadable (file truncated?)", inpath); damaged = 1; tail = NULL; tl = 0; }
    if (fo && tl && write_all(fo, tail, tl)) { free(tail); err("write error"); keep = 0; goto done; }
    free(tail);
    uint64_t fixed = ffx_decoder_repaired_headers(d);
    int idx_bad = ffx_decoder_seek_table_damaged(d) || fixed;
    uint8_t dig[16];
    ffx_md5_final(&md5, dig);
    double dt = now_sec() - t0;
    int md5_ok = info->md5_valid && !memcmp(dig, info->md5, 16);
    double speed = dt > 0 ? (double)total / info->sample_rate / dt : 0.0;
    if (rg.n) report_damage(inpath, &rg, info);
    if (ffx_decoder_seek_table_damaged(d)) msg("%s: warning: seek table damaged (audio not affected; seeking is slower)\n", inpath);
    if (fixed) msg("%s: warning: %llu frame header%s damaged and repaired from the seek table (audio not affected)\n", inpath, (unsigned long long)fixed, fixed == 1 ? "" : "s");
    if (info->md5_valid && !md5_ok && !rg.n) { err("%s: MD5 MISMATCH", inpath); damaged = 1; }
    if (!damaged && !idx_bad) {
        if (test) msg("%s: OK%s  (%.1fx realtime)\n", inpath, md5_ok ? " (MD5 verified)" : "", speed);
        else msg("%s -> %s  OK%s  (%.1fx realtime)\n", inpath, outpath, md5_ok ? " (MD5 verified)" : "", speed);
    } else if (!test) {
        msg("%s -> %s  %s\n", inpath, outpath, md5_ok ? "audio OK (MD5 verified)" : "written with damaged parts replaced by silence");
    }
    rc = test ? (damaged || idx_bad || (info->md5_valid && !md5_ok)) : !(md5_ok || (!info->md5_valid && !damaged));
done:
    if (fo && fo != stdout) {
        if (fclose(fo) && keep) { err("write error"); keep = 0; rc = 1; }
        if (!keep) ffx_remove(outpath);
    } else if (fo) fflush(fo);
    for (int t = 0; jobs && t < 2 * T; t++) { free(jobs[t].in); free(jobs[t].pcm); free(jobs[t].raw); }
    free(jobs); free(rg.a);
    ffx_decoder_close(d);
    if (fi != stdin) fclose(fi);
    return rc;
}

static const char *pic_type(const uint8_t *d, uint32_t n) {
    if (n >= 3 && d[0] == 0xFF && d[1] == 0xD8 && d[2] == 0xFF) return "JPEG";
    if (n >= 8 && !memcmp(d, "\x89PNG\r\n\x1a\n", 8)) return "PNG";
    if (n >= 6 && (!memcmp(d, "GIF87a", 6) || !memcmp(d, "GIF89a", 6))) return "GIF";
    if (n >= 12 && !memcmp(d, "RIFF", 4) && !memcmp(d + 8, "WEBP", 4)) return "WebP";
    if (n >= 2 && d[0] == 'B' && d[1] == 'M') return "BMP";
    return "binary";
}

static void print_size(double b) {
    if (b >= 1048576.0) printf("%.2f MiB", b / 1048576.0);
    else if (b >= 1024.0) printf("%.1f KiB", b / 1024.0);
    else printf("%.0f bytes", b);
}

static int info_file(const char *inpath) {
    static const char *spk[] = { "FL", "FR", "FC", "LFE", "BL", "BR", "FLC", "FRC", "BC", "SL", "SR", "TC", "TFL", "TFC", "TFR", "TBL", "TBC", "TBR" };
    static const char *lvl[] = { "fast", "normal", "high", "extra", "insane" };
    FILE *fi = open_in(inpath);
    if (!fi) { err("%s: %s", inpath, strerror(errno)); return 1; }
    sio s = { fi };
    int seekable = is_seekable(fi);
    ffx_io io = { &s, sio_read, seekable ? sio_seek : NULL };
    int e = 0;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) { err("%s: %s", inpath, ffx_strerror(e)); if (fi != stdin) fclose(fi); return 1; }
    const ffx_info *i = ffx_decoder_info(d);
    uint32_t hl; ffx_decoder_head(d, &hl);
    uint64_t toff; uint32_t tl; ffx_decoder_tail_info(d, &toff, &tl);
    int64_t fsize = 0;
    if (seekable) { fseeko(fi, 0, SEEK_END); fsize = ftello(fi); }
    double wav_bytes = (double)i->total_frames * i->channels * (i->bits / 8) + hl + tl;
    char t[32];
    fmt_time(t, sizeof t, i->total_frames, i->sample_rate);
    printf("%s\n", inpath);
    printf("  Audio       : %d-bit %s, %d ch", i->bits, i->sample_type == FFX_TYPE_FLOAT ? "float" : "integer", i->channels);
    if (i->channel_mask) {
        printf(" (");
        int first = 1;
        for (int k = 0; k < 18; k++) if (i->channel_mask & (1u << k)) { printf("%s%s", first ? "" : " ", spk[k]); first = 0; }
        printf(")");
    }
    printf(", %u Hz\n", i->sample_rate);
    if (i->total_frames != UINT64_MAX) printf("  Duration    : %s (%llu samples)\n", t, (unsigned long long)i->total_frames);
    else printf("  Duration    : unknown (unfinished file)\n");
    if (fsize) {
        printf("  Size        : ");
        print_size((double)fsize);
        printf(", %.2f%% of WAV", 100.0 * (double)fsize / wav_bytes);
        double br = ffx_decoder_bitrate(d);
        if (br > 0) printf(", %.0f kbps", br / 1000.0);
        printf("\n");
    }
    printf("  Encoder     : ");
    if (i->encoder_version) printf("FloatFlux %u.%u.%u", (unsigned)(i->encoder_version >> 16), (unsigned)(i->encoder_version >> 8 & 255), (unsigned)(i->encoder_version & 255));
    else printf("FloatFlux");
    if (i->level >= 0) printf(", level %d (%s)", i->level, i->level < 5 ? lvl[i->level] : "?");
    printf("\n");
    uint64_t nfr = i->total_frames == UINT64_MAX ? 0 : (i->total_frames + i->frame_len - 1) / i->frame_len;
    printf("  Frames      : %llu x %u samples (%.2f s)", (unsigned long long)nfr, i->frame_len, (double)i->frame_len / i->sample_rate);
    if (seekable) printf(", seek table %s", ffx_decoder_seek_table_damaged(d) ? "DAMAGED" : "OK");
    printf("\n");
    if (hl || tl) printf("  WAV chunks  : %u bytes before, %u bytes after the audio (restored on decode)\n", hl, tl);
    printf("  MD5         : ");
    if (i->md5_valid) { for (int k = 0; k < 16; k++) printf("%02x", i->md5[k]); printf("\n"); } else printf("(none)\n");
    if (seekable) {
        ffx_tags *tg = NULL;
        int r = ffx_tags_read(&io, ffx_decoder_stream_end(d), (uint64_t)fsize, &tg, NULL);
        if (r < 0) printf("  Tags        : damaged APEv2 tag\n");
        else if (r > 0 && ffx_tags_count(tg)) {
            printf("  Tags (APEv2):\n");
            int w = 10;
            for (int k = 0; k < ffx_tags_count(tg); k++) { int l = (int)strlen(ffx_tags_key(tg, k)); if (l > w && l <= 24) w = l; }
            for (int k = 0; k < ffx_tags_count(tg); k++) {
                uint32_t n; int bin;
                const uint8_t *v = ffx_tags_value(tg, k, &n, &bin);
                printf("    %-*s : ", w, ffx_tags_key(tg, k));
                if (!bin) {
                    for (uint32_t z = 0; z < n; z++) { if (v[z]) putchar(v[z]); else printf(" / "); }
                    printf("\n");
                } else {
                    const char *fn = NULL; uint32_t pn = 0;
                    const uint8_t *pd = ffx_tags_get_picture(tg, ffx_tags_key(tg, k), &fn, &pn);
                    if (pd) { printf("%s%s%s, ", fn && *fn ? fn : "", fn && *fn ? ", " : "", pic_type(pd, pn)); print_size(pn); printf("\n"); }
                    else { printf("binary, "); print_size(n); printf("\n"); }
                }
            }
        }
        ffx_tags_free(tg);
    }
    ffx_decoder_close(d);
    if (fi != stdin) fclose(fi);
    return 0;
}

static int edit_file(const char *path, const tag_op *ops, int nops) {
    ffx_tags *t = NULL;
    int r = ffx_file_read_tags(path, &t);
    if (r < 0) { err("%s: %s", path, ffx_strerror(r)); return 1; }
    if (apply_tag_ops(t, ops, nops)) { ffx_tags_free(t); return 1; }
    r = ffx_file_write_tags(path, t);
    if (r < 0) { err("%s: cannot write tags (%s)", path, ffx_strerror(r)); ffx_tags_free(t); return 1; }
    msg("%s: tags updated (%d item%s)\n", path, ffx_tags_count(t), ffx_tags_count(t) == 1 ? "" : "s");
    ffx_tags_free(t);
    return 0;
}

/* ------------------------------------------------------------------ */
static void usage(void) {
    fprintf(stderr,
        "FloatFlux %s - lossless audio compressor for 32-bit float and integer PCM\n\n"
        "usage: ffx [options] file.wav ...        encode to file.ffx\n"
        "       ffx -d [options] file.ffx ...     decode to file.wav\n"
        "       ffx -t file.ffx ...               test integrity (CRC + MD5)\n"
        "       ffx -i file.ffx ...               show stream info and tags\n"
        "       ffx -e [tag options] file.ffx ... edit tags in place\n\n"
        "options:\n"
        "  -0 .. -4       compression level: 0 fast, 1 normal (default), 2 high,\n"
        "                 3 extra (slow encode), 4 insane (very slow encode)\n"
        "  -o PATH        output file (single input only; '-' = stdout for -d)\n"
        "  -j N           worker threads (default: all cores)\n"
        "  -v             verify: decode every frame after encoding and compare\n"
        "  -y             overwrite existing output files\n"
        "  -q             quiet\n"
        "  --frame N      samples per frame (advanced)\n\n"
        "tags (encode and -e; APEv2, applied in order):\n"
        "  --tag KEY=VALUE           set a text tag (empty value removes it)\n"
        "  --picture FILE            set the front cover (\"Cover Art (Front)\")\n"
        "  --picture KEY=FILE        set another picture, e.g. \"Cover Art (Back)=back.jpg\"\n"
        "  --remove-tag KEY          remove a tag or picture\n"
        "  --clear-tags              remove all tags and pictures\n"
        "  --no-wav-tags             do not import the WAV file's LIST/INFO tags\n\n"
        "damaged files: -d and -t keep going; lost parts are replaced with silence and\n"
        "listed by time. input '-' reads from stdin (requires -o).\n", FFX_VERSION_STRING);
}

static char *replace_ext(const char *path, const char *ext) {
    const char *dot = strrchr(path, '.');
    const char *sl1 = strrchr(path, '/'), *sl2 = strrchr(path, '\\');
    const char *sl = sl1 > sl2 ? sl1 : sl2;
    size_t base = (dot && (!sl || dot > sl)) ? (size_t)(dot - path) : strlen(path);
    char *o = (char *)malloc(base + strlen(ext) + 1);
    if (!o) return NULL;
    memcpy(o, path, base); strcpy(o + base, ext);
    return o;
}

static int ffx_main(int argc, char **argv) {
    enum { ENC, DEC, TEST, INFO, EDIT } mode = ENC;
    enc_opts o;
    memset(&o, 0, sizeof o);
    o.level = FFX_LEVEL_DEFAULT;
    const char *outpath = NULL;
    const char **files = (const char **)calloc((size_t)argc, sizeof(char *));
    tag_op *ops = (tag_op *)calloc((size_t)argc, sizeof(tag_op));
    int nfiles = 0, nops = 0;
    if (!files || !ops) return 1;
    for (int a = 1; a < argc; a++) {
        const char *s = argv[a];
        if (s[0] == '-' && s[1]) {
            if (!strcmp(s, "-d")) mode = DEC;
            else if (!strcmp(s, "-t")) mode = TEST;
            else if (!strcmp(s, "-i")) mode = INFO;
            else if (!strcmp(s, "-e")) mode = EDIT;
            else if ((!strcmp(s, "--tag") || !strcmp(s, "--picture")) && a + 1 < argc) {
                int pic = s[2] == 'p';
                char *kv = argv[++a], *eq = strchr(kv, '=');
                if (!pic && !eq) { err("--tag needs KEY=VALUE"); return 2; }
                tag_op *t = &ops[nops++];
                t->kind = pic ? TAG_PICTURE : TAG_SET;
                if (eq) { *eq = 0; t->key = kv; t->val = eq + 1; }
                else { t->key = NULL; t->val = kv; }
            }
            else if (!strcmp(s, "--remove-tag") && a + 1 < argc) { ops[nops].kind = TAG_REMOVE; ops[nops++].key = argv[++a]; }
            else if (!strcmp(s, "--clear-tags")) ops[nops++].kind = TAG_CLEAR;
            else if (!strcmp(s, "--no-wav-tags")) o.no_wav_tags = 1;
            else if (s[1] >= '0' && s[1] <= '4' && !s[2]) o.level = s[1] - '0';
            else if (!strcmp(s, "-o") && a + 1 < argc) outpath = argv[++a];
            else if (!strcmp(s, "-j") && a + 1 < argc) o.threads = atoi(argv[++a]);
            else if (s[1] == 'j' && s[2] >= '0' && s[2] <= '9') o.threads = atoi(s + 2);
            else if (!strcmp(s, "-v")) o.verify = 1;
            else if (!strcmp(s, "-y")) o.force = 1;
            else if (!strcmp(s, "-q")) g_quiet = 1;
            else if (!strcmp(s, "--frame") && a + 1 < argc) o.frame_len = (uint32_t)atoi(argv[++a]);
            else if (!strcmp(s, "-h") || !strcmp(s, "--help")) { usage(); return 0; }
            else if (!strcmp(s, "--version")) { printf("ffx %s (%s)\n", FFX_VERSION_STRING, ffx_simd()); return 0; }
            else { err("unknown option %s", s); usage(); return 2; }
        } else files[nfiles++] = s;
    }
    if (!nfiles) { usage(); return 2; }
    o.ops = ops; o.nops = nops;
    if (mode == EDIT && !nops) { err("-e needs --tag, --picture, --remove-tag or --clear-tags"); return 2; }
    if (outpath && nfiles > 1) { err("-o requires a single input"); return 2; }
    if (o.threads <= 0) o.threads = ffx_cpu_count();
    if (o.threads > 64) o.threads = 64;
    if (o.frame_len && (o.frame_len < 256 || o.frame_len > (1u << 22))) { err("--frame must be 256..4194304"); return 2; }
    int fails = 0;
    for (int k = 0; k < nfiles; k++) {
        const char *in = files[k];
        if (!strcmp(in, "-") && !outpath && (mode == ENC || mode == DEC)) { err("stdin input requires -o"); return 2; }
        char *def = NULL;
        switch (mode) {
        case ENC: def = outpath ? NULL : replace_ext(in, ".ffx"); fails += encode_file(in, outpath ? outpath : def, &o); break;
        case DEC: def = outpath ? NULL : replace_ext(in, ".wav"); fails += decode_file(in, outpath ? outpath : def, o.threads, 0, o.force); break;
        case TEST: fails += decode_file(in, NULL, o.threads, 1, 0); break;
        case INFO: fails += info_file(in); break;
        case EDIT: fails += edit_file(in, ops, nops); break;
        }
        free(def);
    }
    free(files); free(ops);
    return fails ? 1 : 0;
}

#ifdef _WIN32
/* UTF-8 arguments and console output, whatever the ANSI code page */
int wmain(int argc, wchar_t **wargv) {
    SetConsoleOutputCP(CP_UTF8);
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!argv) return 1;
    for (int k = 0; k < argc; k++) {
        int n = WideCharToMultiByte(CP_UTF8, 0, wargv[k], -1, NULL, 0, NULL, NULL);
        argv[k] = (char *)malloc(n > 0 ? (size_t)n : 1);
        if (!argv[k]) return 1;
        if (n <= 0 || !WideCharToMultiByte(CP_UTF8, 0, wargv[k], -1, argv[k], n, NULL, NULL)) argv[k][0] = 0;
    }
    return ffx_main(argc, argv);
}
#else
int main(int argc, char **argv) { return ffx_main(argc, argv); }
#endif
