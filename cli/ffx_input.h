/* ffx - input files: WAV / RF64 / BW64, Wave64, AIFF / AIFF-C, CAF and raw PCM,
 * plus tag import from the source file (RIFF INFO, ID3v2, AIFF text chunks,
 * CAF info). Included once by ffx_cli.c. */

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
    if (n) memcpy(b->p + b->n, d, n);
    b->n += n;
    return 0;
}

static uint32_t rd16(const uint8_t *p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8); }
static uint32_t rd32(const uint8_t *p) { return rd16(p) | (rd16(p + 2) << 16); }
static uint64_t rd64(const uint8_t *p) { return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32); }
static uint32_t be16(const uint8_t *p) { return ((uint32_t)p[0] << 8) | p[1]; }
static uint32_t be24(const uint8_t *p) { return ((uint32_t)p[0] << 16) | ((uint32_t)p[1] << 8) | p[2]; }
static uint32_t be32(const uint8_t *p) { return (be16(p) << 16) | be16(p + 2); }
static uint64_t be64(const uint8_t *p) { return ((uint64_t)be32(p) << 32) | be32(p + 4); }

/* "stdin is always treated as a stream (seeking pipes is undefined on Windows)" */
static int is_seekable(FILE *f) { return f != stdin && fseeko(f, 0, SEEK_CUR) == 0; }

/* raw PCM description: --raw-pcm RATE,BITS[f|s|u],CHANNELS[,le|be] */
typedef struct { int set; uint32_t rate; int bits, ch, is_float, sign, be; } raw_spec;

static int parse_raw_spec(const char *s, raw_spec *r) {
    memset(r, 0, sizeof *r);
    char suf = 0, end[8] = {0};
    unsigned rate = 0; int bits = 0, ch = 0;
    int n = sscanf(s, "%u,%d%c", &rate, &bits, &suf);
    if (n < 2) return -1;
    const char *p = strchr(s, ',');
    p = p ? strchr(p + 1, ',') : NULL;
    if (!p) return -1;
    if (sscanf(p + 1, "%d", &ch) != 1) return -1;
    const char *q = strchr(p + 1, ',');
    if (q && sscanf(q + 1, "%7s", end) != 1) return -1;
    r->rate = rate; r->bits = bits; r->ch = ch; r->set = 1;
    if (suf == 'f' || suf == 'F') r->is_float = 1;
    else if (suf == 's' || suf == 'S') r->sign = 1;
    else if (suf == 'u' || suf == 'U') r->sign = -1;
    if (q) {
        if (!strcmp(end, "be") || !strcmp(end, "BE")) r->be = 1;
        else if (strcmp(end, "le") && strcmp(end, "LE")) return -1;
    }
    if (!rate || ch < 1 || ch > 32) return -1;
    if (r->is_float ? bits != 32 : (bits != 8 && bits != 16 && bits != 24 && bits != 32)) return -1;
    if (r->sign == -1 && bits != 8) return -1;
    return 0;
}

typedef struct {
    FILE *f;
    ffx_info info;
    bytes head;               /* every byte before the audio data */
    uint64_t data_len;        /* bytes of audio data, UINT64_MAX if unknown */
    uint64_t frames_left;     /* whole frames left, UINT64_MAX if unknown */
    uint32_t leftover;        /* partial-frame bytes at the end of the data chunk */
    uint8_t partial[256];     /* partial-frame bytes already consumed (streamed input) */
    uint32_t partial_n;
    int block_align;
    size_t chunks_at;         /* offset of the first chunk in head */
    int pad_align;            /* chunk padding after the data (2, 8 or 1) */
} src_in;

static const char *container_name(int c) {
    static const char *n[] = { "WAV", "Wave64", "AIFF", "CAF", "raw PCM" };
    return c >= 0 && c <= FFX_CONTAINER_RAW ? n[c] : "?";
}
static const char *container_ext(int c) {
    static const char *e[] = { ".wav", ".w64", ".aiff", ".caf", ".raw" };
    return c >= 0 && c <= FFX_CONTAINER_RAW ? e[c] : ".wav";
}

/* make head hold at least n bytes */
static int head_fill(src_in *w, size_t n) {
    if (w->head.n >= n) return 0;
    if (n > (64u << 20)) return -1;
    size_t k = n - w->head.n;
    if (bytes_add(&w->head, NULL, 0)) return -1;
    uint8_t tmp[65536];
    while (k) {
        size_t c = k < sizeof tmp ? k : sizeof tmp;
        size_t r = fread(tmp, 1, c, w->f);
        if (bytes_add(&w->head, tmp, r)) return -1;
        if (r < c) return -1;
        k -= r;
    }
    return 0;
}

static uint64_t bytes_to_eof(FILE *f) {
    int64_t cur = ftello(f);
    fseeko(f, 0, SEEK_END);
    int64_t endp = ftello(f);
    fseeko(f, cur, SEEK_SET);
    return endp > cur ? (uint64_t)(endp - cur) : 0;
}

/* declared data length -> usable length (unknown sizes use the file length) */
static void set_data_len(src_in *w, uint64_t declared, int unknown) {
    if (unknown) w->data_len = is_seekable(w->f) ? bytes_to_eof(w->f) : UINT64_MAX;
    else if (is_seekable(w->f)) {
        uint64_t left = bytes_to_eof(w->f);
        w->data_len = left < declared ? left : declared;   /* truncated file */
    } else w->data_len = declared;
}

static int set_format(src_in *w, int is_float, int ch, uint32_t rate, int align, int valid_bits, char *e, size_t el) {
    if (ch < 1 || ch > 32) { snprintf(e, el, "unsupported channel count %d", ch); return -1; }
    if (align <= 0 || align % ch) { snprintf(e, el, "bad block align"); return -1; }
    int cbits = align / ch * 8;
    ffx_info *i = &w->info;
    i->channels = ch;
    i->sample_rate = rate;
    if (is_float) {
        if (cbits != 32) { snprintf(e, el, "%d-bit float is not supported (32-bit float only)", cbits); return -1; }
        i->sample_type = FFX_TYPE_FLOAT; i->bits = 32;
    } else {
        if (cbits != 8 && cbits != 16 && cbits != 24 && cbits != 32) { snprintf(e, el, "unsupported PCM container size %d", cbits); return -1; }
        if (valid_bits > cbits || valid_bits < 1) { snprintf(e, el, "bad bits per sample"); return -1; }
        i->sample_type = FFX_TYPE_INT; i->bits = cbits;
    }
    if (rate == 0) { snprintf(e, el, "bad sample rate"); return -1; }
    w->block_align = align;
    if (w->data_len == UINT64_MAX) { w->frames_left = UINT64_MAX; w->leftover = 0; }
    else { w->frames_left = w->data_len / (uint64_t)align; w->leftover = (uint32_t)(w->data_len % (uint64_t)align); }
    return 0;
}

/* ---- WAV / RF64 / BW64 and Wave64 ----------------------------------------- */
static const uint8_t W64_TAIL[12] = { 0xF3, 0xAC, 0xD3, 0x11, 0x8C, 0xD1, 0x00, 0xC0, 0x4F, 0x8E, 0xDB, 0x8A };
static const uint8_t W64_RIFF[16] = { 'r', 'i', 'f', 'f', 0x2E, 0x91, 0xCF, 0x11, 0xA5, 0xD6, 0x28, 0xDB, 0x04, 0xC1, 0x00, 0x00 };

static int open_riff(src_in *w, int w64, char *e, size_t el) {
    int rf64 = !w64 && (!memcmp(w->head.p, "RF64", 4) || !memcmp(w->head.p, "BW64", 4));
    size_t pos;
    if (w64) {
        if (head_fill(w, 40) || memcmp(w->head.p, W64_RIFF, 16) || memcmp(w->head.p + 24, "wave", 4) || memcmp(w->head.p + 28, W64_TAIL, 12)) {
            snprintf(e, el, "not a Wave64 file"); return -1;
        }
        pos = 40;
    } else {
        if (memcmp(w->head.p + 8, "WAVE", 4)) { snprintf(e, el, "not a WAVE file"); return -1; }
        pos = 12;
    }
    w->chunks_at = pos;
    w->pad_align = w64 ? 8 : 2;
    uint64_t ds64_data = UINT64_MAX;
    int have_fmt = 0, fmt_tag = 0, ch = 0, bits = 0, align = 0;
    uint32_t rate = 0, mask = 0;
    const size_t hl = w64 ? 24 : 8;
    for (;;) {
        if (head_fill(w, pos + hl)) { snprintf(e, el, "no data chunk"); return -1; }
        const uint8_t *c = w->head.p + pos;
        int is_data = w64 ? (!memcmp(c, "data", 4) && !memcmp(c + 4, "\xF3\xAC\xD3\x11", 4)) : !memcmp(c, "data", 4);
        int is_fmt = w64 ? (!memcmp(c, "fmt ", 4) && !memcmp(c + 4, "\xF3\xAC\xD3\x11", 4)) : !memcmp(c, "fmt ", 4);
        uint64_t sz;
        if (w64) { sz = rd64(c + 16); if (sz < 24) { snprintf(e, el, "bad Wave64 chunk"); return -1; } sz -= 24; }
        else sz = rd32(c + 4);
        if (is_data) {
            if (!have_fmt) { snprintf(e, el, "data chunk before fmt chunk"); return -1; }
            pos += hl;
            if (w64) set_data_len(w, sz, 0);
            else if (rf64 && sz == 0xFFFFFFFFu) set_data_len(w, ds64_data, ds64_data == UINT64_MAX);
            else set_data_len(w, sz, sz == 0xFFFFFFFFu || sz == 0);
            break;
        }
        uint64_t csz = w64 ? (sz + 7) & ~(uint64_t)7 : sz + (sz & 1);
        if (csz > (64u << 20) || head_fill(w, pos + hl + (size_t)csz)) { snprintf(e, el, "truncated or oversized chunk before the audio data"); return -1; }
        c = w->head.p + pos;   /* head_fill may have moved the buffer */
        const uint8_t *d = c + hl;
        if (!w64 && !memcmp(c, "ds64", 4) && sz >= 16) ds64_data = rd64(d + 8);
        if (is_fmt) {
            if (sz < 16) { snprintf(e, el, "bad fmt chunk"); return -1; }
            fmt_tag = (int)rd16(d); ch = (int)rd16(d + 2); rate = rd32(d + 4);
            align = (int)rd16(d + 12); bits = (int)rd16(d + 14);
            if (fmt_tag == 0xFFFE && sz >= 40) { mask = rd32(d + 20); fmt_tag = (int)rd16(d + 24); }
            have_fmt = 1;
        }
        pos += hl + (size_t)csz;
    }
    if (fmt_tag != 1 && fmt_tag != 3) { snprintf(e, el, "unsupported WAVE format tag 0x%x (need PCM or IEEE float)", fmt_tag); return -1; }
    w->info.container = w64 ? FFX_CONTAINER_W64 : FFX_CONTAINER_WAV;
    w->info.layout = 0;
    w->info.channel_mask = mask;
    return set_format(w, fmt_tag == 3, ch, rate, align, bits, e, el);
}

/* ---- AIFF / AIFF-C ---------------------------------------------------------- */
static double ext80(const uint8_t *p) {
    int ex = (int)((be16(p) & 0x7FFF)) - 16383 - 63;
    double m = (double)be64(p + 2);
    double v = m;
    if (ex > 0) while (ex--) v *= 2.0; else while (ex++ < 0) v *= 0.5;
    return (p[0] & 0x80) ? -v : v;
}

static int open_aiff(src_in *w, char *e, size_t el) {
    int aifc = !memcmp(w->head.p + 8, "AIFC", 4);
    if (!aifc && memcmp(w->head.p + 8, "AIFF", 4)) { snprintf(e, el, "not an AIFF file"); return -1; }
    size_t pos = 12;
    w->chunks_at = pos;
    w->pad_align = 2;
    int have_comm = 0, ch = 0, ssize = 0, is_float = 0, le = 0;
    double rate = 0;
    for (;;) {
        if (head_fill(w, pos + 8)) { snprintf(e, el, "no SSND chunk"); return -1; }
        const uint8_t *c = w->head.p + pos;
        uint32_t sz = be32(c + 4);
        if (!memcmp(c, "SSND", 4)) {
            if (!have_comm) { snprintf(e, el, "SSND chunk before COMM chunk"); return -1; }
            if (head_fill(w, pos + 16)) { snprintf(e, el, "truncated SSND chunk"); return -1; }
            uint32_t off = be32(w->head.p + pos + 8);
            if (sz < 8 || off > sz - 8 || head_fill(w, pos + 16 + off)) { snprintf(e, el, "bad SSND chunk"); return -1; }
            pos += 16 + off;
            set_data_len(w, (uint64_t)sz - 8 - off, sz == 0xFFFFFFFFu);
            break;
        }
        uint64_t csz = (uint64_t)sz + (sz & 1);
        if (csz > (64u << 20) || head_fill(w, pos + 8 + (size_t)csz)) { snprintf(e, el, "truncated or oversized chunk before the audio data"); return -1; }
        c = w->head.p + pos;   /* head_fill may have moved the buffer */
        const uint8_t *d = c + 8;
        if (!memcmp(c, "COMM", 4)) {
            if (sz < 18) { snprintf(e, el, "bad COMM chunk"); return -1; }
            ch = (int)be16(d); ssize = (int)be16(d + 6); rate = ext80(d + 8);
            if (aifc) {
                if (sz < 22) { snprintf(e, el, "bad COMM chunk"); return -1; }
                const uint8_t *ct = d + 18;
                if (!memcmp(ct, "NONE", 4) || !memcmp(ct, "twos", 4) || !memcmp(ct, "in24", 4) || !memcmp(ct, "in32", 4)) {}
                else if (!memcmp(ct, "sowt", 4)) le = 1;
                else if (!memcmp(ct, "fl32", 4) || !memcmp(ct, "FL32", 4)) is_float = 1;
                else { snprintf(e, el, "unsupported AIFF-C compression '%.4s'", (const char *)ct); return -1; }
            }
            have_comm = 1;
        }
        pos += 8 + (size_t)csz;
    }
    if (ssize < 1 || ssize > 32) { snprintf(e, el, "bad sample size %d", ssize); return -1; }
    if (is_float) ssize = 32;
    int bps = (ssize + 7) / 8;
    w->info.container = FFX_CONTAINER_AIFF;
    w->info.layout = FFX_LAYOUT_SIGNED8 | (le ? 0 : FFX_LAYOUT_BIG_ENDIAN);
    if (!(rate >= 1 && rate < 4294967296.0)) { snprintf(e, el, "bad sample rate"); return -1; }
    return set_format(w, is_float, ch, (uint32_t)(rate + 0.5), bps * ch, ssize, e, el);
}

/* ---- CAF -------------------------------------------------------------------- */
static int open_caf(src_in *w, char *e, size_t el) {
    if (be16(w->head.p + 4) != 1) { snprintf(e, el, "unsupported CAF version"); return -1; }
    size_t pos = 8;
    w->chunks_at = pos;
    w->pad_align = 1;
    int have_desc = 0, ch = 0, bits = 0, align = 0, is_float = 0, le = 0;
    double rate = 0;
    uint32_t mask = 0;
    for (;;) {
        if (head_fill(w, pos + 12)) { snprintf(e, el, "no data chunk"); return -1; }
        const uint8_t *c = w->head.p + pos;
        uint64_t sz = be64(c + 4);
        if (!memcmp(c, "data", 4)) {
            if (!have_desc) { snprintf(e, el, "data chunk before desc chunk"); return -1; }
            if (head_fill(w, pos + 16)) { snprintf(e, el, "truncated data chunk"); return -1; }
            pos += 16;   /* chunk header + edit count */
            int unknown = sz == UINT64_MAX;
            if (!unknown && sz < 4) { snprintf(e, el, "bad data chunk"); return -1; }
            set_data_len(w, unknown ? 0 : sz - 4, unknown);
            break;
        }
        if (sz > (64u << 20) || head_fill(w, pos + 12 + (size_t)sz)) { snprintf(e, el, "truncated or oversized chunk before the audio data"); return -1; }
        c = w->head.p + pos;   /* head_fill may have moved the buffer */
        const uint8_t *d = c + 12;
        if (!memcmp(c, "desc", 4)) {
            if (sz < 32) { snprintf(e, el, "bad desc chunk"); return -1; }
            uint64_t rb = be64(d);
            memcpy(&rate, &rb, 8);
            if (memcmp(d + 8, "lpcm", 4)) { snprintf(e, el, "unsupported CAF format '%.4s' (need lpcm)", (const char *)d + 8); return -1; }
            uint32_t fl = be32(d + 12);
            is_float = fl & 1; le = (fl >> 1) & 1;
            align = (int)be32(d + 16);
            if (be32(d + 20) != 1) { snprintf(e, el, "unsupported CAF packet layout"); return -1; }
            ch = (int)be32(d + 24); bits = (int)be32(d + 28);
            have_desc = 1;
        } else if (!memcmp(c, "chan", 4) && sz >= 12) {
            if (be32(d) == (1u << 16)) mask = be32(d + 4);   /* kCAFChannelLayoutTag_UseChannelBitmap */
        }
        pos += 12 + (size_t)sz;
    }
    w->info.container = FFX_CONTAINER_CAF;
    w->info.layout = FFX_LAYOUT_SIGNED8 | (le ? 0 : FFX_LAYOUT_BIG_ENDIAN);
    w->info.channel_mask = mask;
    if (!(rate >= 1 && rate < 4294967296.0)) { snprintf(e, el, "bad sample rate"); return -1; }
    return set_format(w, is_float, ch, (uint32_t)(rate + 0.5), align, bits, e, el);
}

static int src_open(src_in *w, FILE *f, const raw_spec *raw, char *e, size_t el) {
    memset(w, 0, sizeof(*w));
    w->f = f;
    if (raw && raw->set) {
        w->chunks_at = 0;
        w->info.container = FFX_CONTAINER_RAW;
        /* 8-bit samples are unsigned unless 's' is given (as in WAV) */
        w->info.layout = (raw->be ? FFX_LAYOUT_BIG_ENDIAN : 0) | (raw->bits == 8 && raw->sign == 1 ? FFX_LAYOUT_SIGNED8 : 0);
        set_data_len(w, 0, 1);
        return set_format(w, raw->is_float, raw->ch, raw->rate, raw->bits / 8 * raw->ch, raw->bits, e, el);
    }
    if (head_fill(w, 12)) { snprintf(e, el, "file too short"); return -1; }
    const uint8_t *h = w->head.p;
    if (!memcmp(h, "RIFF", 4) || !memcmp(h, "RF64", 4) || !memcmp(h, "BW64", 4)) return open_riff(w, 0, e, el);
    if (!memcmp(h, "riff", 4)) return open_riff(w, 1, e, el);
    if (!memcmp(h, "FORM", 4)) return open_aiff(w, e, el);
    if (!memcmp(h, "caff", 4)) return open_caf(w, e, el);
    snprintf(e, el, "unrecognised input (WAV, RF64, Wave64, AIFF, AIFF-C or CAF; use --raw-pcm for headerless PCM)");
    return -1;
}

/* read up to n frames of raw bytes; returns frames read */
static uint32_t src_read(src_in *w, uint8_t *buf, uint32_t n) {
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

/* ---- text helpers ------------------------------------------------------------ */
static int valid_utf8(const uint8_t *v, size_t n) {
    for (size_t j = 0; j < n;) {
        uint8_t c = v[j];
        int len = c < 0x80 ? 1 : (c >> 5) == 6 ? 2 : (c >> 4) == 14 ? 3 : (c >> 3) == 30 ? 4 : 0;
        if (!len || j + len > n) return 0;
        for (int z = 1; z < len; z++) if ((v[j + z] & 0xC0) != 0x80) return 0;
        j += len;
    }
    return 1;
}

static void put_utf8(bytes *o, uint32_t c) {
    uint8_t b[4]; size_t n;
    if (c < 0x80) { b[0] = (uint8_t)c; n = 1; }
    else if (c < 0x800) { b[0] = (uint8_t)(0xC0 | (c >> 6)); b[1] = (uint8_t)(0x80 | (c & 63)); n = 2; }
    else if (c < 0x10000) { b[0] = (uint8_t)(0xE0 | (c >> 12)); b[1] = (uint8_t)(0x80 | ((c >> 6) & 63)); b[2] = (uint8_t)(0x80 | (c & 63)); n = 3; }
    else { b[0] = (uint8_t)(0xF0 | (c >> 18)); b[1] = (uint8_t)(0x80 | ((c >> 12) & 63)); b[2] = (uint8_t)(0x80 | ((c >> 6) & 63)); b[3] = (uint8_t)(0x80 | (c & 63)); n = 4; }
    bytes_add(o, b, n);
}

static void latin1_to_utf8(bytes *o, const uint8_t *v, size_t n) { for (size_t j = 0; j < n; j++) put_utf8(o, v[j]); }

/* UTF-16 (be = initial byte order; a BOM at the start of any value switches it) */
static void utf16_to_utf8(bytes *o, const uint8_t *v, size_t n, int be) {
    int start = 1;
    for (size_t j = 0; j + 1 < n; j += 2) {
        uint32_t c = be ? be16(v + j) : rd16(v + j);
        if (start && (c == 0xFEFF || c == 0xFFFE)) { if (c == 0xFFFE) be = !be; continue; }
        start = 0;
        if (c >= 0xD800 && c < 0xDC00 && j + 3 < n) {
            uint32_t c2 = be ? be16(v + j + 2) : rd16(v + j + 2);
            if (c2 >= 0xDC00 && c2 < 0xE000) { c = 0x10000 + ((c - 0xD800) << 10) + (c2 - 0xDC00); j += 2; }
        }
        if (c == 0) start = 1;
        put_utf8(o, c);
    }
}

/* text of unknown encoding: UTF-8 (BOM optional), UTF-16 with BOM, else the
 * system code page on Windows or Latin-1 elsewhere. NUL-terminated result. */
static char *text_to_utf8(const uint8_t *v, size_t n, size_t *out_len) {
    bytes o = {0};
    if (n >= 3 && v[0] == 0xEF && v[1] == 0xBB && v[2] == 0xBF) { v += 3; n -= 3; bytes_add(&o, v, n); }
    else if (n >= 2 && ((v[0] == 0xFF && v[1] == 0xFE) || (v[0] == 0xFE && v[1] == 0xFF))) utf16_to_utf8(&o, v, n, v[0] == 0xFE);
    else if (valid_utf8(v, n)) bytes_add(&o, v, n);
    else {
#ifdef _WIN32
        int wn = n < 0x7FFFFFFF ? MultiByteToWideChar(CP_ACP, 0, (const char *)v, (int)n, NULL, 0) : 0;
        wchar_t *wb = wn > 0 ? (wchar_t *)malloc(sizeof(wchar_t) * (size_t)wn) : NULL;
        if (wb && MultiByteToWideChar(CP_ACP, 0, (const char *)v, (int)n, wb, wn) == wn) utf16_to_utf8(&o, (const uint8_t *)wb, (size_t)wn * 2, 0);
        else latin1_to_utf8(&o, v, n);
        free(wb);
#else
        latin1_to_utf8(&o, v, n);
#endif
    }
    bytes_add(&o, "", 1);
    if (!o.p) return NULL;
    if (out_len) *out_len = o.n - 1;
    return (char *)o.p;
}

/* set a text tag unless the key already has a value; trailing NULs and spaces
 * are dropped, inner NULs separate multiple values */
static void tag_fill(ffx_tags *t, const char *key, const uint8_t *v, size_t n, int latin1) {
    while (n && (v[n - 1] == 0 || v[n - 1] == ' ')) n--;
    if (!n || ffx_tags_find(t, key) >= 0) return;
    bytes o = {0};
    if (latin1 && !valid_utf8(v, n)) latin1_to_utf8(&o, v, n); else bytes_add(&o, v, n);
    if (o.p) ffx_tags_set_text(t, key, (const char *)o.p, (uint32_t)o.n);
    free(o.p);
}

/* ---- ID3v2 ------------------------------------------------------------------- */
static uint32_t syncsafe(const uint8_t *p) { return ((uint32_t)(p[0] & 127) << 21) | ((uint32_t)(p[1] & 127) << 14) | ((uint32_t)(p[2] & 127) << 7) | (p[3] & 127); }
static size_t unsync(uint8_t *b, size_t n) {   /* remove 0x00 after 0xFF */
    size_t o = 0;
    for (size_t i = 0; i < n; i++) { b[o++] = b[i]; if (b[i] == 0xFF && i + 1 < n && b[i + 1] == 0) i++; }
    return o;
}

/* decode an ID3 string of encoding enc; returns bytes consumed including the terminator when term */
static size_t id3_str(bytes *o, int enc, const uint8_t *p, size_t n, int term) {
    size_t e = n, next = n;
    if (term) {
        if (enc == 1 || enc == 2) { for (size_t i = 0; i + 1 < n; i += 2) if (!p[i] && !p[i + 1]) { e = i; next = i + 2; break; } }
        else { const uint8_t *z = (const uint8_t *)memchr(p, 0, n); if (z) { e = (size_t)(z - p); next = e + 1; } }
    }
    if (enc == 0) latin1_to_utf8(o, p, e);
    else if (enc == 1) utf16_to_utf8(o, p, e, 0);
    else if (enc == 2) utf16_to_utf8(o, p, e, 1);
    else bytes_add(o, p, e);
    return next;
}

static void id3_frame(ffx_tags *t, int ver, const char *id, const uint8_t *d, size_t n) {
    static const char *map[][3] = {
        {"TIT2", "TT2", "Title"}, {"TPE1", "TP1", "Artist"}, {"TALB", "TAL", "Album"}, {"TPE2", "TP2", "Album Artist"},
        {"TRCK", "TRK", "Track"}, {"TPOS", "TPA", "Disc"}, {"TDRC", "", "Year"}, {"TYER", "TYE", "Year"},
        {"TCON", "TCO", "Genre"}, {"TCOM", "TCM", "Composer"}, {"TCOP", "TCR", "Copyright"}, {"TPUB", "TPB", "Publisher"},
        {"TSRC", "TRC", "ISRC"}, {"TBPM", "TBP", "BPM"}, {"TIT3", "TT3", "Subtitle"}, {"TIT1", "TT1", "Grouping"},
        {"TEXT", "TXT", "Lyricist"}, {"TPE3", "TP3", "Conductor"}, {"TENC", "TEN", "EncodedBy"}, {"TLAN", "TLA", "Language"},
        {"TMOO", "", "Mood"},
    };
    static const char *pics[] = { "Other", "Png Icon", "Icon", "Front", "Back", "Leaflet", "Media", "Lead Artist", "Artist",
        "Conductor", "Band", "Composer", "Lyricist", "Recording Location", "During Recording", "During Performance",
        "Video Capture", "A Bright Coloured Fish", "Illustration", "Band Logotype", "Publisher Logotype" };
    if (n < 1) return;
    int enc = d[0];
    if (enc > 3) return;
    bytes o = {0};
    if (id[0] == 'T' && strcmp(id, "TXXX") && strcmp(id, "TXX")) {
        for (size_t m = 0; m < sizeof map / sizeof map[0]; m++) {
            if (strcmp(id, ver == 2 ? map[m][1] : map[m][0])) continue;
            id3_str(&o, enc, d + 1, n - 1, 0);
            tag_fill(t, map[m][2], o.p, o.n, 0);
            break;
        }
    } else if (!strcmp(id, "TXXX") || !strcmp(id, "TXX")) {
        size_t k = id3_str(&o, enc, d + 1, n - 1, 1);
        bytes_add(&o, "", 1);
        bytes v = {0};
        id3_str(&v, enc, d + 1 + k, n - 1 - k, 0);
        if (o.p && o.p[0]) tag_fill(t, (const char *)o.p, v.p, v.n, 0);
        free(v.p);
    } else if (!strcmp(id, "COMM") || !strcmp(id, "COM") || !strcmp(id, "USLT") || !strcmp(id, "ULT")) {
        if (n < 4) return;
        bytes desc = {0};
        size_t k = id3_str(&desc, enc, d + 4, n - 4, 1);
        if (!desc.n) {   /* only the plain comment / lyrics (descriptions are usually app data) */
            id3_str(&o, enc, d + 4 + k, n - 4 - k, 0);
            tag_fill(t, id[0] == 'C' ? "Comment" : "Lyrics", o.p, o.n, 0);
        }
        free(desc.p);
    } else if (!strcmp(id, "APIC") || !strcmp(id, "PIC")) {
        size_t p = 1;
        char ext[8] = "jpg";
        if (ver == 2) {
            if (n < 5) return;
            if (!memcmp(d + 1, "PNG", 3) || !memcmp(d + 1, "png", 3)) strcpy(ext, "png");
            p = 4;
        } else {
            const uint8_t *z = (const uint8_t *)memchr(d + 1, 0, n - 1);
            if (!z) return;
            if (strstr((const char *)d + 1, "png")) strcpy(ext, "png");
            p = (size_t)(z - d) + 1;
        }
        if (p >= n) return;
        int type = d[p++];
        bytes desc = {0};
        p += id3_str(&desc, enc, d + p, n - p, 1);
        free(desc.p);
        if (p >= n) return;
        if (n - p >= 8 && !memcmp(d + p, "\x89PNG", 4)) strcpy(ext, "png");
        char key[64], fn[32];
        snprintf(key, sizeof key, "Cover Art (%s)", type >= 0 && type < 21 ? pics[type] : "Other");
        snprintf(fn, sizeof fn, "cover.%s", ext);
        if (ffx_tags_find(t, key) < 0 && n - p < (16u << 20)) ffx_tags_set_picture(t, key, fn, d + p, (uint32_t)(n - p));
    }
    free(o.p);
}

static void id3_import(ffx_tags *t, const uint8_t *p, size_t n) {
    if (n < 10 || memcmp(p, "ID3", 3)) return;
    int ver = p[3], fl = p[5];
    if (ver < 2 || ver > 4) return;
    size_t size = syncsafe(p + 6);
    if (size > n - 10) size = n - 10;
    uint8_t *b = (uint8_t *)malloc(size ? size : 1);
    if (!b) return;
    memcpy(b, p + 10, size);
    if ((fl & 0x80) && ver < 4) size = unsync(b, size);
    size_t q = 0;
    if (fl & 0x40) {
        if (ver == 2) { free(b); return; }                  /* v2.2: compression */
        if (size < 4) { free(b); return; }
        q = ver == 3 ? 4 + be32(b) : syncsafe(b);
    }
    const size_t fh = ver == 2 ? 6 : 10;
    while (q + fh <= size) {
        char id[5] = {0};
        size_t fs; int ff = 0;
        memcpy(id, b + q, ver == 2 ? 3 : 4);
        if (!id[0]) break;                                  /* padding */
        if (ver == 2) fs = be24(b + q + 3);
        else { fs = ver == 4 ? syncsafe(b + q + 4) : be32(b + q + 4); ff = (int)be16(b + q + 8); }
        q += fh;
        if (fs > size - q) break;
        uint8_t *fd = b + q, *tmp = NULL;
        size_t fn = fs;
        q += fs;
        if (ver == 4) {
            if (ff & 0x000C) continue;                      /* compressed / encrypted */
            if (ff & 0x0040) { if (fn < 1) continue; fd++; fn--; }
            if (ff & 0x0001) { if (fn < 4) continue; fd += 4; fn -= 4; }
            if ((ff & 0x0002) || (fl & 0x80)) {
                tmp = (uint8_t *)malloc(fn ? fn : 1);
                if (!tmp) continue;
                memcpy(tmp, fd, fn); fn = unsync(tmp, fn); fd = tmp;
            }
        } else if (ver == 3) {
            if (ff & 0x00C0) continue;
            if (ff & 0x0020) { if (fn < 1) continue; fd++; fn--; }
        }
        id3_frame(t, ver, id, fd, fn);
        free(tmp);
    }
    free(b);
}

/* ---- chunk walking for tag import -------------------------------------------- */
/* RIFF LIST/INFO text -> APEv2 keys */
static void riff_info(ffx_tags *t, const uint8_t *p, size_t n) {
    static const char *map[][2] = {
        {"INAM", "Title"}, {"IART", "Artist"}, {"IPRD", "Album"}, {"ICMT", "Comment"}, {"ICRD", "Year"},
        {"IGNR", "Genre"}, {"ITRK", "Track"}, {"IPRT", "Track"}, {"ICOP", "Copyright"}, {"ICMS", "Commissioned"},
        {"IENG", "Engineer"}, {"ISRC", "Source"}, {"ISBJ", "Subject"}, {"IKEY", "Keywords"}, {"ICOM", "Composer"},
    };
    if (n < 4 || memcmp(p, "INFO", 4)) return;
    for (size_t q = 4; q + 8 <= n;) {
        uint32_t sz = rd32(p + q + 4);
        if (sz > n - q - 8) break;
        for (size_t m = 0; m < sizeof map / sizeof map[0]; m++)
            if (!memcmp(p + q, map[m][0], 4)) { tag_fill(t, map[m][1], p + q + 8, sz, 1); break; }
        q += 8 + (size_t)sz + (sz & 1);
    }
}

/* AIFF NAME/AUTH/(c) /ANNO, CAF info */
static void other_tags(ffx_tags *t, int container, const uint8_t *id, const uint8_t *d, size_t n) {
    if (container == FFX_CONTAINER_AIFF) {
        static const char *map[][2] = { {"NAME", "Title"}, {"AUTH", "Artist"}, {"(c) ", "Copyright"}, {"ANNO", "Comment"} };
        for (size_t m = 0; m < 4; m++) if (!memcmp(id, map[m][0], 4)) tag_fill(t, map[m][1], d, n, 1);
    } else if (container == FFX_CONTAINER_CAF && !memcmp(id, "info", 4) && n >= 4) {
        static const char *map[][2] = {
            {"title", "Title"}, {"artist", "Artist"}, {"album", "Album"}, {"track number", "Track"}, {"year", "Year"},
            {"genre", "Genre"}, {"composer", "Composer"}, {"comments", "Comment"}, {"copyright", "Copyright"},
            {"lyricist", "Lyricist"}, {"recorded date", "Year"},
        };
        size_t q = 4;
        for (uint32_t k = be32(d); k && q < n; k--) {
            const uint8_t *kz = (const uint8_t *)memchr(d + q, 0, n - q);
            if (!kz) break;
            size_t vo = (size_t)(kz - d) + 1;
            const uint8_t *vz = vo < n ? (const uint8_t *)memchr(d + vo, 0, n - vo) : NULL;
            size_t vl = vz ? (size_t)(vz - d) - vo : n - vo;
            for (size_t m = 0; m < sizeof map / sizeof map[0]; m++)
                if (!strcmp((const char *)d + q, map[m][0])) { tag_fill(t, map[m][1], d + vo, vl, 0); break; }
            q = vo + vl + 1;
        }
    }
}

/* walk the chunks in buf[off..n) of the given container; pass 0 imports ID3v2,
 * pass 1 the native text tags (so ID3, which can hold Unicode, wins) */
static void walk_tags(ffx_tags *t, int container, const uint8_t *buf, size_t n, size_t off, int pass) {
    if (container == FFX_CONTAINER_RAW) return;
    const size_t hl = container == FFX_CONTAINER_W64 ? 24 : container == FFX_CONTAINER_CAF ? 12 : 8;
    size_t pos = off;
    while (pos + hl <= n) {
        const uint8_t *c = buf + pos;
        uint64_t sz, adv;
        if (container == FFX_CONTAINER_W64) { sz = rd64(c + 16); if (sz < 24) break; sz -= 24; adv = (sz + 7) & ~(uint64_t)7; }
        else if (container == FFX_CONTAINER_CAF) { sz = be64(c + 4); adv = sz; }
        else if (container == FFX_CONTAINER_AIFF) { sz = be32(c + 4); adv = sz + (sz & 1); }
        else { sz = rd32(c + 4); adv = sz + (sz & 1); }
        if (!memcmp(c, "data", 4) || !memcmp(c, "SSND", 4)) break;   /* audio (size refers to data outside buf) */
        if (sz > n - pos - hl) break;
        const uint8_t *d = c + hl;
        int id3 = !memcmp(c, "id3 ", 4) || !memcmp(c, "ID3 ", 4);
        if (pass == 0 && id3) id3_import(t, d, (size_t)sz);
        if (pass == 1) {
            if (container == FFX_CONTAINER_WAV && !memcmp(c, "LIST", 4)) riff_info(t, d, (size_t)sz);
            else other_tags(t, container, c, d, (size_t)sz);
        }
        if (adv > n - pos - hl) break;
        pos += hl + (size_t)adv;
    }
}
