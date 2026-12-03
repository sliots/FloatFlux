/* FloatFlux - file helpers: UTF-8 paths on Windows, in-place tag rewrite. */
#if !defined(_WIN32) && !defined(__APPLE__) && !defined(_POSIX_C_SOURCE)
#define _POSIX_C_SOURCE 200809L   /* fileno, ftruncate, fseeko */
#endif
#define _FILE_OFFSET_BITS 64
#include "ffx.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef _WIN32
#include <windows.h>
#include <io.h>
#define ffx_fseek _fseeki64
#define ffx_ftell _ftelli64
#else
#include <unistd.h>
#define ffx_fseek fseeko
#define ffx_ftell ftello
#endif

#ifdef _WIN32
static wchar_t *widen(const char *s) {
    int n = MultiByteToWideChar(CP_UTF8, 0, s, -1, NULL, 0);
    if (n <= 0) return NULL;
    wchar_t *w = (wchar_t *)malloc(sizeof(wchar_t) * (size_t)n);
    if (w && !MultiByteToWideChar(CP_UTF8, 0, s, -1, w, n)) { free(w); w = NULL; }
    return w;
}
#endif

FILE *ffx_fopen(const char *path, const char *mode) {
#ifdef _WIN32
    wchar_t *wp = widen(path), *wm = widen(mode);
    FILE *f = (wp && wm) ? _wfopen(wp, wm) : NULL;
    free(wp); free(wm);
    return f;
#else
    return fopen(path, mode);
#endif
}

int ffx_remove(const char *path) {
#ifdef _WIN32
    wchar_t *wp = widen(path);
    int r = wp ? _wremove(wp) : -1;
    free(wp);
    return r;
#else
    return remove(path);
#endif
}

static size_t f_read(void *c, void *b, size_t n) { FILE *f = (FILE *)c; size_t r = fread(b, 1, n, f); return (r == 0 && ferror(f)) ? (size_t)-1 : r; }
static int f_seek(void *c, uint64_t p) { return ffx_fseek((FILE *)c, (int64_t)p, SEEK_SET); }

/* locate the tag area of an open .ffx file */
static int locate(FILE *f, ffx_tags **tags, uint64_t *tag_off, uint64_t *fsize) {
    ffx_io io = { f, f_read, f_seek };
    int e = 0;
    ffx_decoder *d = ffx_decoder_open(&io, &e);
    if (!d) return e;
    uint64_t end = ffx_decoder_stream_end(d);
    ffx_decoder_close(d);
    if (ffx_fseek(f, 0, SEEK_END)) return FFX_ERR_IO;
    *fsize = (uint64_t)ffx_ftell(f);
    if (*fsize < end) return FFX_ERR_CORRUPT;
    int r = ffx_tags_read(&io, end, *fsize, tags, tag_off);
    if (r < 0) return r;
    if (!*tags && !(*tags = ffx_tags_new())) return FFX_ERR_MEMORY;
    return 0;
}

int ffx_file_read_tags(const char *path, ffx_tags **out) {
    *out = NULL;
    FILE *f = ffx_fopen(path, "rb");
    if (!f) return FFX_ERR_IO;
    uint64_t off, sz;
    int r = locate(f, out, &off, &sz);
    fclose(f);
    if (r < 0) { ffx_tags_free(*out); *out = NULL; }
    return r;
}

static int truncate_file(FILE *f, uint64_t size) {
    if (fflush(f)) return -1;
#ifdef _WIN32
    return _chsize_s(_fileno(f), (__int64)size) ? -1 : 0;
#else
    return ftruncate(fileno(f), (off_t)size);
#endif
}

int ffx_file_write_tags(const char *path, const ffx_tags *t) {
    FILE *f = ffx_fopen(path, "r+b");
    if (!f) return FFX_ERR_IO;
    ffx_tags *old = NULL;
    uint64_t off, sz;
    int r = locate(f, &old, &off, &sz);
    ffx_tags_free(old);
    if (r < 0) { fclose(f); return r; }
    size_t n = 0;
    uint8_t *blob = ffx_tags_serialize(t, &n);
    if (ffx_tags_count(t) && !blob) { fclose(f); return FFX_ERR_MEMORY; }
    r = 0;
    if (ffx_fseek(f, (int64_t)off, SEEK_SET) || (n && fwrite(blob, 1, n, f) != n)) r = FFX_ERR_IO;
    else if (off + n < sz && truncate_file(f, off + n)) r = FFX_ERR_IO;
    free(blob);
    if (fclose(f) && !r) r = FFX_ERR_IO;
    return r;
}
