/* FloatFlux - APEv2 tags (the same format foobar2000, Monkey's Audio and
 * WavPack use). The tag lives after the codec data; rewriting it never touches
 * the audio. Pictures are binary items ("Cover Art (Front)" etc.) holding
 * "filename\0" followed by the image bytes. */
#include "ffx.h"
#include "ffx_internal.h"
#include <stdlib.h>
#include <string.h>

#define APE_HEADER_SIZE 32
#define APE_VERSION 2000
#define APE_FLAG_HAS_HEADER 0x80000000u
#define APE_FLAG_IS_HEADER  0x20000000u
#define APE_ITEM_BINARY     (1u << 1)
#define APE_MAX_TAG (64u << 20)

typedef struct { char *key; uint8_t *val; uint32_t size; int binary; } tag_item;
struct ffx_tags { tag_item *it; int n, cap; };

ffx_tags *ffx_tags_new(void) { return (ffx_tags *)calloc(1, sizeof(ffx_tags)); }

void ffx_tags_free(ffx_tags *t) {
    if (!t) return;
    for (int i = 0; i < t->n; i++) { free(t->it[i].key); free(t->it[i].val); }
    free(t->it);
    free(t);
}

int ffx_tags_count(const ffx_tags *t) { return t ? t->n : 0; }

const char *ffx_tags_key(const ffx_tags *t, int i) { return (t && i >= 0 && i < t->n) ? t->it[i].key : NULL; }

const uint8_t *ffx_tags_value(const ffx_tags *t, int i, uint32_t *size, int *binary) {
    if (!t || i < 0 || i >= t->n) return NULL;
    if (size) *size = t->it[i].size;
    if (binary) *binary = t->it[i].binary;
    return t->it[i].val;
}

static int key_eq(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        int x = (unsigned char)*a, y = (unsigned char)*b;
        if (x >= 'a' && x <= 'z') x -= 32;
        if (y >= 'a' && y <= 'z') y -= 32;
        if (x != y) return 0;
    }
    return *a == *b;
}

int ffx_tags_find(const ffx_tags *t, const char *key) {
    if (!t || !key) return -1;
    for (int i = 0; i < t->n; i++) if (key_eq(t->it[i].key, key)) return i;
    return -1;
}

const char *ffx_tags_get(const ffx_tags *t, const char *key) {
    int i = ffx_tags_find(t, key);
    return (i >= 0 && !t->it[i].binary) ? (const char *)t->it[i].val : NULL;
}

/* valid APEv2 key: 2..255 printable ASCII, not ID3/TAG/OggS/MP+ */
static int key_ok(const char *k) {
    size_t n = strlen(k);
    if (n < 2 || n > 255) return 0;
    for (size_t i = 0; i < n; i++) if ((unsigned char)k[i] < 0x20 || (unsigned char)k[i] > 0x7E) return 0;
    if (key_eq(k, "ID3") || key_eq(k, "TAG") || key_eq(k, "OggS") || key_eq(k, "MP+")) return 0;
    return 1;
}

int ffx_tags_remove(ffx_tags *t, const char *key) {
    int i = ffx_tags_find(t, key);
    if (i < 0) return 0;
    free(t->it[i].key); free(t->it[i].val);
    memmove(t->it + i, t->it + i + 1, sizeof(tag_item) * (size_t)(t->n - i - 1));
    t->n--;
    return 1;
}

/* store a copy; text values keep a terminating NUL that is not part of size */
static int set_item(ffx_tags *t, const char *key, const void *val, uint32_t size, int binary) {
    if (!t || !key || !key_ok(key) || size > APE_MAX_TAG) return FFX_ERR_PARAM;
    uint8_t *v = (uint8_t *)malloc((size_t)size + 1);
    if (!v) return FFX_ERR_MEMORY;
    if (size) memcpy(v, val, size);
    v[size] = 0;
    int i = ffx_tags_find(t, key);
    if (i >= 0) {
        free(t->it[i].val);
        t->it[i].val = v; t->it[i].size = size; t->it[i].binary = binary;
        return 0;
    }
    if (t->n == t->cap) {
        int c = t->cap ? t->cap * 2 : 16;
        tag_item *q = (tag_item *)realloc(t->it, sizeof(tag_item) * (size_t)c);
        if (!q) { free(v); return FFX_ERR_MEMORY; }
        t->it = q; t->cap = c;
    }
    size_t kl = strlen(key);
    char *k = (char *)malloc(kl + 1);
    if (!k) { free(v); return FFX_ERR_MEMORY; }
    memcpy(k, key, kl + 1);
    t->it[t->n].key = k; t->it[t->n].val = v; t->it[t->n].size = size; t->it[t->n].binary = binary;
    t->n++;
    return 0;
}

int ffx_tags_set(ffx_tags *t, const char *key, const char *value) {
    if (!value || !*value) { ffx_tags_remove(t, key); return 0; }
    size_t n = strlen(value);
    if (n > APE_MAX_TAG) return FFX_ERR_PARAM;
    return set_item(t, key, value, (uint32_t)n, 0);
}

int ffx_tags_set_text(ffx_tags *t, const char *key, const char *value, uint32_t size) {
    if (!value || !size) { ffx_tags_remove(t, key); return 0; }
    return set_item(t, key, value, size, 0);
}

int ffx_tags_set_binary(ffx_tags *t, const char *key, const void *data, uint32_t size) {
    return set_item(t, key, data, size, 1);
}

int ffx_tags_set_picture(ffx_tags *t, const char *key, const char *filename, const void *data, uint32_t size) {
    if (!key) key = "Cover Art (Front)";
    if (!filename) filename = "";
    size_t fl = strlen(filename);
    if (fl > 1024 || (uint64_t)fl + 1 + size > APE_MAX_TAG) return FFX_ERR_PARAM;
    uint8_t *b = (uint8_t *)malloc(fl + 1 + (size_t)size);
    if (!b) return FFX_ERR_MEMORY;
    memcpy(b, filename, fl + 1);
    if (size) memcpy(b + fl + 1, data, size);
    int r = set_item(t, key, b, (uint32_t)(fl + 1 + size), 1);
    free(b);
    return r;
}

const uint8_t *ffx_tags_get_picture(const ffx_tags *t, const char *key, const char **filename, uint32_t *size) {
    int i = ffx_tags_find(t, key ? key : "Cover Art (Front)");
    if (i < 0 || !t->it[i].binary) return NULL;
    const uint8_t *v = t->it[i].val;
    const uint8_t *z = (const uint8_t *)memchr(v, 0, t->it[i].size);
    if (!z) return NULL;
    if (filename) *filename = (const char *)v;
    if (size) *size = t->it[i].size - (uint32_t)(z + 1 - v);
    return z + 1;
}

/* ---- serialisation ------------------------------------------------------- */
static void ape_hdr(uint8_t *p, uint32_t size, uint32_t count, uint32_t flags) {
    memcpy(p, "APETAGEX", 8);
    ffx_wr32(p + 8, APE_VERSION);
    ffx_wr32(p + 12, size);
    ffx_wr32(p + 16, count);
    ffx_wr32(p + 20, flags);
    memset(p + 24, 0, 8);
}

uint8_t *ffx_tags_serialize(const ffx_tags *t, size_t *len) {
    *len = 0;
    if (!t || !t->n) return NULL;
    size_t body = 0;
    for (int i = 0; i < t->n; i++) body += 8 + strlen(t->it[i].key) + 1 + t->it[i].size;
    size_t total = APE_HEADER_SIZE + body + APE_HEADER_SIZE;
    if (body + APE_HEADER_SIZE > APE_MAX_TAG) return NULL;
    uint8_t *o = (uint8_t *)malloc(total);
    if (!o) return NULL;
    uint32_t tsize = (uint32_t)(body + APE_HEADER_SIZE);
    ape_hdr(o, tsize, (uint32_t)t->n, APE_FLAG_HAS_HEADER | APE_FLAG_IS_HEADER);
    uint8_t *p = o + APE_HEADER_SIZE;
    for (int i = 0; i < t->n; i++) {
        size_t kl = strlen(t->it[i].key);
        ffx_wr32(p, t->it[i].size);
        ffx_wr32(p + 4, t->it[i].binary ? APE_ITEM_BINARY : 0);
        memcpy(p + 8, t->it[i].key, kl + 1);
        memcpy(p + 8 + kl + 1, t->it[i].val, t->it[i].size);
        p += 8 + kl + 1 + t->it[i].size;
    }
    ape_hdr(p, tsize, (uint32_t)t->n, APE_FLAG_HAS_HEADER);
    *len = total;
    return o;
}

static int parse_items(const uint8_t *items, size_t size, uint32_t count, ffx_tags **out) {
    ffx_tags *t = ffx_tags_new();
    if (!t) return FFX_ERR_MEMORY;
    size_t p = 0;
    for (uint32_t i = 0; i < count && p + 8 < size; i++) {
        uint32_t vs = ffx_rd32(items + p), fl = ffx_rd32(items + p + 4);
        const char *k = (const char *)items + p + 8;
        const char *kz = (const char *)memchr(k, 0, size - p - 8);
        if (!kz) break;
        size_t vo = (size_t)(kz - (const char *)items) + 1;
        if (vs > size - vo) break;
        int kind = (int)((fl >> 1) & 3);
        if (key_ok(k)) set_item(t, k, items + vo, vs, kind != 0);
        p = vo + vs;
    }
    *out = t;
    return 0;
}

/* Find and read the APEv2 tag at the end of a seekable stream. `start` is the
 * first byte that may belong to the tag (ffx_decoder_stream_end()). A trailing
 * ID3v1 tag is skipped. Returns 1 if a tag was found, 0 if not, <0 on error;
 * *tag_offset receives where the tag (or, without one, the tag area) begins. */
int ffx_tags_read(const ffx_io *io, uint64_t start, uint64_t file_size, ffx_tags **out, uint64_t *tag_offset) {
    *out = NULL;
    if (tag_offset) *tag_offset = start;
    if (!io->seek || file_size < start) return FFX_ERR_PARAM;
    uint64_t end = file_size;
    uint8_t f[APE_HEADER_SIZE];
    if (end >= start + 128) {
        uint8_t id3[3];
        if (io->seek(io->ctx, end - 128) == 0 && io->read(io->ctx, id3, 3) == 3 && !memcmp(id3, "TAG", 3)) end -= 128;
    }
    if (end < start + APE_HEADER_SIZE) return 0;
    if (io->seek(io->ctx, end - APE_HEADER_SIZE) || io->read(io->ctx, f, APE_HEADER_SIZE) != APE_HEADER_SIZE) return FFX_ERR_IO;
    if (memcmp(f, "APETAGEX", 8)) return 0;
    uint32_t size = ffx_rd32(f + 12), count = ffx_rd32(f + 16), flags = ffx_rd32(f + 20);
    if (size < APE_HEADER_SIZE || size > APE_MAX_TAG || size > end - start) return FFX_ERR_CORRUPT;
    uint64_t items_off = end - size;
    uint64_t toff = items_off - ((flags & APE_FLAG_HAS_HEADER) && items_off >= start + APE_HEADER_SIZE ? APE_HEADER_SIZE : 0);
    size_t n = size - APE_HEADER_SIZE;
    uint8_t *b = (uint8_t *)malloc(n ? n : 1);
    if (!b) return FFX_ERR_MEMORY;
    size_t got = 0;
    if (io->seek(io->ctx, items_off)) { free(b); return FFX_ERR_IO; }
    while (got < n) {
        size_t r = io->read(io->ctx, b + got, n - got);
        if (r == 0 || r == (size_t)-1) { free(b); return FFX_ERR_IO; }
        got += r;
    }
    int r = parse_items(b, n, count, out);
    free(b);
    if (r < 0) return r;
    if (tag_offset) *tag_offset = toff;
    return 1;
}
