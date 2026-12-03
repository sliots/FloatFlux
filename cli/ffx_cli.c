/* ffx - FloatFlux command line encoder / decoder */
#define _FILE_OFFSET_BITS 64
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L   /* fseeko, clock_gettime, sysconf, utimensat */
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
#define isatty _isatty
#define fileno _fileno
#else
#include <sys/stat.h>
#include <fcntl.h>
#include <unistd.h>
#endif

/* ------------------------------------------------------------------ */
static int g_quiet = 0, g_progress = 0;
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
    return (double)GetTickCount64() / 1000.0;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9;
#endif
}
/* percentage on a terminal; erased by the result line */
static void progress(int *last, double done, double total) {
    if (!g_progress || g_quiet || total <= 0) return;
    int pct = (int)(100.0 * done / total);
    if (pct > 100) pct = 100;
    if (pct != *last) { fprintf(stderr, "\r  %3d%%", pct); *last = pct; }
}
static void progress_clear(int last) { if (last >= 0 && g_progress && !g_quiet) fprintf(stderr, "\r      \r"); }

#include "ffx_input.h"
#include "ffx_loudness.h"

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
static int write_all(FILE *f, const void *p, size_t n) { return fwrite(p, 1, n, f) == n ? 0 : -1; }

#ifdef _WIN32
static wchar_t *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    wchar_t *w = n > 0 ? (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n) : NULL;
    if (w && !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) { free(w); w = NULL; }
    return w;
}
static char *narrow(const wchar_t *w) {
    int n = WideCharToMultiByte(CP_UTF8, 0, w, -1, NULL, 0, NULL, NULL);
    char *s = n > 0 ? (char *)malloc((size_t)n) : NULL;
    if (s && !WideCharToMultiByte(CP_UTF8, 0, w, -1, s, n, NULL, NULL)) { free(s); s = NULL; }
    return s;
}
#endif

static int is_dir(const char *p) {
#ifdef _WIN32
    wchar_t *w = widen(p);
    DWORD a = w ? GetFileAttributesW(w) : INVALID_FILE_ATTRIBUTES;
    free(w);
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(p, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

/* modification / access time of src -> dst */
static void copy_times(const char *src, const char *dst) {
#ifdef _WIN32
    wchar_t *ws = widen(src), *wd = widen(dst);
    HANDLE a = ws ? CreateFileW(ws, GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    HANDLE b = wd ? CreateFileW(wd, FILE_WRITE_ATTRIBUTES, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL) : INVALID_HANDLE_VALUE;
    FILETIME c, ac, m;
    if (a != INVALID_HANDLE_VALUE && b != INVALID_HANDLE_VALUE && GetFileTime(a, &c, &ac, &m)) SetFileTime(b, NULL, &ac, &m);
    if (a != INVALID_HANDLE_VALUE) CloseHandle(a);
    if (b != INVALID_HANDLE_VALUE) CloseHandle(b);
    free(ws); free(wd);
#else
    struct stat st;
    if (stat(src, &st)) return;
    struct timespec ts[2];
#if defined(__APPLE__)
    ts[0] = st.st_atimespec; ts[1] = st.st_mtimespec;
#else
    ts[0] = st.st_atim; ts[1] = st.st_mtim;
#endif
    utimensat(AT_FDCWD, dst, ts, 0);
#endif
}

static const char *base_name(const char *p) {
    const char *a = strrchr(p, '/'), *b = strrchr(p, '\\');
    const char *s = a > b ? a : b;
    return s ? s + 1 : p;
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

/* output path: explicit, or input with a new extension, optionally inside outdir */
static char *out_name(const char *in, const char *explicit_out, const char *outdir, const char *ext) {
    if (explicit_out) { char *o = (char *)malloc(strlen(explicit_out) + 1); if (o) strcpy(o, explicit_out); return o; }
    char *r = replace_ext(!strcmp(in, "-") ? "stdin" : in, ext);
    if (!r || !outdir) return r;
    const char *b = base_name(r);
    size_t dl = strlen(outdir);
    int sep = dl && (outdir[dl - 1] == '/' || outdir[dl - 1] == '\\');
    char *o = (char *)malloc(dl + 1 + strlen(b) + 1);
    if (o) sprintf(o, "%s%s%s", outdir, sep ? "" : "/", b);
    free(r);
    return o;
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

/* ------------------------------------------------------------------ */
/* Tags                                                                */
/* ------------------------------------------------------------------ */
enum { TAG_SET, TAG_PICTURE, TAG_REMOVE, TAG_CLEAR };
typedef struct { int kind, from_file; const char *key, *val; } tag_op;

static int apply_tag_ops(ffx_tags *t, const tag_op *ops, int n) {
    for (int i = 0; i < n; i++) {
        const tag_op *o = &ops[i];
        if (o->kind == TAG_CLEAR) { while (ffx_tags_count(t)) ffx_tags_remove(t, ffx_tags_key(t, 0)); }
        else if (o->kind == TAG_REMOVE) ffx_tags_remove(t, o->key);
        else if (o->kind == TAG_SET && !o->from_file) { if (ffx_tags_set(t, o->key, o->val)) { err("invalid tag key '%s'", o->key); return -1; } }
        else if (o->kind == TAG_SET) {
            uint8_t *d = NULL; size_t n2 = 0, tl = 0;
            if (read_whole(o->val, &d, &n2)) { err("%s: cannot read (max 16 MB)", o->val); return -1; }
            char *txt = text_to_utf8(d, n2, &tl);
            free(d);
            int r = txt ? ffx_tags_set_text(t, o->key, txt, (uint32_t)tl) : FFX_ERR_MEMORY;
            free(txt);
            if (r) { err("cannot set tag '%s' from %s", o->key, o->val); return -1; }
        } else {
            uint8_t *d = NULL; size_t n2 = 0;
            if (read_whole(o->val, &d, &n2)) { err("%s: cannot read picture (max 16 MB)", o->val); return -1; }
            int r = ffx_tags_set_picture(t, o->key, base_name(o->val), d, (uint32_t)n2);
            free(d);
            if (r) { err("%s: cannot store picture", o->val); return -1; }
        }
    }
    return 0;
}

static void set_rg(ffx_tags *t, const char *which, double lufs, double peak) {
    char k[40], v[40];
    snprintf(k, sizeof k, "REPLAYGAIN_%s_GAIN", which);
    snprintf(v, sizeof v, "%.2f dB", RG_REFERENCE - lufs);
    ffx_tags_set(t, k, v);
    snprintf(k, sizeof k, "REPLAYGAIN_%s_PEAK", which);
    snprintf(v, sizeof v, "%.6f", peak);
    ffx_tags_set(t, k, v);
}

/* ------------------------------------------------------------------ */
/* Encoder                                                             */
/* ------------------------------------------------------------------ */
typedef struct {
    const ffx_info *info;
    int level, verify;
    uint8_t *raw;          /* input bytes */
    int32_t *pcm, *chk;
    uint32_t n, index;     /* frames, frame number */
    uint8_t *out; size_t out_cap, out_len;
    int failed;
    ffx_thread th;
} enc_job;

static void *enc_worker(void *p) {
    enc_job *j = (enc_job *)p;
    size_t ns = (size_t)j->n * j->info->channels;
    ffx_unpack(j->info, j->raw, j->pcm, ns);
    j->out_len = ffx_encode_frame(j->info, j->level, j->pcm, j->n, j->index, j->out, j->out_cap);
    if (!j->out_len) { j->failed = 1; return NULL; }
    if (j->verify) {
        long r = ffx_decode_frame(j->info, j->out, j->out_len, j->chk, j->n);
        if (r != (long)j->n || memcmp(j->chk, j->pcm, ns * sizeof(int32_t))) j->failed = 2;
    }
    return NULL;
}

typedef struct {
    int level, threads, verify, force, no_src_tags, keep_time, delete_src, replaygain;
    uint32_t frame_len;
    const tag_op *ops; int nops;
    raw_spec raw;
} enc_opts;

/* read up to T frames into jobs; sets *eof after the last (short or empty) frame */
static int read_batch(src_in *w, enc_job *jobs, int T, uint32_t frame_len, uint32_t *index, ffx_md5 *md5, uint64_t *in_bytes, int *eof) {
    int nj = 0;
    while (nj < T && !*eof) {
        uint32_t n = src_read(w, jobs[nj].raw, frame_len);
        if (n < frame_len) *eof = 1;
        if (!n) break;
        jobs[nj].n = n;
        jobs[nj].index = (*index)++;
        jobs[nj].failed = 0;
        ffx_md5_update(md5, jobs[nj].raw, (size_t)n * w->block_align);
        *in_bytes += (size_t)n * w->block_align;
        nj++;
    }
    return nj;
}

/* encode one file; with gm the loudness is measured and track gain written */
static int encode_file(const char *inpath, const char *outpath, const enc_opts *o, meter *gm) {
    char e[256];
    FILE *fi = open_in(inpath);
    if (!fi) { err("%s: %s", inpath, strerror(errno)); return 1; }
    src_in w;
    if (src_open(&w, fi, &o->raw, e, sizeof e)) { err("%s: %s", inpath, e); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }
    if (!o->force && file_exists(outpath)) { err("%s exists (use -y to overwrite)", outpath); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }
    FILE *fo = ffx_fopen(outpath, "wb");
    if (!fo) { err("%s: %s", outpath, strerror(errno)); if (fi != stdin) fclose(fi); free(w.head.p); return 1; }

    ffx_info info = w.info;
    info.frame_len = o->frame_len ? o->frame_len : ffx_default_frame_len(info.sample_rate, info.channels);
    info.total_frames = UINT64_MAX;
    info.md5_valid = 0;
    info.level = o->level;
    info.encoder_version = FFX_VERSION_NUM;
    info.format_version = FFX_FORMAT_VERSION;
    if (gm) meter_init(gm, &info);
    uint32_t head_len = (uint32_t)w.head.n;
    size_t hsz = ffx_header_size(head_len);
    uint8_t *hbuf = (uint8_t *)malloc(hsz);
    int rc = 1;
    int T = o->threads;
    /* two batches of T jobs: one being encoded by workers while the main
       thread reads (and hashes) the next one */
    enc_job *jobs = (enc_job *)calloc((size_t)T * 2, sizeof(enc_job));
    uint64_t *offs = NULL; size_t noffs = 0, coffs = 0;
    bytes tail = {0};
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
    uint32_t index = 0;
    int last_pct = -1, eof = 0;
    int cur = 0;
    int nj = read_batch(&w, jobs, T, info.frame_len, &index, &md5, &in_bytes, &eof);
    while (nj) {
        enc_job *B = jobs + (size_t)cur * T;
        if (T > 1) for (int k = 0; k < nj; k++) if (ffx_thread_create(&B[k].th, enc_worker, &B[k])) { enc_worker(&B[k]); B[k].th = 0; }
        int next = eof ? 0 : read_batch(&w, jobs + (size_t)(cur ^ 1) * T, T, info.frame_len, &index, &md5, &in_bytes, &eof);
        if (T > 1) { for (int k = 0; k < nj; k++) if (B[k].th) ffx_thread_join(B[k].th); }
        else for (int k = 0; k < nj; k++) enc_worker(&B[k]);
        for (int k = 0; k < nj; k++) {
            if (B[k].failed) { progress_clear(last_pct); err("%s: %s at sample %llu", inpath, B[k].failed == 2 ? "VERIFY FAILED" : "encoding failed", (unsigned long long)total); goto done; }
            if (noffs == coffs) { coffs = coffs ? coffs * 2 : 1024; uint64_t *q = (uint64_t *)realloc(offs, coffs * sizeof(uint64_t)); if (!q) { err("out of memory"); goto done; } offs = q; }
            offs[noffs++] = pos;
            if (write_all(fo, B[k].out, B[k].out_len)) { err("%s: write error", outpath); goto done; }
            if (gm) meter_feed(gm, B[k].pcm, B[k].n);
            pos += B[k].out_len;
            total += B[k].n;
        }
        if (w.data_len != UINT64_MAX) progress(&last_pct, (double)in_bytes, (double)w.data_len);
        cur ^= 1; nj = next;
    }
    progress_clear(last_pct);
    /* tail: partial frame bytes + everything after the data chunk */
    size_t tail_chunks = 0;   /* where the chunks after the audio begin in the tail */
    if (w.partial_n) bytes_add(&tail, w.partial, w.partial_n);
    if (w.leftover) {
        uint8_t tmp[256];
        size_t r = fread(tmp, 1, w.leftover, fi);
        bytes_add(&tail, tmp, r);
    }
    if (w.data_len != UINT64_MAX) {
        uint8_t tmp[65536]; size_t r;
        tail_chunks = tail.n;
        if (w.pad_align > 1) tail_chunks += (size_t)((w.pad_align - w.data_len % (uint64_t)w.pad_align) % (uint64_t)w.pad_align);
        while ((r = fread(tmp, 1, sizeof tmp, fi)) > 0) {
            if (bytes_add(&tail, tmp, r) || tail.n > (64u << 20)) { err("%s: too much trailing data", inpath); goto done; }
        }
    }
    uint64_t seek_off = pos;
    size_t stsz = ffx_seek_table_size((uint32_t)noffs);
    uint8_t *st = (uint8_t *)malloc(stsz);
    if (!st) { err("out of memory"); goto done; }
    ffx_write_seek_table(st, offs, (uint32_t)noffs);
    if (write_all(fo, st, stsz)) { err("%s: write error", outpath); free(st); goto done; }
    free(st);
    pos += stsz;
    uint64_t tail_off = pos;
    if (tail.n && write_all(fo, tail.p, tail.n)) { err("%s: write error", outpath); goto done; }
    pos += tail.n;
    double lufs = -HUGE_VAL;
    {   /* APEv2 tag: tags of the source file, then ReplayGain, then --tag / --picture */
        ffx_tags *tg = ffx_tags_new();
        if (!tg) { err("out of memory"); goto done; }
        if (!o->no_src_tags) {
            for (int pass = 0; pass < 2; pass++) {
                walk_tags(tg, info.container, w.head.p, w.head.n, w.chunks_at, pass);
                if (tail_chunks < tail.n) walk_tags(tg, info.container, tail.p, tail.n, tail_chunks, pass);
            }
        }
        if (gm) {
            lufs = meter_loudness(gm);
            if (lufs > -HUGE_VAL) set_rg(tg, "TRACK", lufs, gm->peak);
        }
        if (apply_tag_ops(tg, o->ops, o->nops)) { ffx_tags_free(tg); goto done; }
        size_t tn = 0;
        uint8_t *tb = ffx_tags_serialize(tg, &tn);
        ffx_tags_free(tg);
        if (tn && write_all(fo, tb, tn)) { err("%s: write error", outpath); free(tb); goto done; }
        free(tb);
        pos += tn;
    }
    info.total_frames = total;
    info.md5_valid = 1;
    ffx_md5_final(&md5, info.md5);
    ffx_write_header(hbuf, &info, w.head.p, head_len, seek_off, tail_off, (uint32_t)tail.n);
    if (fseeko(fo, 0, SEEK_SET) || write_all(fo, hbuf, FFX_HEADER_FIXED)) { err("%s: cannot update header", outpath); goto done; }
    if (fclose(fo)) { fo = NULL; err("%s: write error", outpath); goto done; }
    fo = NULL;
    double dt = now_sec() - t0;
    uint64_t src_size = w.head.n + in_bytes + tail.n;
    char gs[64] = "";
    if (gm && lufs > -HUGE_VAL) snprintf(gs, sizeof gs, "  %.1f LUFS, gain %+.2f dB", lufs, RG_REFERENCE - lufs);
    msg("%s -> %s  %.2f%%  %.1fx realtime  %.1f MB/s%s%s\n", inpath, outpath,
        src_size ? 100.0 * (double)pos / (double)src_size : 0.0,
        dt > 0 ? (double)total / info.sample_rate / dt : 0.0, dt > 0 ? in_bytes / dt / 1e6 : 0.0,
        o->verify ? "  verified" : "", gs);
    if (gm && lufs == -HUGE_VAL) msg("%s: too short or silent for ReplayGain\n", inpath);
    rc = 0;
done:
    if (fo) { fclose(fo); ffx_remove(outpath); }
    if (fi && fi != stdin) fclose(fi);
    for (int t = 0; jobs && t < 2 * T; t++) { free(jobs[t].raw); free(jobs[t].pcm); free(jobs[t].chk); free(jobs[t].out); }
    free(jobs); free(offs); free(hbuf); free(w.head.p); free(tail.p);
    if (!rc && strcmp(inpath, "-")) {
        if (o->keep_time) copy_times(inpath, outpath);
        if (o->delete_src && ffx_remove(inpath)) err("%s: cannot delete (%s)", inpath, strerror(errno));
    }
    return rc;
}

/* ------------------------------------------------------------------ */
/* Decoder                                                             */
/* ------------------------------------------------------------------ */
typedef struct { FILE *f; } sio;
static size_t sio_read(void *c, void *b, size_t n) { sio *s = (sio *)c; size_t r = fread(b, 1, n, s->f); return (r == 0 && ferror(s->f)) ? (size_t)-1 : r; }
static int sio_seek(void *c, uint64_t p) { sio *s = (sio *)c; return fseeko(s->f, (int64_t)p, SEEK_SET); }

/* position: samples, seconds ("12.5s") or [hh:]mm:ss[.frac]; '+' / '-' prefix */
typedef struct { int set, rel; int is_time; double v; } pos_spec;
static int parse_pos(const char *s, pos_spec *p) {
    memset(p, 0, sizeof *p);
    if (*s == '+') { p->rel = 1; s++; } else if (*s == '-') { p->rel = -1; s++; }
    if (!*s) return -1;
    char *end;
    if (strchr(s, ':')) {
        double parts[3] = {0}; int n = 0;
        const char *q = s;
        while (n < 3) {
            parts[n++] = strtod(q, &end);
            if (end == q) return -1;
            if (*end != ':') break;
            q = end + 1;
        }
        if (*end) return -1;
        double v = 0;
        for (int k = 0; k < n; k++) v = v * 60.0 + parts[k];
        p->v = v; p->is_time = 1;
    } else {
        p->v = strtod(s, &end);
        if (end == s) return -1;
        if (*end == 's' && !end[1]) p->is_time = 1;
        else if (*end) return -1;
    }
    if (p->v < 0) return -1;
    p->set = 1;
    return 0;
}
static uint64_t pos_samples(const pos_spec *p, uint32_t rate) {
    double v = p->is_time ? p->v * rate : p->v;
    return v > 1.8e19 ? UINT64_MAX : (uint64_t)(v + 0.5);
}

enum { OUT_ORIG, OUT_WAV, OUT_RAW };
typedef struct {
    int threads, test, force, fmt, keep_time, delete_src, quiet_ok;
    pos_spec skip, until;
    const char *outdir;
    meter *gm;               /* measure loudness (-g) */
} dec_opts;

typedef struct {
    const ffx_info *info, *oinfo;
    int conv;                /* output layout differs from the source layout */
    uint8_t *in; size_t in_len;
    int32_t *pcm; uint8_t *raw, *raw2;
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
    if (j->conv) ffx_pack(j->oinfo, j->pcm, j->raw2, ns);
    return NULL;
}

/* read up to T compressed frames (stopping before sample `stop`); returns count, -1 on I/O error */
static int read_cbatch(ffx_decoder *d, dec_job *jobs, int T, size_t cap, uint64_t stop, int *end) {
    int nj = 0;
    while (nj < T && !*end) {
        dec_job *j = &jobs[nj];
        int r = ffx_decoder_read_frame(d, j->in, cap, &j->in_len, &j->first, &j->nf);
        if (r < 0) return -1;
        if (r == 0 || j->first >= stop) { *end = 1; break; }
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
static int decode_file(const char *inpath, const char *outpath_arg, const dec_opts *o) {
    FILE *fi = open_in(inpath);
    if (!fi) { err("%s: %s", inpath, strerror(errno)); return 1; }
    sio s = { fi };
    int seekable = is_seekable(fi);
    ffx_io io = { &s, sio_read, seekable ? sio_seek : NULL };
    int e = 0;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) { err("%s: %s", inpath, ffx_strerror(e)); if (fi != stdin) fclose(fi); return 1; }
    const ffx_info *info = ffx_decoder_info(d);
    uint32_t head_len; const uint8_t *head = ffx_decoder_head(d, &head_len);
    FILE *fo = NULL;
    char *outpath = NULL;
    int rc = 1, keep = 0;
    dec_job *jobs = NULL;
    ranges rg = {0};
    const int test = o->test;
    const size_t bps = ffx_bytes_per_sample(info);
    const size_t align = bps * (size_t)info->channels;

    /* range */
    const int partial = o->skip.set || o->until.set;
    uint64_t s0 = 0, s1 = UINT64_MAX;
    if (partial) {
        if (info->total_frames == UINT64_MAX) { err("%s: --skip/--until need a finished file", inpath); goto done; }
        uint64_t tot = info->total_frames;
        if (o->skip.set) { uint64_t v = pos_samples(&o->skip, info->sample_rate); s0 = o->skip.rel < 0 ? (v > tot ? 0 : tot - v) : v; }
        s1 = tot;
        if (o->until.set) {
            uint64_t v = pos_samples(&o->until, info->sample_rate);
            s1 = o->until.rel > 0 ? (s0 + v < s0 ? UINT64_MAX : s0 + v) : o->until.rel < 0 ? (v > tot ? 0 : tot - v) : v;
        }
        if (s0 > tot) s0 = tot;
        if (s1 > tot) s1 = tot;
        if (s1 < s0) s1 = s0;
    }
    /* output format: the original file, or a canonical WAV / raw samples */
    ffx_info oinfo = *info;
    int synth = 0;   /* write a canonical WAV header */
    if (o->fmt == OUT_RAW) {}
    else if (partial || (o->fmt == OUT_WAV && info->container != FFX_CONTAINER_WAV)) { synth = 1; oinfo.layout = 0; oinfo.container = FFX_CONTAINER_WAV; }
    const int conv = oinfo.layout != info->layout;
    const uint64_t out_frames = partial ? s1 - s0 : info->total_frames;

    if (!test) {
        const char *ext = o->fmt == OUT_RAW ? ".raw" : synth ? ".wav" : container_ext(info->container);
        outpath = out_name(inpath, outpath_arg, o->outdir, ext);
        if (!outpath) goto done;
        if (!strcmp(outpath, "-")) {
#ifdef _WIN32
            _setmode(_fileno(stdout), _O_BINARY);
#endif
            fo = stdout;
        } else {
            if (!o->force && file_exists(outpath)) { err("%s exists (use -y to overwrite)", outpath); goto done; }
            fo = ffx_fopen(outpath, "wb");
            if (!fo) { err("%s: %s", outpath, strerror(errno)); goto done; }
        }
        if (synth) {
            uint8_t wh[68];
            uint64_t db = out_frames == UINT64_MAX ? 0xFFFFFFFFu : out_frames * align;
            size_t wl = ffx_wav_header(wh, &oinfo, db);
            if (write_all(fo, wh, wl)) { err("write error"); goto done; }
        } else if (o->fmt != OUT_RAW && head_len && write_all(fo, head, head_len)) { err("write error"); goto done; }
    }
    if (partial && seekable && s0 >= info->frame_len) {
        if (ffx_decoder_seek_frame(d, s0 / info->frame_len)) { err("%s: cannot seek", inpath); goto done; }
    }
    int T = o->threads;
    jobs = (dec_job *)calloc((size_t)T * 2, sizeof(dec_job));
    if (!jobs) goto done;
    size_t cap = ffx_frame_max_bytes(info, info->frame_len);
    size_t fs = (size_t)info->frame_len * info->channels;
    for (int t = 0; t < 2 * T; t++) {
        jobs[t].info = info; jobs[t].oinfo = &oinfo; jobs[t].conv = conv;
        jobs[t].in = (uint8_t *)malloc(cap);
        jobs[t].pcm = (int32_t *)malloc(fs * sizeof(int32_t));
        jobs[t].raw = (uint8_t *)malloc(fs * bps);
        jobs[t].raw2 = conv ? (uint8_t *)malloc(fs * bps) : NULL;
        if (!jobs[t].in || !jobs[t].pcm || !jobs[t].raw || (conv && !jobs[t].raw2)) { err("out of memory"); goto done; }
    }
    ffx_md5 md5; ffx_md5_init(&md5);
    uint64_t total = 0, written = 0;
    double t0 = now_sec();
    int end = 0, fatal = 0, last_pct = -1;
    int cur = 0, prev = -1, prev_nj = 0;
    int nj = read_cbatch(d, jobs, T, cap, s1, &end);
    if (nj < 0) { err("%s: read error", inpath); goto done; }
    for (;;) {
        dec_job *B = jobs + (size_t)cur * T;
        if (nj && T > 1) for (int k = 0; k < nj; k++) if (ffx_thread_create(&B[k].th, dec_worker, &B[k])) { dec_worker(&B[k]); B[k].th = 0; }
        if (prev_nj) {   /* hash + write the previous batch while workers run */
            dec_job *P = jobs + (size_t)prev * T;
            for (int k = 0; k < prev_nj && !fatal; k++) {
                uint64_t a = P[k].first, b = P[k].first + P[k].nf;
                if (P[k].n < 0) {
                    uint64_t da = a > s0 ? a : s0, db = b < s1 ? b : s1;
                    if (db > da) ranges_add(&rg, da, db - da);
                }
                if (!partial) ffx_md5_update(&md5, P[k].raw, (size_t)P[k].nf * align);
                if (o->gm) meter_feed(o->gm, P[k].pcm, P[k].nf);
                uint64_t wa = a > s0 ? a : s0, wb = b < s1 ? b : s1;
                if (fo && wb > wa) {
                    const uint8_t *src = (conv ? P[k].raw2 : P[k].raw) + (size_t)(wa - a) * align;
                    if (write_all(fo, src, (size_t)(wb - wa) * align)) { err("write error"); fatal = 1; break; }
                }
                if (wb > wa) written += wb - wa;
                total += P[k].nf;
            }
            if (info->total_frames != UINT64_MAX) progress(&last_pct, (double)(total), (double)(partial ? s1 : info->total_frames));
        }
        int next = 0;
        if (!end && !fatal && nj) {
            next = read_cbatch(d, jobs + (size_t)(cur ^ 1) * T, T, cap, s1, &end);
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
    progress_clear(last_pct);
    if (fatal) goto done;
    keep = 1;   /* from here on the output is complete (possibly with concealed gaps) */
    int damaged = rg.n > 0;
    if (partial) {
        if (written != s1 - s0) { err("%s: length mismatch (%llu of %llu samples)", inpath, (unsigned long long)written, (unsigned long long)(s1 - s0)); damaged = 1; }
    } else if (info->total_frames != UINT64_MAX && total != info->total_frames) {
        err("%s: length mismatch (%llu of %llu samples)", inpath, (unsigned long long)total, (unsigned long long)info->total_frames);
        damaged = 1;
    }
    if (fo && synth && (out_frames * align) & 1 && write_all(fo, "", 1)) { err("write error"); keep = 0; goto done; }
    /* restore trailing wrapper bytes */
    if (!partial && !synth) {
        uint8_t *tail = NULL; uint32_t tl = 0;
        if (ffx_decoder_read_tail(d, &tail, &tl)) { err("%s: trailer missing or unreadable (file truncated?)", inpath); damaged = 1; tail = NULL; tl = 0; }
        if (fo && o->fmt != OUT_RAW && tl && write_all(fo, tail, tl)) { free(tail); err("write error"); keep = 0; goto done; }
        free(tail);
    }
    uint64_t fixed = ffx_decoder_repaired_headers(d);
    int idx_bad = ffx_decoder_seek_table_damaged(d) || fixed;
    uint8_t dig[16];
    ffx_md5_final(&md5, dig);
    double dt = now_sec() - t0;
    int md5_ok = !partial && info->md5_valid && !memcmp(dig, info->md5, 16);
    double speed = dt > 0 ? (double)total / info->sample_rate / dt : 0.0;
    if (rg.n) report_damage(inpath, &rg, info);
    if (ffx_decoder_seek_table_damaged(d)) msg("%s: warning: seek table damaged (audio not affected; seeking is slower)\n", inpath);
    if (fixed) msg("%s: warning: %llu frame header%s damaged and repaired from the seek table (audio not affected)\n", inpath, (unsigned long long)fixed, fixed == 1 ? "" : "s");
    if (!partial && info->md5_valid && !md5_ok && !rg.n) { err("%s: MD5 MISMATCH", inpath); damaged = 1; }
    if (!damaged && !idx_bad) {
        if (o->quiet_ok) {}
        else if (test) msg("%s: OK%s  (%.1fx realtime)\n", inpath, md5_ok ? " (MD5 verified)" : "", speed);
        else if (partial) msg("%s -> %s  %llu samples (CRC verified)  (%.1fx realtime)\n", inpath, outpath, (unsigned long long)(s1 - s0), speed);
        else msg("%s -> %s  OK%s  (%.1fx realtime)\n", inpath, outpath, md5_ok ? " (MD5 verified)" : "", speed);
    } else if (!test) {
        msg("%s -> %s  %s\n", inpath, outpath, md5_ok ? "audio OK (MD5 verified)" : "written with damaged parts replaced by silence");
    }
    if (partial) rc = damaged || (test && idx_bad);
    else rc = test ? (damaged || idx_bad || (info->md5_valid && !md5_ok)) : !(md5_ok || (!info->md5_valid && !damaged));
done:
    if (fo && fo != stdout) {
        if (fclose(fo) && keep) { err("write error"); keep = 0; rc = 1; }
        if (!keep) ffx_remove(outpath);
    } else if (fo) fflush(fo);
    for (int t = 0; jobs && t < 2 * T; t++) { free(jobs[t].in); free(jobs[t].pcm); free(jobs[t].raw); free(jobs[t].raw2); }
    free(jobs); free(rg.a);
    ffx_decoder_close(d);
    if (fi != stdin) fclose(fi);
    if (!rc && keep && fo && fo != stdout && strcmp(inpath, "-")) {
        if (o->keep_time) copy_times(inpath, outpath);
        if (o->delete_src && ffx_remove(inpath)) err("%s: cannot delete (%s)", inpath, strerror(errno));
    }
    free(outpath);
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
static const char *pic_ext(const char *type) {
    if (!strcmp(type, "JPEG")) return ".jpg";
    if (!strcmp(type, "PNG")) return ".png";
    if (!strcmp(type, "GIF")) return ".gif";
    if (!strcmp(type, "WebP")) return ".webp";
    if (!strcmp(type, "BMP")) return ".bmp";
    return ".bin";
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
    double src_bytes = (double)i->total_frames * i->channels * (i->bits / 8) + hl + tl;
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
    printf("  Source      : %s", container_name(i->container));
    if (i->bits > 8 || i->sample_type == FFX_TYPE_FLOAT) printf(", %s", i->layout & FFX_LAYOUT_BIG_ENDIAN ? "big endian" : "little endian");
    else printf(", %s 8-bit", i->layout & FFX_LAYOUT_SIGNED8 ? "signed" : "unsigned");
    if (hl || tl) printf("; %u bytes before, %u bytes after the audio (restored on decode)", hl, tl);
    printf("\n");
    if (fsize) {
        printf("  Size        : ");
        print_size((double)fsize);
        printf(", %.2f%% of the original", 100.0 * (double)fsize / src_bytes);
        double br = ffx_decoder_bitrate(d);
        if (br > 0) printf(", %.0f kbps", br / 1000.0);
        printf("\n");
    }
    printf("  Encoder     : ");
    if (i->encoder_version) printf("FloatFlux %u.%u.%u", (unsigned)(i->encoder_version >> 16), (unsigned)(i->encoder_version >> 8 & 255), (unsigned)(i->encoder_version & 255));
    else printf("FloatFlux");
    if (i->level >= 0) printf(", level %d (%s)", i->level, i->level < 5 ? lvl[i->level] : "?");
    printf(", format %d\n", i->format_version);
    uint64_t nfr = i->total_frames == UINT64_MAX ? 0 : (i->total_frames + i->frame_len - 1) / i->frame_len;
    printf("  Frames      : %llu x %u samples (%.2f s)", (unsigned long long)nfr, i->frame_len, (double)i->frame_len / i->sample_rate);
    if (seekable) printf(", seek table %s", ffx_decoder_seek_table_damaged(d) ? "DAMAGED" : "OK");
    printf("\n");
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
                    uint32_t lines = 0, shown = n;
                    for (uint32_t z = 0; z < n; z++) if (v[z] == '\n') lines++;
                    if (lines > 1) {   /* cue sheets, lyrics: summary only */
                        printf("%u lines, ", lines + 1); print_size(n); printf("\n");
                        continue;
                    }
                    for (uint32_t z = 0; z < shown; z++) { if (v[z] == '\r' || v[z] == '\n') continue; if (v[z]) putchar(v[z]); else printf(" / "); }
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

/* ---- export (-x KEY[=FILE], --export-cue, --export-pictures) ---------------- */
typedef struct { const char *key, *file; } xop;

static int save_bytes(const char *path, const uint8_t *p, size_t n, int force) {
    if (!strcmp(path, "-")) {
#ifdef _WIN32
        _setmode(_fileno(stdout), _O_BINARY);
#endif
        return write_all(stdout, p, n) ? -1 : 0;
    }
    if (!force && file_exists(path)) { err("%s exists (use -y to overwrite)", path); return -1; }
    FILE *f = ffx_fopen(path, "wb");
    if (!f) { err("%s: %s", path, strerror(errno)); return -1; }
    int r = write_all(f, p, n);
    if (fclose(f)) r = -1;
    if (r) { err("%s: write error", path); ffx_remove(path); return -1; }
    msg("  -> %s\n", path);
    return 0;
}

static int export_file(const char *path, const xop *xs, int nx, int cue, int pics, const char *outdir, int force) {
    ffx_tags *t = NULL;
    int r = ffx_file_read_tags(path, &t);
    if (r < 0) { err("%s: %s", path, ffx_strerror(r)); return 1; }
    int fails = 0;
    for (int k = 0; k < nx; k++) {
        int i = ffx_tags_find(t, xs[k].key);
        if (i < 0) { err("%s: no tag '%s'", path, xs[k].key); fails++; continue; }
        uint32_t n; int bin;
        const uint8_t *v = ffx_tags_value(t, i, &n, &bin);
        if (bin) {
            const char *fn; uint32_t pn;
            const uint8_t *pd = ffx_tags_get_picture(t, xs[k].key, &fn, &pn);
            if (pd) { v = pd; n = pn; }
            if (!xs[k].file) { err("%s: '%s' is binary; use -x \"%s=FILE\"", path, xs[k].key, xs[k].key); fails++; continue; }
            fails += save_bytes(xs[k].file, v, n, force) != 0;
        } else if (!xs[k].file) {
            for (uint32_t z = 0; z < n; z++) putchar(v[z] ? v[z] : '\n');
            if (!n || v[n - 1] != '\n') putchar('\n');
        } else fails += save_bytes(xs[k].file, v, n, force) != 0;
    }
    if (cue) {
        const char *c = ffx_tags_get(t, "Cuesheet");
        if (!c) { err("%s: no embedded cue sheet", path); fails++; }
        else {
            char *o = out_name(path, NULL, outdir, ".cue");
            fails += !o || save_bytes(o, (const uint8_t *)c, strlen(c), force) != 0;
            free(o);
        }
    }
    if (pics) {
        int found = 0;
        for (int i = 0; i < ffx_tags_count(t); i++) {
            const char *key = ffx_tags_key(t, i);
            const char *fn; uint32_t pn;
            const uint8_t *pd = ffx_tags_get_picture(t, key, &fn, &pn);
            if (!pd) continue;
            /* "Cover Art (Front)" -> name.front.jpg */
            char suffix[80] = "", *q = suffix;
            const char *a = strchr(key, '('), *b = a ? strchr(a, ')') : NULL;
            const char *src = a && b ? a + 1 : key, *lim = a && b ? b : key + strlen(key);
            *q++ = '.';
            for (; src < lim && q < suffix + sizeof suffix - 8; src++) {
                char ch = *src;
                if (ch >= 'A' && ch <= 'Z') ch = (char)(ch + 32);
                *q++ = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ? ch : '-';
            }
            strcpy(q, pic_ext(pic_type(pd, pn)));
            char *o = out_name(path, NULL, outdir, suffix);
            fails += !o || save_bytes(o, pd, pn, force) != 0;
            free(o);
            found++;
        }
        if (!found) msg("%s: no pictures\n", path);
    }
    ffx_tags_free(t);
    return fails ? 1 : 0;
}

/* ---- ReplayGain for existing files (-g) --------------------------------------- */
static int gain_files(const char **files, int n, int album, const dec_opts *base) {
    meter *m = (meter *)calloc((size_t)(n ? n : 1), sizeof(meter));
    double *lufs = (double *)calloc((size_t)(n ? n : 1), sizeof(double));
    int *ok = (int *)calloc((size_t)(n ? n : 1), sizeof(int));
    if (!m || !lufs || !ok) { err("out of memory"); free(m); free(lufs); free(ok); return 1; }
    int fails = 0;
    for (int k = 0; k < n; k++) {
        /* open once to learn the format for the meter */
        FILE *f = ffx_fopen(files[k], "rb");
        if (!f) { err("%s: %s", files[k], strerror(errno)); fails++; continue; }
        sio s = { f };
        ffx_io io = { &s, sio_read, sio_seek };
        int e = 0;
        ffx_decoder *d = ffx_decoder_open(&io, &e);
        if (!d) { err("%s: %s", files[k], ffx_strerror(e)); fclose(f); fails++; continue; }
        meter_init(&m[k], ffx_decoder_info(d));
        ffx_decoder_close(d);
        fclose(f);
        dec_opts o = *base;
        o.test = 1; o.quiet_ok = 1; o.gm = &m[k];
        if (decode_file(files[k], NULL, &o)) { err("%s: damaged, ReplayGain not written", files[k]); fails++; continue; }
        lufs[k] = meter_loudness(&m[k]);
        if (lufs[k] == -HUGE_VAL) { msg("%s: too short or silent for ReplayGain\n", files[k]); continue; }
        ok[k] = 1;
        msg("%s: %.2f LUFS, gain %+.2f dB, peak %.6f\n", files[k], lufs[k], RG_REFERENCE - lufs[k], m[k].peak);
    }
    double alufs = -HUGE_VAL, apeak = 0;
    if (album) {
        const double **sets = (const double **)calloc((size_t)(n ? n : 1), sizeof(double *));
        size_t *cnt = (size_t *)calloc((size_t)(n ? n : 1), sizeof(size_t));
        int ns = 0;
        for (int k = 0; sets && cnt && k < n; k++) if (ok[k]) { sets[ns] = m[k].blocks; cnt[ns++] = m[k].nb; if (m[k].peak > apeak) apeak = m[k].peak; }
        if (ns) alufs = gated_loudness(sets, cnt, ns);
        free(sets); free(cnt);
        if (alufs > -HUGE_VAL) msg("album: %.2f LUFS, gain %+.2f dB, peak %.6f\n", alufs, RG_REFERENCE - alufs, apeak);
    }
    for (int k = 0; k < n; k++) {
        if (!ok[k]) continue;
        ffx_tags *t = NULL;
        int r = ffx_file_read_tags(files[k], &t);
        if (r >= 0) {
            set_rg(t, "TRACK", lufs[k], m[k].peak);
            if (alufs > -HUGE_VAL) set_rg(t, "ALBUM", alufs, apeak);
            r = ffx_file_write_tags(files[k], t);
        }
        ffx_tags_free(t);
        if (r < 0) { err("%s: cannot write tags (%s)", files[k], ffx_strerror(r)); fails++; }
    }
    for (int k = 0; k < n; k++) meter_free(&m[k]);
    free(m); free(lufs); free(ok);
    return fails ? 1 : 0;
}

/* ------------------------------------------------------------------ */
static void usage(void) {
    fprintf(stderr,
        "FloatFlux %s - lossless audio compressor for 32-bit float and integer PCM\n\n"
        "usage: ffx [options] file.wav ...         encode to file.fflx (also RF64, Wave64,\n"
        "                                          AIFF, AIFF-C, CAF)\n"
        "       ffx -d [options] file.fflx ...     decode (restores the original file)\n"
        "       ffx -t file.fflx ...               test integrity (CRC + MD5)\n"
        "       ffx -i file.fflx ...               show stream info and tags\n"
        "       ffx -e [tag options] file.fflx ... edit tags in place\n"
        "       ffx -g [--album] file.fflx ...     write ReplayGain 2.0 tags\n"
        "       ffx -x KEY[=FILE] file.fflx        export a tag (stdout without FILE)\n\n"
        "options:\n"
        "  -0 .. -4       compression level: 0 fast, 1 normal (default), 2 high,\n"
        "                 3 extra (slow encode), 4 insane (very slow encode)\n"
        "  -o PATH        output file, or a directory for several inputs ('-' = stdout for -d)\n"
        "  -j N           worker threads (default: all cores)\n"
        "  -v             verify: decode every frame after encoding and compare\n"
        "  -y             overwrite existing output files\n"
        "  -q             quiet\n"
        "  --delete-source        delete each input after it was converted successfully\n"
        "  --no-keep-time         do not copy the input's modification time to the output\n"
        "  --raw-pcm R,B,C[,E]    headerless input: rate, bits (8/16/24/32, f = float,\n"
        "                         s/u = signed/unsigned 8-bit), channels, le|be\n"
        "  --frame N              samples per frame (advanced)\n\n"
        "decoding (-d):\n"
        "  --skip POS             start at POS: samples, seconds (\"12.5s\"), [hh:]mm:ss.ss;\n"
        "                         -POS counts from the end\n"
        "  --until POS            stop at POS (+POS = relative to --skip, -POS from the end)\n"
        "                         a partial range is written as WAV (or --raw)\n"
        "  --wav                  write WAV even if the original was AIFF / CAF / Wave64\n"
        "  --raw                  write raw samples only (byte order of the original)\n\n"
        "ReplayGain:\n"
        "  --replaygain           measure while encoding and store track gain\n"
        "  --album                with -g or --replaygain: all files form one album\n\n"
        "tags (encode and -e; APEv2, applied in order):\n"
        "  --tag KEY=VALUE        set a text tag (empty value removes it)\n"
        "  --tag KEY=@FILE        set a text tag from a file (UTF-8/16, else local code page)\n"
        "  --cuesheet FILE        embed a cue sheet (same as --tag Cuesheet=@FILE)\n"
        "  --picture FILE         set the front cover (\"Cover Art (Front)\")\n"
        "  --picture KEY=FILE     set another picture, e.g. \"Cover Art (Back)=back.jpg\"\n"
        "  --remove-tag KEY       remove a tag or picture\n"
        "  --clear-tags           remove all tags and pictures\n"
        "  --no-source-tags       do not import tags from the input file (RIFF INFO,\n"
        "                         ID3v2, AIFF text, CAF info)\n\n"
        "export:\n"
        "  -x KEY[=FILE]          print a text tag, or save any tag / picture to FILE\n"
        "  --export-cue           save the embedded cue sheet as NAME.cue\n"
        "  --export-pictures      save every picture as NAME.front.jpg etc.\n\n"
        "damaged files: -d and -t keep going; lost parts are replaced with silence and\n"
        "listed by time. input '-' reads from stdin (requires -o).\n", FFX_VERSION_STRING);
}

/* "--name VALUE" or "--name=VALUE" */
static const char *opt_val(int *a, int argc, char **argv, const char *name) {
    const char *s = argv[*a];
    size_t l = strlen(name);
    if (strncmp(s, name, l)) return NULL;
    if (s[l] == '=') return s + l + 1;
    if (!s[l] && *a + 1 < argc) return argv[++*a];
    return NULL;
}

typedef struct { const char **v; int n, cap; } strlist;
static void sl_add(strlist *l, const char *s) {
    if (l->n == l->cap) {
        int c = l->cap ? l->cap * 2 : 64;
        const char **q = (const char **)realloc(l->v, sizeof(char *) * (size_t)c);
        if (!q) return;
        l->v = q; l->cap = c;
    }
    l->v[l->n++] = s;
}

/* cmd.exe does not expand wildcards: do it here */
static void add_input(strlist *l, const char *s) {
#ifdef _WIN32
    if (strpbrk(s, "*?")) {
        wchar_t *w = widen(s);
        WIN32_FIND_DATAW fd;
        HANDLE h = w ? FindFirstFileW(w, &fd) : INVALID_HANDLE_VALUE;
        free(w);
        if (h != INVALID_HANDLE_VALUE) {
            const char *b = base_name(s);
            size_t dl = (size_t)(b - s);
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                char *name = narrow(fd.cFileName);
                if (!name) continue;
                char *p = (char *)malloc(dl + strlen(name) + 1);
                if (p) { memcpy(p, s, dl); strcpy(p + dl, name); sl_add(l, p); }
                free(name);
            } while (FindNextFileW(h, &fd));
            FindClose(h);
            return;
        }
    }
#endif
    sl_add(l, s);
}

static int ffx_main(int argc, char **argv) {
    enum { ENC, DEC, TEST, INFO, EDIT, GAIN, EXPORT } mode = ENC;
    enc_opts o;
    memset(&o, 0, sizeof o);
    o.level = FFX_LEVEL_DEFAULT;
    o.keep_time = 1;
    dec_opts dopt;
    memset(&dopt, 0, sizeof dopt);
    int album = 0, export_cue = 0, export_pics = 0;
    const char *outpath = NULL;
    strlist files = {0};
    tag_op *ops = (tag_op *)calloc((size_t)argc, sizeof(tag_op));
    xop *xs = (xop *)calloc((size_t)argc, sizeof(xop));
    int nops = 0, nx = 0;
    if (!ops || !xs) return 1;
    g_progress = isatty(fileno(stderr));
    for (int a = 1; a < argc; a++) {
        const char *s = argv[a], *v;
        if (s[0] == '-' && s[1]) {
            if (!strcmp(s, "-d")) mode = DEC;
            else if (!strcmp(s, "-t")) mode = TEST;
            else if (!strcmp(s, "-i")) mode = INFO;
            else if (!strcmp(s, "-e")) mode = EDIT;
            else if (!strcmp(s, "-g")) mode = GAIN;
            else if (!strcmp(s, "-x") && a + 1 < argc) {
                mode = EXPORT;
                char *kv = argv[++a], *eq = strchr(kv, '=');
                if (eq) { *eq = 0; xs[nx].file = eq + 1; }
                xs[nx++].key = kv;
            }
            else if (!strcmp(s, "--export-cue")) { mode = EXPORT; export_cue = 1; }
            else if (!strcmp(s, "--export-pictures")) { mode = EXPORT; export_pics = 1; }
            else if ((!strcmp(s, "--tag") || !strcmp(s, "--picture")) && a + 1 < argc) {
                int pic = s[2] == 'p';
                char *kv = argv[++a], *eq = strchr(kv, '=');
                if (!pic && !eq) { err("--tag needs KEY=VALUE"); return 2; }
                tag_op *t = &ops[nops++];
                t->kind = pic ? TAG_PICTURE : TAG_SET;
                if (eq) { *eq = 0; t->key = kv; t->val = eq + 1; }
                else { t->key = NULL; t->val = kv; }
                if (!pic && t->val[0] == '@' && t->val[1]) { t->from_file = 1; t->val++; }
            }
            else if ((v = opt_val(&a, argc, argv, "--cuesheet"))) { ops[nops].kind = TAG_SET; ops[nops].from_file = 1; ops[nops].key = "Cuesheet"; ops[nops++].val = v; }
            else if ((v = opt_val(&a, argc, argv, "--remove-tag"))) { ops[nops].kind = TAG_REMOVE; ops[nops++].key = v; }
            else if (!strcmp(s, "--clear-tags")) ops[nops++].kind = TAG_CLEAR;
            else if (!strcmp(s, "--no-source-tags") || !strcmp(s, "--no-wav-tags")) o.no_src_tags = 1;
            else if ((v = opt_val(&a, argc, argv, "--raw-pcm"))) { if (parse_raw_spec(v, &o.raw)) { err("bad --raw-pcm '%s' (example: 48000,32f,2 or 44100,16,2,be)", v); return 2; } }
            else if ((v = opt_val(&a, argc, argv, "--skip"))) { if (parse_pos(v, &dopt.skip)) { err("bad --skip '%s'", v); return 2; } }
            else if ((v = opt_val(&a, argc, argv, "--until"))) { if (parse_pos(v, &dopt.until)) { err("bad --until '%s'", v); return 2; } }
            else if (!strcmp(s, "--wav")) dopt.fmt = OUT_WAV;
            else if (!strcmp(s, "--raw")) dopt.fmt = OUT_RAW;
            else if (!strcmp(s, "--replaygain")) o.replaygain = 1;
            else if (!strcmp(s, "--album")) album = 1;
            else if (!strcmp(s, "--delete-source")) o.delete_src = 1;
            else if (!strcmp(s, "--no-keep-time")) o.keep_time = 0;
            else if (s[1] >= '0' && s[1] <= '4' && !s[2]) o.level = s[1] - '0';
            else if (!strcmp(s, "-o") && a + 1 < argc) outpath = argv[++a];
            else if (!strcmp(s, "-j") && a + 1 < argc) o.threads = atoi(argv[++a]);
            else if (s[1] == 'j' && s[2] >= '0' && s[2] <= '9') o.threads = atoi(s + 2);
            else if (!strcmp(s, "-v")) o.verify = 1;
            else if (!strcmp(s, "-y")) o.force = 1;
            else if (!strcmp(s, "-q")) g_quiet = 1;
            else if ((v = opt_val(&a, argc, argv, "--frame"))) o.frame_len = (uint32_t)atoi(v);
            else if (!strcmp(s, "-h") || !strcmp(s, "--help")) { usage(); return 0; }
            else if (!strcmp(s, "--version")) { printf("ffx %s (%s)\n", FFX_VERSION_STRING, ffx_simd()); return 0; }
            else { err("unknown option or missing value: %s", s); usage(); return 2; }
        } else add_input(&files, s);
    }
    if (!files.n) { usage(); return 2; }
    o.ops = ops; o.nops = nops;
    if (mode == EDIT && !nops) { err("-e needs --tag, --cuesheet, --picture, --remove-tag or --clear-tags"); return 2; }
    if (o.threads <= 0) o.threads = ffx_cpu_count();
    if (o.threads > 64) o.threads = 64;
    if (o.frame_len && (o.frame_len < 256 || o.frame_len > (1u << 22))) { err("--frame must be 256..4194304"); return 2; }
    if ((dopt.skip.set || dopt.until.set) && mode != DEC) { err("--skip/--until are for -d"); return 2; }
    /* -o with several inputs (or naming a directory) is an output directory */
    const char *outdir = NULL;
    if (outpath && strcmp(outpath, "-")) {
        size_t l = strlen(outpath);
        if (files.n > 1 || is_dir(outpath) || (l && (outpath[l - 1] == '/' || outpath[l - 1] == '\\'))) {
            if (!is_dir(outpath)) { err("%s: not a directory (-o with several inputs names an output directory)", outpath); return 2; }
            outdir = outpath; outpath = NULL;
        }
    } else if (outpath && files.n > 1) { err("-o - requires a single input"); return 2; }
    dopt.threads = o.threads; dopt.force = o.force; dopt.keep_time = o.keep_time; dopt.delete_src = o.delete_src; dopt.outdir = outdir;
    int fails = 0;
    if (mode == GAIN) { fails = gain_files(files.v, files.n, album, &dopt); goto out; }
    meter *gm = o.replaygain ? (meter *)calloc((size_t)files.n, sizeof(meter)) : NULL;
    /* album gain rewrites the tags at the end: delete the sources only after that */
    const int late_delete = mode == ENC && gm && album && o.delete_src;
    if (late_delete) o.delete_src = 0;
    char **outs = (char **)calloc((size_t)files.n, sizeof(char *));
    if ((o.replaygain && !gm) || !outs) { err("out of memory"); return 1; }
    for (int k = 0; k < files.n; k++) {
        const char *in = files.v[k];
        if (!strcmp(in, "-") && !outpath && (mode == ENC || mode == DEC)) { err("stdin input requires -o"); return 2; }
        switch (mode) {
        case ENC:
            outs[k] = out_name(in, outpath, outdir, FFX_FILE_EXTENSION);
            if (!outs[k] || encode_file(in, outs[k], &o, gm ? &gm[k] : NULL)) { fails++; free(outs[k]); outs[k] = NULL; }
            break;
        case DEC: fails += decode_file(in, outpath, &dopt); break;
        case TEST: { dec_opts t = dopt; t.test = 1; fails += decode_file(in, NULL, &t); break; }
        case INFO: fails += info_file(in); break;
        case EDIT: fails += edit_file(in, ops, nops); break;
        case EXPORT: fails += export_file(in, xs, nx, export_cue, export_pics, outdir, o.force); break;
        default: break;
        }
    }
    if (gm && album) {   /* album gain over everything encoded in this run */
        const double **sets = (const double **)calloc((size_t)files.n, sizeof(double *));
        size_t *cnt = (size_t *)calloc((size_t)files.n, sizeof(size_t));
        int ns = 0; double apeak = 0;
        for (int k = 0; sets && cnt && k < files.n; k++) if (outs[k] && gm[k].nb) { sets[ns] = gm[k].blocks; cnt[ns++] = gm[k].nb; if (gm[k].peak > apeak) apeak = gm[k].peak; }
        double al = ns ? gated_loudness(sets, cnt, ns) : -HUGE_VAL;
        free(sets); free(cnt);
        if (al > -HUGE_VAL) {
            msg("album: %.2f LUFS, gain %+.2f dB, peak %.6f\n", al, RG_REFERENCE - al, apeak);
            for (int k = 0; k < files.n; k++) {
                if (!outs[k]) continue;
                ffx_tags *t = NULL;
                int r = ffx_file_read_tags(outs[k], &t);
                if (r >= 0) { set_rg(t, "ALBUM", al, apeak); r = ffx_file_write_tags(outs[k], t); }
                ffx_tags_free(t);
                if (r < 0) { err("%s: cannot write album gain", outs[k]); fails++; }
                else if (o.keep_time && strcmp(files.v[k], "-")) copy_times(files.v[k], outs[k]);
            }
        }
    }
    if (late_delete)
        for (int k = 0; k < files.n; k++)
            if (outs[k] && strcmp(files.v[k], "-") && ffx_remove(files.v[k])) err("%s: cannot delete (%s)", files.v[k], strerror(errno));
    for (int k = 0; k < files.n; k++) { free(outs[k]); if (gm) meter_free(&gm[k]); }
    free(outs); free(gm);
out:
    free(files.v); free(ops); free(xs);
    return fails ? 1 : 0;
}

#ifdef _WIN32
/* UTF-8 arguments and console output, whatever the ANSI code page */
int wmain(int argc, wchar_t **wargv) {
    SetConsoleOutputCP(CP_UTF8);
    char **argv = (char **)calloc((size_t)argc + 1, sizeof(char *));
    if (!argv) return 1;
    for (int k = 0; k < argc; k++) {
        argv[k] = narrow(wargv[k]);
        if (!argv[k]) { argv[k] = (char *)calloc(1, 1); if (!argv[k]) return 1; }
    }
    return ffx_main(argc, argv);
}
#else
int main(int argc, char **argv) { return ffx_main(argc, argv); }
#endif
