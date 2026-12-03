/* FloatFlux - stream container and decoder.
 *
 * File layout (little endian), format 2:
 *   header   80 bytes fixed + head wrapper (original file bytes before the PCM data)
 *   frames   repeated: "FXFR" u32 payload_len, u32 nframes, u32 index,
 *            u32 crc32(bytes 4..15 + payload), payload
 *   seek     "FXSK" u32 count, u64 offset[count], u32 crc32(offsets)
 *   tail     original file bytes after the PCM data
 *   [tags]   optional APEv2 tag
 * Format 1 frames: "FXFR" u32 payload_len, u32 nframes, u32 crc32(payload).
 *
 * Fixed header:
 *    0 "FFLX"   4 u16 version   6 u16 flags: bit 0 md5 valid, bits 8-11 container,
 *                                            bit 12 big endian, bit 13 signed 8-bit
 *    8 u8 sample_type  9 u8 bits  10 u16 channels  12 u32 sample_rate
 *   16 u64 total_frames  24 u32 frame_len  28 u32 channel_mask  32 md5[16]
 *   48 u64 seek_offset  56 u64 tail_offset  64 u32 tail_len  68 u32 head_len
 *   72 u8 level+1 (0 = unknown)  73 u8[3] encoder version major, minor, patch
 *   76 u32 crc32(bytes 0..75)                                               */
#include "ffx.h"
#include "ffx_internal.h"
#include <stdlib.h>
#include <string.h>

#define FRAME_MAGIC 0x52465846u  /* "FXFR" */
#define SEEK_MAGIC  0x4B535846u  /* "FXSK" */
#define FILE_MAGIC  0x584C4646u  /* "FFLX" */
#define MAX_FRAME_LEN (1u << 22)
#define MAX_WRAP (64u << 20)

void ffx_free(void *p) { free(p); }

const char *ffx_strerror(int err) {
    switch (err) {
    case FFX_OK: return "ok";
    case FFX_ERR_IO: return "I/O error";
    case FFX_ERR_FORMAT: return "not a FloatFlux file or unsupported version";
    case FFX_ERR_CORRUPT: return "corrupt data (CRC mismatch)";
    case FFX_ERR_MEMORY: return "out of memory";
    case FFX_ERR_PARAM: return "invalid parameter";
    default: return "unknown error";
    }
}

static int info_valid(const ffx_info *i) {
    if (i->channels < 1 || i->channels > FFX_MAX_CHANNELS) return 0;
    if (i->sample_type == FFX_TYPE_FLOAT) { if (i->bits != 32) return 0; }
    else if (i->sample_type == FFX_TYPE_INT) { if (i->bits != 8 && i->bits != 16 && i->bits != 24 && i->bits != 32) return 0; }
    else return 0;
    if (i->frame_len < 1 || i->frame_len > MAX_FRAME_LEN) return 0;
    if (i->sample_rate == 0) return 0;
    if (i->container < 0 || i->container > FFX_CONTAINER_RAW) return 0;
    if (i->layout & ~(FFX_LAYOUT_BIG_ENDIAN | FFX_LAYOUT_SIGNED8)) return 0;
    return 1;
}

static ffx_frame_cfg to_cfg(const ffx_info *i) {
    ffx_frame_cfg c;
    c.sample_type = i->sample_type == FFX_TYPE_FLOAT ? FFX_SAMPLE_FLOAT : FFX_SAMPLE_INT;
    c.bits = i->bits;
    c.channels = i->channels;
    return c;
}

/* ---- packing ------------------------------------------------------------ */
size_t ffx_bytes_per_sample(const ffx_info *info) { return (size_t)info->bits / 8; }

void ffx_unpack(const ffx_info *info, const uint8_t *s, int32_t *d, size_t n) {
    if (info->layout & FFX_LAYOUT_BIG_ENDIAN) {
        switch (info->bits) {
        case 8:  break;
        case 16: for (size_t i = 0; i < n; i++, s += 2) d[i] = (int16_t)(uint16_t)((s[0] << 8) | s[1]); return;
        case 24: for (size_t i = 0; i < n; i++, s += 3) d[i] = (int32_t)(((uint32_t)s[0] << 24) | ((uint32_t)s[1] << 16) | ((uint32_t)s[2] << 8)) >> 8; return;
        default: for (size_t i = 0; i < n; i++, s += 4) d[i] = (int32_t)(((uint32_t)s[0] << 24) | ((uint32_t)s[1] << 16) | ((uint32_t)s[2] << 8) | s[3]); return;
        }
    }
    switch (info->bits) {
    case 8:
        if (info->layout & FFX_LAYOUT_SIGNED8) for (size_t i = 0; i < n; i++) d[i] = (int8_t)s[i];
        else for (size_t i = 0; i < n; i++) d[i] = (int32_t)s[i] - 128;
        break;
    case 16: for (size_t i = 0; i < n; i++, s += 2) d[i] = (int16_t)(uint16_t)(s[0] | (s[1] << 8)); break;
    case 24: for (size_t i = 0; i < n; i++, s += 3) d[i] = (int32_t)(((uint32_t)s[0] << 8) | ((uint32_t)s[1] << 16) | ((uint32_t)s[2] << 24)) >> 8; break;
    default: for (size_t i = 0; i < n; i++, s += 4) d[i] = (int32_t)ffx_rd32(s); break;
    }
}

void ffx_pack(const ffx_info *info, const int32_t *s, uint8_t *d, size_t n) {
    if (info->layout & FFX_LAYOUT_BIG_ENDIAN) {
        switch (info->bits) {
        case 8:  break;
        case 16: for (size_t i = 0; i < n; i++, d += 2) { uint32_t v = (uint32_t)s[i]; d[0] = (uint8_t)(v >> 8); d[1] = (uint8_t)v; } return;
        case 24: for (size_t i = 0; i < n; i++, d += 3) { uint32_t v = (uint32_t)s[i]; d[0] = (uint8_t)(v >> 16); d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)v; } return;
        default: for (size_t i = 0; i < n; i++, d += 4) { uint32_t v = (uint32_t)s[i]; d[0] = (uint8_t)(v >> 24); d[1] = (uint8_t)(v >> 16); d[2] = (uint8_t)(v >> 8); d[3] = (uint8_t)v; } return;
        }
    }
    switch (info->bits) {
    case 8:
        if (info->layout & FFX_LAYOUT_SIGNED8) for (size_t i = 0; i < n; i++) d[i] = (uint8_t)s[i];
        else for (size_t i = 0; i < n; i++) d[i] = (uint8_t)(s[i] + 128);
        break;
    case 16: for (size_t i = 0; i < n; i++, d += 2) ffx_wr16(d, (uint32_t)s[i]); break;
    case 24: for (size_t i = 0; i < n; i++, d += 3) { uint32_t v = (uint32_t)s[i]; d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); } break;
    default: for (size_t i = 0; i < n; i++, d += 4) ffx_wr32(d, (uint32_t)s[i]); break;
    }
}

/* ---- frames ------------------------------------------------------------- */
static int is_v1(const ffx_info *i) { return i->format_version == 1; }
size_t ffx_frame_header_size(const ffx_info *info) { return is_v1(info) ? FFX_FRAME_HEADER_SIZE_V1 : FFX_FRAME_HEADER_SIZE; }

size_t ffx_frame_max_bytes(const ffx_info *info, uint32_t nframes) {
    ffx_frame_cfg c = to_cfg(info);
    return ffx_frame_header_size(info) + ffx_frame_bound(&c, nframes);
}

/* CRC of a frame: format 2 covers the header fields after the magic as well */
static uint32_t frame_crc(int v1, const uint8_t *frame, const uint8_t *payload, size_t plen) {
    return v1 ? ffx_crc32(0, payload, plen) : ffx_crc32(ffx_crc32(0, frame + 4, 12), payload, plen);
}
static uint32_t frame_stored_crc(int v1, const uint8_t *frame) { return ffx_rd32(frame + (v1 ? 12 : 16)); }

size_t ffx_encode_frame(const ffx_info *info, int level, const int32_t *samples, uint32_t nframes,
                        uint32_t index, uint8_t *out, size_t cap) {
    if (!info_valid(info) || nframes == 0 || nframes > info->frame_len) return 0;
    if (info->sample_type == FFX_TYPE_INT && info->bits < 32) {
        /* reject out-of-range samples: the decoder validates the range */
        int64_t lim = (int64_t)1 << (info->bits - 1);
        size_t n = (size_t)nframes * info->channels;
        for (size_t i = 0; i < n; i++) if (samples[i] >= lim || samples[i] < -lim) return 0;
    }
    ffx_frame_cfg c = to_cfg(info);
    const int v1 = is_v1(info);
    const size_t hs = ffx_frame_header_size(info);
    if (cap < hs) return 0;
    size_t len = ffx_frame_encode(&c, level, samples, nframes, out + hs, cap - hs);
    if (!len) return 0;
    ffx_wr32(out, FRAME_MAGIC);
    ffx_wr32(out + 4, (uint32_t)len);
    ffx_wr32(out + 8, nframes);
    if (!v1) ffx_wr32(out + 12, index);
    ffx_wr32(out + hs - 4, frame_crc(v1, out, out + hs, len));
    return len + hs;
}

int ffx_parse_frame_header(const ffx_info *info, const uint8_t *hdr, uint32_t *payload_len, uint32_t *nframes, uint32_t *index) {
    if (ffx_rd32(hdr) != FRAME_MAGIC) return -1;
    *payload_len = ffx_rd32(hdr + 4);
    *nframes = ffx_rd32(hdr + 8);
    if (index) *index = is_v1(info) ? 0 : ffx_rd32(hdr + 12);
    return 0;
}

long ffx_decode_frame(const ffx_info *info, const uint8_t *frame, size_t len, int32_t *out, uint32_t max_frames) {
    uint32_t plen, nf;
    const int v1 = is_v1(info);
    const size_t hs = ffx_frame_header_size(info);
    if (len < hs || ffx_parse_frame_header(info, frame, &plen, &nf, NULL) < 0) return FFX_ERR_CORRUPT;
    if ((size_t)plen > len - hs || nf == 0 || nf > max_frames || nf > info->frame_len) return FFX_ERR_CORRUPT;
    if (frame_crc(v1, frame, frame + hs, plen) != frame_stored_crc(v1, frame)) return FFX_ERR_CORRUPT;
    ffx_frame_cfg c = to_cfg(info);
    long r = ffx_frame_decode(&c, frame + hs, plen, out, nf);
    return r < 0 ? FFX_ERR_CORRUPT : r;
}

/* ---- header ------------------------------------------------------------- */
size_t ffx_header_size(uint32_t head_len) { return FFX_HEADER_FIXED + (size_t)head_len; }

uint32_t ffx_default_frame_len(uint32_t sample_rate, int channels) {
    uint32_t fl = sample_rate <= 50000 ? (1u << 18) : sample_rate <= 100000 ? (1u << 19) : (1u << 20);
    /* bound the frame buffer to 2^21 samples */
    while (fl > 4096 && (uint64_t)fl * (uint64_t)channels > (1u << 21)) fl >>= 1;
    return fl;
}

void ffx_write_header(uint8_t *o, const ffx_info *info, const uint8_t *head, uint32_t head_len,
                      uint64_t seek_offset, uint64_t tail_offset, uint32_t tail_len) {
    memset(o, 0, FFX_HEADER_FIXED);
    ffx_wr32(o, FILE_MAGIC);
    ffx_wr16(o + 4, FFX_FORMAT_VERSION);
    ffx_wr16(o + 6, (info->md5_valid ? 1u : 0u) | ((uint32_t)(info->container & 15) << 8) |
                    (info->layout & FFX_LAYOUT_BIG_ENDIAN ? 1u << 12 : 0) | (info->layout & FFX_LAYOUT_SIGNED8 ? 1u << 13 : 0));
    o[8] = (uint8_t)info->sample_type;
    o[9] = (uint8_t)info->bits;
    ffx_wr16(o + 10, (uint32_t)info->channels);
    ffx_wr32(o + 12, info->sample_rate);
    ffx_wr64(o + 16, info->total_frames);
    ffx_wr32(o + 24, info->frame_len);
    ffx_wr32(o + 28, info->channel_mask);
    if (info->md5_valid) memcpy(o + 32, info->md5, 16);
    ffx_wr64(o + 48, seek_offset);
    ffx_wr64(o + 56, tail_offset);
    ffx_wr32(o + 64, tail_len);
    ffx_wr32(o + 68, head_len);
    if (info->level >= 0 && info->level < 255) o[72] = (uint8_t)(info->level + 1);
    o[73] = (uint8_t)(info->encoder_version >> 16);
    o[74] = (uint8_t)(info->encoder_version >> 8);
    o[75] = (uint8_t)info->encoder_version;
    ffx_wr32(o + 76, ffx_crc32(0, o, 76));
    if (head_len) memcpy(o + FFX_HEADER_FIXED, head, head_len);
}

size_t ffx_seek_table_size(uint32_t count) { return 12 + 8 * (size_t)count; }

void ffx_write_seek_table(uint8_t *o, const uint64_t *offsets, uint32_t count) {
    ffx_wr32(o, SEEK_MAGIC);
    ffx_wr32(o + 4, count);
    for (uint32_t i = 0; i < count; i++) ffx_wr64(o + 8 + 8 * (size_t)i, offsets[i]);
    ffx_wr32(o + 8 + 8 * (size_t)count, ffx_crc32(0, o + 8, 8 * (size_t)count));
}

/* ---- encoder (single-threaded streaming API) ----------------------------- */
struct ffx_encoder {
    ffx_out out;
    ffx_info info;
    int level, error;
    uint8_t *head; uint32_t head_len; int synth_head;
    uint64_t pos;                   /* bytes written */
    int32_t *pcm; uint32_t fill;    /* pending samples (< frame_len frames) */
    uint8_t *frame; size_t frame_cap;
    uint8_t *raw;                   /* WAV bytes for MD5 */
    uint64_t *offs; size_t noffs, coffs;
    ffx_md5 md5;
};

static int out_write(ffx_encoder *e, const void *p, size_t n) {
    if (e->error) return e->error;
    if (n && e->out.write(e->out.ctx, p, n) != n) return e->error = FFX_ERR_IO;
    e->pos += n;
    return 0;
}

/* canonical WAV header for streams without an original one */
size_t ffx_wav_header(uint8_t *h, const ffx_info *i, uint64_t data_bytes) {
    int ext = i->channels > 2 || i->channel_mask || (i->sample_type == FFX_TYPE_INT && i->bits > 16);
    uint32_t fmt_len = ext ? 40 : 16, align = (uint32_t)i->channels * (uint32_t)i->bits / 8;
    uint32_t len = 12 + 8 + fmt_len + 8;
    uint32_t data32 = data_bytes > 0xFFFFFFF0u ? 0xFFFFFFFFu : (uint32_t)data_bytes;
    uint64_t riff = (uint64_t)len - 8 + data_bytes + (data_bytes & 1);
    uint16_t tag = i->sample_type == FFX_TYPE_FLOAT ? 3 : 1;
    memcpy(h, "RIFF", 4); ffx_wr32(h + 4, riff > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)riff); memcpy(h + 8, "WAVE", 4);
    memcpy(h + 12, "fmt ", 4); ffx_wr32(h + 16, fmt_len);
    ffx_wr16(h + 20, ext ? 0xFFFE : tag); ffx_wr16(h + 22, (uint32_t)i->channels);
    ffx_wr32(h + 24, i->sample_rate); ffx_wr32(h + 28, i->sample_rate * align);
    ffx_wr16(h + 32, align); ffx_wr16(h + 34, (uint32_t)i->bits);
    uint8_t *p = h + 36;
    if (ext) {
        static const uint8_t guid_tail[14] = { 0x00, 0x00, 0x00, 0x00, 0x10, 0x00, 0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71 };
        ffx_wr16(p, 22); ffx_wr16(p + 2, (uint32_t)i->bits); ffx_wr32(p + 4, i->channel_mask);
        ffx_wr16(p + 8, tag); memcpy(p + 10, guid_tail, 14);
        p += 24;
    }
    memcpy(p, "data", 4); ffx_wr32(p + 4, data32);
    return len;
}

ffx_encoder *ffx_encoder_open(const ffx_out *out, const ffx_info *info, int level,
                              const uint8_t *head, uint32_t head_len, int *error) {
    int err = FFX_ERR_PARAM;
    ffx_encoder *e = NULL;
    if (!out || !out->write || !out->seek || !info) goto fail;
    ffx_info i = *info;
    if (!i.frame_len) i.frame_len = ffx_default_frame_len(i.sample_rate, i.channels);
    i.total_frames = UINT64_MAX; i.md5_valid = 0;
    i.level = level < 0 ? 0 : level > FFX_LEVEL_INSANE ? FFX_LEVEL_INSANE : level;
    i.encoder_version = FFX_VERSION_NUM;
    i.format_version = FFX_FORMAT_VERSION;
    if (!info_valid(&i) || head_len > MAX_WRAP) goto fail;
    if (!head && i.container != FFX_CONTAINER_WAV && i.container != FFX_CONTAINER_RAW) goto fail;
    if (i.container == FFX_CONTAINER_WAV) i.layout = 0;
    err = FFX_ERR_MEMORY;
    if (!(e = (ffx_encoder *)calloc(1, sizeof *e))) goto fail;
    e->out = *out; e->info = i; e->level = i.level;
    e->synth_head = head == NULL && i.container == FFX_CONTAINER_WAV;
    e->head_len = head ? head_len : e->synth_head ? 68 : 0;
    e->head = (uint8_t *)malloc(e->head_len ? e->head_len : 1);
    e->pcm = (int32_t *)malloc(sizeof(int32_t) * (size_t)i.frame_len * i.channels);
    e->frame_cap = ffx_frame_max_bytes(&i, i.frame_len);
    e->frame = (uint8_t *)malloc(e->frame_cap);
    e->raw = (uint8_t *)malloc((size_t)i.frame_len * i.channels * ffx_bytes_per_sample(&i));
    if (!e->head || !e->pcm || !e->frame || !e->raw) goto fail;
    if (head) memcpy(e->head, head, head_len);
    else if (e->synth_head) e->head_len = (uint32_t)ffx_wav_header(e->head, &i, 0);
    ffx_md5_init(&e->md5);
    size_t hs = ffx_header_size(e->head_len);
    uint8_t *h = (uint8_t *)malloc(hs);
    if (!h) goto fail;
    ffx_write_header(h, &e->info, e->head, e->head_len, 0, 0, 0);
    err = out_write(e, h, hs);
    free(h);
    if (err) goto fail;
    if (error) *error = FFX_OK;
    return e;
fail:
    ffx_encoder_abort(e);
    if (error) *error = err;
    return NULL;
}

static int flush_frame(ffx_encoder *e) {
    if (!e->fill) return 0;
    size_t n = ffx_encode_frame(&e->info, e->level, e->pcm, e->fill, (uint32_t)e->noffs, e->frame, e->frame_cap);
    if (!n) return e->error = FFX_ERR_PARAM;   /* out-of-range integer samples */
    size_t ns = (size_t)e->fill * e->info.channels;
    ffx_pack(&e->info, e->pcm, e->raw, ns);
    ffx_md5_update(&e->md5, e->raw, ns * ffx_bytes_per_sample(&e->info));
    if (e->noffs == e->coffs) {
        size_t c = e->coffs ? e->coffs * 2 : 256;
        uint64_t *q = (uint64_t *)realloc(e->offs, c * sizeof(uint64_t));
        if (!q) return e->error = FFX_ERR_MEMORY;
        e->offs = q; e->coffs = c;
    }
    e->offs[e->noffs++] = e->pos;
    e->info.total_frames = (e->info.total_frames == UINT64_MAX ? 0 : e->info.total_frames) + e->fill;
    e->fill = 0;
    return out_write(e, e->frame, n);
}

int ffx_encoder_write(ffx_encoder *e, const int32_t *samples, uint32_t nframes) {
    const int C = e->info.channels;
    while (nframes && !e->error) {
        uint32_t k = e->info.frame_len - e->fill;
        if (k > nframes) k = nframes;
        memcpy(e->pcm + (size_t)e->fill * C, samples, sizeof(int32_t) * (size_t)k * C);
        e->fill += k; samples += (size_t)k * C; nframes -= k;
        if (e->fill == e->info.frame_len) flush_frame(e);
    }
    return e->error;
}

int ffx_encoder_finish(ffx_encoder *e, const uint8_t *tail, uint32_t tail_len, const ffx_tags *tags) {
    int r = FFX_ERR_PARAM;
    if (!e) return r;
    if (tail_len > MAX_WRAP) { ffx_encoder_abort(e); return r; }
    flush_frame(e);
    if (e->info.total_frames == UINT64_MAX) e->info.total_frames = 0;
    uint64_t seek_off = e->pos;
    size_t stsz = ffx_seek_table_size((uint32_t)e->noffs);
    uint8_t *st = (uint8_t *)malloc(stsz);
    if (!st) e->error = FFX_ERR_MEMORY;
    else { ffx_write_seek_table(st, e->offs, (uint32_t)e->noffs); out_write(e, st, stsz); free(st); }
    uint64_t tail_off = e->pos;
    uint8_t pad = 0;
    uint64_t data_bytes = e->info.total_frames * (uint64_t)e->info.channels * ffx_bytes_per_sample(&e->info);
    if (e->synth_head && (data_bytes & 1)) { tail = &pad; tail_len = 1; }   /* RIFF word alignment */
    if (tail_len) out_write(e, tail, tail_len);
    size_t tn = 0;
    uint8_t *tb = tags ? ffx_tags_serialize(tags, &tn) : NULL;
    if (tn) out_write(e, tb, tn);
    free(tb);
    e->info.md5_valid = 1;
    ffx_md5_final(&e->md5, e->info.md5);
    if (e->synth_head) ffx_wav_header(e->head, &e->info, data_bytes);
    size_t hs = ffx_header_size(e->head_len);
    uint8_t *h = (uint8_t *)malloc(hs);
    if (!h) e->error = FFX_ERR_MEMORY;
    else if (!e->error) {
        ffx_write_header(h, &e->info, e->head, e->head_len, seek_off, tail_off, tail_len);
        if (e->out.seek(e->out.ctx, 0) || e->out.write(e->out.ctx, h, hs) != hs) e->error = FFX_ERR_IO;
    }
    free(h);
    r = e->error;
    ffx_encoder_abort(e);
    return r;
}

void ffx_encoder_abort(ffx_encoder *e) {
    if (!e) return;
    free(e->head); free(e->pcm); free(e->frame); free(e->raw); free(e->offs);
    free(e);
}

/* ---- decoder ------------------------------------------------------------ */
/* Damage handling: frame k of a finished stream always holds samples
 * [k*frame_len, min((k+1)*frame_len, total)), so a frame that cannot be read or
 * fails its CRC is replaced by silence of exactly that length. Frame positions
 * come from the CRC-protected seek table when it is available (exact), otherwise
 * frames are read sequentially; after a damaged header the reader scans for the
 * next frame whose payload CRC matches and estimates how many frames were lost. */
struct ffx_decoder {
    ffx_io io;
    ffx_info info;
    uint8_t *head; uint32_t head_len;
    uint64_t seek_offset, tail_offset; uint32_t tail_len;
    uint64_t data_start;
    uint64_t *seek; uint32_t nseek;
    int seek_damaged;             /* seek table present but unusable */
    uint64_t file_pos;            /* logical stream position (after pending bytes) */
    uint8_t *pend; size_t pend_len, pend_pos;   /* bytes pushed back by resync */
    uint8_t *buf; size_t buf_cap; /* compressed frame */
    int32_t *pcm;                 /* decoded frame */
    uint32_t pcm_frames, pcm_pos;
    uint64_t nframes;             /* codec frames in the stream, UINT64_MAX if unknown */
    uint64_t frame_index;         /* index of the next frame to load */
    uint64_t skip_until;          /* frames below this index were lost in a resync */
    uint64_t pos;                 /* sample frame position of next output */
    uint64_t dmg_frames, dmg_samples, repaired;
    int eof, crc_check, conceal;
    int v1;                       /* format 1 stream (no frame index) */
    size_t hs;                    /* frame header size */
};

static void drop_pending(ffx_decoder *d) { free(d->pend); d->pend = NULL; d->pend_len = d->pend_pos = 0; }

/* read up to n bytes (pending bytes first); returns bytes, 0 at EOF, (size_t)-1 on error */
static size_t io_read_some(ffx_decoder *d, uint8_t *p, size_t n) {
    if (d->pend_pos < d->pend_len) {
        size_t k = d->pend_len - d->pend_pos;
        if (k > n) k = n;
        memcpy(p, d->pend + d->pend_pos, k);
        d->pend_pos += k;
        if (d->pend_pos == d->pend_len) drop_pending(d);
        d->file_pos += k;
        return k;
    }
    size_t r = d->io.read(d->io.ctx, p, n);
    if (r == (size_t)-1) return r;
    if (r > n) r = n;
    d->file_pos += r;
    return r;
}

static int io_read_full(ffx_decoder *d, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        size_t r = io_read_some(d, p + got, n - got);
        if (r == (size_t)-1) return FFX_ERR_IO;
        if (r == 0) break;
        got += r;
    }
    return got == n ? 0 : 1; /* 1 = short read (EOF) */
}

static int io_seek(ffx_decoder *d, uint64_t pos) {
    if (!d->io.seek) return FFX_ERR_IO;
    drop_pending(d);
    if (d->io.seek(d->io.ctx, pos)) return FFX_ERR_IO;
    d->file_pos = pos;
    return 0;
}

/* consume n bytes without a seek (non-seekable streams) */
static int io_skip(ffx_decoder *d, uint64_t n) {
    uint8_t tmp[4096];
    while (n) {
        size_t k = n < sizeof tmp ? (size_t)n : sizeof tmp;
        int r = io_read_full(d, tmp, k);
        if (r) return r < 0 ? r : FFX_ERR_IO;
        n -= k;
    }
    return 0;
}

void ffx_decoder_close(ffx_decoder *d) {
    if (!d) return;
    free(d->head); free(d->seek); free(d->buf); free(d->pcm); free(d->pend);
    free(d);
}

ffx_decoder *ffx_decoder_open(const ffx_io *io, int *error) {
    int err = FFX_ERR_MEMORY;
    ffx_decoder *d = (ffx_decoder *)calloc(1, sizeof(*d));
    if (!d) goto fail;
    d->io = *io;
    d->crc_check = 1;
    uint8_t h[FFX_HEADER_FIXED];
    if (io_read_full(d, h, sizeof h)) { err = FFX_ERR_FORMAT; goto fail; }
    uint32_t ver = ffx_rd16(h + 4);
    if (ffx_rd32(h) != FILE_MAGIC || ver < 1 || ver > FFX_FORMAT_VERSION) { err = FFX_ERR_FORMAT; goto fail; }
    if (ffx_crc32(0, h, 76) != ffx_rd32(h + 76)) { err = FFX_ERR_CORRUPT; goto fail; }
    ffx_info *i = &d->info;
    uint32_t flags = ffx_rd16(h + 6);
    i->format_version = (int)ver;
    i->md5_valid = flags & 1;
    if (ver >= 2) {
        i->container = (int)((flags >> 8) & 15);
        i->layout = (flags & (1u << 12) ? FFX_LAYOUT_BIG_ENDIAN : 0) | (flags & (1u << 13) ? FFX_LAYOUT_SIGNED8 : 0);
    }
    d->v1 = ver == 1;
    d->hs = d->v1 ? FFX_FRAME_HEADER_SIZE_V1 : FFX_FRAME_HEADER_SIZE;
    i->sample_type = h[8];
    i->bits = h[9];
    i->channels = (int)ffx_rd16(h + 10);
    i->sample_rate = ffx_rd32(h + 12);
    i->total_frames = ffx_rd64(h + 16);
    i->frame_len = ffx_rd32(h + 24);
    i->channel_mask = ffx_rd32(h + 28);
    memcpy(i->md5, h + 32, 16);
    i->level = (int)h[72] - 1;
    i->encoder_version = ((uint32_t)h[73] << 16) | ((uint32_t)h[74] << 8) | h[75];
    d->seek_offset = ffx_rd64(h + 48);
    d->tail_offset = ffx_rd64(h + 56);
    d->tail_len = ffx_rd32(h + 64);
    d->head_len = ffx_rd32(h + 68);
    if (!info_valid(i) || d->head_len > MAX_WRAP || d->tail_len > MAX_WRAP) { err = FFX_ERR_FORMAT; goto fail; }
    d->nframes = i->total_frames == UINT64_MAX ? UINT64_MAX : (i->total_frames + i->frame_len - 1) / i->frame_len;
    if (d->head_len) {
        d->head = (uint8_t *)malloc(d->head_len);
        if (!d->head) goto fail;
        if (io_read_full(d, d->head, d->head_len)) { err = FFX_ERR_FORMAT; goto fail; }
    }
    d->data_start = FFX_HEADER_FIXED + (uint64_t)d->head_len;
    if (d->seek_offset && d->seek_offset < d->data_start) d->seek_offset = 0;
    d->buf_cap = ffx_frame_max_bytes(i, i->frame_len);
    d->buf = (uint8_t *)malloc(d->buf_cap);
    d->pcm = (int32_t *)malloc(sizeof(int32_t) * (size_t)i->frame_len * i->channels);
    if (!d->buf || !d->pcm) goto fail;

    /* seek table */
    if (d->seek_offset && io->seek) {
        uint8_t sh[8];
        d->seek_damaged = 1;
        if (io_seek(d, d->seek_offset) == 0 && io_read_full(d, sh, 8) == 0 && ffx_rd32(sh) == SEEK_MAGIC) {
            uint32_t cnt = ffx_rd32(sh + 4);
            if (cnt == d->nframes && cnt < (1u << 26)) {
                uint8_t *raw = (uint8_t *)malloc(8 * (size_t)cnt + 4);
                d->seek = (uint64_t *)malloc(sizeof(uint64_t) * (cnt ? cnt : 1));
                if (raw && d->seek && io_read_full(d, raw, 8 * (size_t)cnt + 4) == 0 &&
                    ffx_crc32(0, raw, 8 * (size_t)cnt) == ffx_rd32(raw + 8 * (size_t)cnt)) {
                    int ok = 1;
                    for (uint32_t k = 0; k < cnt; k++) {
                        d->seek[k] = ffx_rd64(raw + 8 * (size_t)k);
                        uint64_t lo = k ? d->seek[k - 1] + d->hs : d->data_start;
                        if (d->seek[k] < lo || d->seek[k] + d->hs > d->seek_offset) ok = 0;
                    }
                    if (ok) { d->nseek = cnt; d->seek_damaged = 0; }
                }
                if (!d->nseek) { free(d->seek); d->seek = NULL; }
                free(raw);
            }
        }
        if (io_seek(d, d->data_start)) { err = FFX_ERR_IO; goto fail; }
    }
    if (error) *error = FFX_OK;
    return d;
fail:
    ffx_decoder_close(d);
    if (error) *error = err;
    return NULL;
}

const ffx_info *ffx_decoder_info(const ffx_decoder *d) { return &d->info; }
uint64_t ffx_decoder_tell(const ffx_decoder *d) { return d->pos; }
void ffx_decoder_set_crc_check(ffx_decoder *d, int enable) { d->crc_check = enable; }
void ffx_decoder_set_conceal(ffx_decoder *d, int enable) { d->conceal = enable; }
void ffx_decoder_damage(const ffx_decoder *d, uint64_t *frames, uint64_t *samples) {
    if (frames) *frames = d->dmg_frames;
    if (samples) *samples = d->dmg_samples;
}
int ffx_decoder_seek_table_damaged(const ffx_decoder *d) { return d->seek_damaged; }
uint64_t ffx_decoder_repaired_headers(const ffx_decoder *d) { return d->repaired; }

const uint8_t *ffx_decoder_head(const ffx_decoder *d, uint32_t *len) { *len = d->head_len; return d->head; }

uint64_t ffx_decoder_stream_end(const ffx_decoder *d) {
    uint64_t e = d->data_start;
    if (d->seek_offset) { uint64_t s = d->seek_offset + ffx_seek_table_size(d->nseek ? d->nseek : 0); if (s > e) e = s; }
    if (d->tail_len) { uint64_t t = d->tail_offset + d->tail_len; if (t > e) e = t; }
    return e;
}

double ffx_decoder_bitrate(const ffx_decoder *d) {
    if (!d->info.total_frames || !d->seek_offset) return 0;
    double secs = (double)d->info.total_frames / d->info.sample_rate;
    return (double)(d->seek_offset - d->data_start) * 8.0 / secs;
}

void ffx_decoder_tail_info(const ffx_decoder *d, uint64_t *offset, uint32_t *len) { *offset = d->tail_offset; *len = d->tail_len; }

int ffx_decoder_read_tail(ffx_decoder *d, uint8_t **tail, uint32_t *len) {
    *tail = NULL; *len = 0;
    if (!d->tail_len) return 0;
    uint8_t *t = (uint8_t *)malloc(d->tail_len);
    if (!t) return FFX_ERR_MEMORY;
    if (d->io.seek) {
        uint64_t save = d->file_pos;
        if (io_seek(d, d->tail_offset) || io_read_full(d, t, d->tail_len) || io_seek(d, save)) { free(t); return FFX_ERR_IO; }
    } else {
        /* stream: the tail follows the frames and the seek table */
        if (d->tail_offset < d->file_pos || io_skip(d, d->tail_offset - d->file_pos) || io_read_full(d, t, d->tail_len)) { free(t); return FFX_ERR_IO; }
    }
    *tail = t; *len = d->tail_len;
    return 0;
}

/* expected sample frames of frame k (0 if the stream length is unknown) */
static uint32_t expected_len(const ffx_decoder *d, uint64_t k) {
    if (d->nframes == UINT64_MAX) return 0;
    uint64_t first = k * d->info.frame_len;
    uint64_t left = d->info.total_frames - first;
    return left < d->info.frame_len ? (uint32_t)left : d->info.frame_len;
}

static int plausible_nf(const ffx_decoder *d, uint32_t nf) {
    if (nf == 0 || nf > d->info.frame_len) return 0;
    if (d->nframes == UINT64_MAX) return 1;
    return nf == d->info.frame_len || nf == expected_len(d, d->nframes - 1);
}

/* Scan forward for the next intact frame (magic, plausible header, CRC; format 2
 * also an index >= min_index). `pre` holds bytes already consumed that may
 * contain its start. On success the frame and everything after it are pushed
 * back so the next read returns them. */
static int resync(ffx_decoder *d, const uint8_t *pre, size_t pre_n, uint64_t min_index,
                  uint64_t *found, uint32_t *found_nf, uint64_t *found_index) {
    const size_t hs = d->hs;
    size_t cap = d->buf_cap + 65536;
    uint8_t *sb = (uint8_t *)malloc(cap);
    if (!sb) return FFX_ERR_MEMORY;
    memcpy(sb, pre, pre_n);
    size_t n = pre_n, p = 0;
    uint64_t base = d->file_pos - pre_n;
    uint64_t limit = d->seek_offset ? d->seek_offset : UINT64_MAX;
    int eof = 0, rc = 1;
    for (;;) {
        int need_more = 0;
        while (p + 4 <= n) {
            if (base + p >= limit) goto done;
            if (ffx_rd32(sb + p) == FRAME_MAGIC) {
                if (p + hs > n) { need_more = 1; break; }
                uint32_t plen = ffx_rd32(sb + p + 4), nf = ffx_rd32(sb + p + 8);
                uint64_t idx = d->v1 ? 0 : ffx_rd32(sb + p + 12);
                int idx_ok = d->v1 || (idx >= min_index && (d->nframes == UINT64_MAX || idx < d->nframes));
                if ((size_t)plen + hs <= d->buf_cap && plausible_nf(d, nf) && idx_ok &&
                    base + p + hs + plen <= limit) {
                    if (p + hs + plen > n) { need_more = 1; break; }
                    if (frame_crc(d->v1, sb + p, sb + p + hs, plen) == frame_stored_crc(d->v1, sb + p)) {
                        /* push back sb[p..n) in front of any still pending bytes */
                        size_t rest = d->pend_len - d->pend_pos, k = n - p;
                        uint8_t *np = (uint8_t *)malloc(k + rest);
                        if (!np) { rc = FFX_ERR_MEMORY; goto done; }
                        memcpy(np, sb + p, k);
                        if (rest) memcpy(np + k, d->pend + d->pend_pos, rest);
                        free(d->pend);
                        d->pend = np; d->pend_len = k + rest; d->pend_pos = 0;
                        d->file_pos = base + p;
                        *found = base + p; *found_nf = nf; *found_index = idx;
                        rc = 0;
                        goto done;
                    }
                }
            }
            p++;
        }
        if (need_more && eof) { p++; continue; }
        if (!need_more && eof) goto done;
        /* drop scanned bytes and read more */
        if (p) { memmove(sb, sb + p, n - p); base += p; n -= p; p = 0; }
        size_t r = io_read_some(d, sb + n, cap - n);
        if (r == (size_t)-1) { rc = FFX_ERR_IO; goto done; }
        if (r == 0) eof = 1;
        n += r;
    }
done:
    free(sb);
    return rc;
}

static int resync_after(ffx_decoder *d, uint64_t k, uint64_t at_bad, const uint8_t *pre, size_t pre_n);

/* Fetch the raw bytes of the next frame into `out` (header normalised).
 * Returns 1 with *len > 0 for a readable frame, 1 with *len == 0 for a lost
 * frame, 0 at the end of the stream, <0 on I/O error. *nf is the frame length. */
static int next_frame(ffx_decoder *d, uint8_t *out, size_t *len, uint32_t *nf) {
    const size_t hs = d->hs;
    uint64_t k = d->frame_index;
    *len = 0;
    if (d->eof || (d->nframes != UINT64_MAX && k >= d->nframes)) return 0;
    uint32_t expect = expected_len(d, k);
    *nf = expect;
    if (k < d->skip_until) { d->frame_index++; return 1; }
    if (d->seek && k < d->nseek) {
        uint64_t off = d->seek[k], end = k + 1 < d->nseek ? d->seek[k + 1] : d->seek_offset;
        d->frame_index++;
        if (end - off > d->buf_cap) return 1;
        if (d->file_pos != off && io_seek(d, off)) return 1;
        int r = io_read_full(d, out, (size_t)(end - off));
        if (r < 0) return r;
        if (r > 0) return 1;
        /* rebuild the header from what the seek table implies (the format 2
         * CRC covers these fields, so a wrong guess still fails the check) */
        uint32_t plen = (uint32_t)(end - off - hs);
        if (ffx_rd32(out) != FRAME_MAGIC || ffx_rd32(out + 4) != plen || ffx_rd32(out + 8) != expect ||
            (!d->v1 && ffx_rd32(out + 12) != (uint32_t)k))
            d->repaired++;
        ffx_wr32(out, FRAME_MAGIC);
        ffx_wr32(out + 4, plen);
        ffx_wr32(out + 8, expect);
        if (!d->v1) ffx_wr32(out + 12, (uint32_t)k);
        *len = (size_t)(end - off);
        return 1;
    }
    uint8_t h[FFX_FRAME_HEADER_SIZE];
    int r = io_read_full(d, h, hs);
    if (r < 0) return r;
    if (r > 0) {                                   /* truncated stream */
        if (!expect) { d->eof = 1; return 0; }
        d->frame_index++;
        return 1;
    }
    uint32_t plen = ffx_rd32(h + 4), hnf = ffx_rd32(h + 8);
    if (ffx_rd32(h) == FRAME_MAGIC && (size_t)plen + hs <= d->buf_cap &&
        (expect ? hnf == expect : (hnf >= 1 && hnf <= d->info.frame_len)) &&
        (d->v1 || ffx_rd32(h + 12) == (uint32_t)k)) {
        memcpy(out, h, hs);
        r = io_read_full(d, out + hs, plen);
        if (r < 0) return r;
        d->frame_index++;
        if (!expect) *nf = hnf;
        if (r > 0) return 1;                                         /* truncated: lost */
        if (d->v1 || !expect || frame_crc(0, out, out + hs, plen) == frame_stored_crc(0, out)) {
            *len = (size_t)plen + hs;                                /* (format 1: CRC checked by the caller) */
            return 1;
        }
        /* format 2 CRC failure: the length field may be what is damaged, so
         * look for the next frame inside the bytes just consumed as well */
        return resync_after(d, k, d->file_pos - hs - plen, out + 1, hs + plen - 1);
    }
    if (!expect) { d->eof = 1; return 0; }          /* unfinished stream: stop here */
    /* damaged header: frame k is lost; find the next intact frame. Format 2
     * frames carry their index, so the scan can start at this very position:
     * an intact frame here with a later index means frames went missing */
    d->frame_index++;
    if (d->v1) return resync_after(d, k, d->file_pos - hs, h + 1, hs - 1);
    return resync_after(d, k, d->file_pos - hs, h, hs);
}

/* frame k (starting at byte at_bad) is lost: resync and decide which frames
 * the gap covers */
static int resync_after(ffx_decoder *d, uint64_t k, uint64_t at_bad, const uint8_t *pre, size_t pre_n) {
    uint64_t at, fidx; uint32_t fnf;
    int r = resync(d, pre, pre_n, k + 1, &at, &fnf, &fidx);
    if (r < 0) return r;
    if (r > 0) { d->skip_until = d->nframes; return 1; }
    uint64_t idx, hk = at_bad;
    if (!d->v1) idx = fidx;                         /* exact */
    else if (fnf != d->info.frame_len) idx = d->nframes - 1;
    else if (d->seek_offset > hk) {
        /* estimate: assume frames k.. share the remaining bytes evenly, the
         * last one in proportion to its length */
        double units = (double)(d->nframes - k - 1) + (double)expected_len(d, d->nframes - 1) / d->info.frame_len;
        double avg = (double)(d->seek_offset - hk) / units;
        idx = k + (uint64_t)((double)(at - hk) / avg + 0.5);
    } else idx = k + 1;
    if (idx < k + 1) idx = k + 1;
    if (idx > d->nframes - 1) idx = d->nframes - 1;
    d->skip_until = idx;
    return 1;
}

int ffx_decoder_read_frame(ffx_decoder *d, uint8_t *buf, size_t cap, size_t *len, uint64_t *first_sample, uint32_t *nframes) {
    if (cap < d->buf_cap) return FFX_ERR_PARAM;
    uint64_t k = d->frame_index;
    int r = next_frame(d, buf, len, nframes);
    if (r <= 0) return r;
    *first_sample = k * d->info.frame_len;
    if (!*len) { d->dmg_frames++; d->dmg_samples += *nframes; }
    return 1;
}

/* load the next frame into pcm; returns 0, 1 at end, <0 on error */
static int load_frame(ffx_decoder *d) {
    size_t len; uint32_t nf = 0;
    int r = next_frame(d, d->buf, &len, &nf);
    if (r < 0) return r;
    if (r == 0) { d->eof = 1; return 1; }
    int ok = 0;
    if (len) {
        const uint8_t *p = d->buf + d->hs;
        size_t plen = len - d->hs;
        if (!d->crc_check || frame_crc(d->v1, d->buf, p, plen) == frame_stored_crc(d->v1, d->buf)) {
            ffx_frame_cfg c = to_cfg(&d->info);
            ok = ffx_frame_decode(&c, p, plen, d->pcm, nf) == (long)nf;
        }
    }
    if (!ok) {
        if (!d->conceal || !nf) return FFX_ERR_CORRUPT;
        memset(d->pcm, 0, sizeof(int32_t) * (size_t)nf * d->info.channels);
        d->dmg_frames++; d->dmg_samples += nf;
    }
    d->pcm_frames = nf;
    d->pcm_pos = 0;
    return 0;
}

long ffx_decoder_read(ffx_decoder *d, int32_t *out, uint32_t max_frames) {
    const int C = d->info.channels;
    uint32_t done = 0;
    while (done < max_frames) {
        if (d->pcm_pos >= d->pcm_frames) {
            if (d->eof) break;
            if (d->info.total_frames != UINT64_MAX && d->pos >= d->info.total_frames) { d->eof = 1; break; }
            int r = load_frame(d);
            if (r < 0) return r;
            if (r > 0) break;
        }
        uint32_t n = d->pcm_frames - d->pcm_pos;
        if (n > max_frames - done) n = max_frames - done;
        if (d->info.total_frames != UINT64_MAX && d->pos + n > d->info.total_frames) n = (uint32_t)(d->info.total_frames - d->pos);
        if (!n) { d->eof = 1; break; }
        memcpy(out + (size_t)done * C, d->pcm + (size_t)d->pcm_pos * C, sizeof(int32_t) * (size_t)n * C);
        d->pcm_pos += n; done += n; d->pos += n;
    }
    return (long)done;
}

/* Position the stream at codec frame idx. The caller may have moved a shared
 * stream (foobar2000 reads the trailing tags through the same file object), so
 * this always seeks for real. */
static int position_frame(ffx_decoder *d, uint64_t idx) {
    if (!d->io.seek) return FFX_ERR_IO;
    d->skip_until = 0;
    if (d->seek && idx < d->nseek) {
        if (io_seek(d, d->seek[idx])) return FFX_ERR_IO;
    } else {
        /* no usable seek table: walk frame headers */
        uint64_t off = d->data_start;
        if (io_seek(d, off)) return FFX_ERR_IO;
        for (uint64_t k = 0; k < idx; k++) {
            uint8_t h[FFX_FRAME_HEADER_SIZE];
            if (io_read_full(d, h, d->hs) || ffx_rd32(h) != FRAME_MAGIC) return FFX_ERR_CORRUPT;
            off += d->hs + ffx_rd32(h + 4);
            if (io_seek(d, off)) return FFX_ERR_IO;
        }
    }
    d->frame_index = idx;
    d->eof = 0;
    d->pcm_frames = d->pcm_pos = 0;
    return 0;
}

int ffx_decoder_seek_frame(ffx_decoder *d, uint64_t index) {
    if (d->nframes != UINT64_MAX && index > d->nframes) index = d->nframes;
    int r = position_frame(d, index);
    if (!r) d->pos = index * d->info.frame_len;
    return r;
}

int ffx_decoder_seek(ffx_decoder *d, uint64_t frame) {
    const ffx_info *i = &d->info;
    if (!d->io.seek) return FFX_ERR_IO;
    if (i->total_frames != UINT64_MAX && frame >= i->total_frames) {
        d->pos = i->total_frames; d->pcm_frames = d->pcm_pos = 0; d->eof = 1;
        return 0;
    }
    uint64_t idx = frame / i->frame_len;
    int r = position_frame(d, idx);
    if (r) return r;
    r = load_frame(d);
    if (r < 0) return r;
    if (r > 0) { d->pos = frame; return 0; }
    uint64_t within = frame - idx * i->frame_len;
    if (within > d->pcm_frames) within = d->pcm_frames;
    d->pcm_pos = (uint32_t)within;
    d->pos = frame;
    return 0;
}
