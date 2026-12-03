/* FloatFlux - stream container and decoder.
 *
 * File layout (little endian):
 *   header   80 bytes fixed + head wrapper (original file bytes before the PCM data)
 *   frames   repeated: "FXFR" u32 payload_len, u32 nframes, u32 crc32(payload), payload
 *   seek     "FXSK" u32 count, u64 offset[count], u32 crc32(offsets)
 *   tail     original file bytes after the PCM data
 *   [tags]   optional APEv2 tag appended by taggers
 *
 * Fixed header:
 *    0 "FFLX"   4 u16 version   6 u16 flags (1 = md5 valid)
 *    8 u8 sample_type  9 u8 bits  10 u16 channels  12 u32 sample_rate
 *   16 u64 total_frames  24 u32 frame_len  28 u32 channel_mask  32 md5[16]
 *   48 u64 seek_offset  56 u64 tail_offset  64 u32 tail_len  68 u32 head_len
 *   72 u32 reserved  76 u32 crc32(bytes 0..75)                             */
#include "ffx.h"
#include "ffx_internal.h"
#include <stdlib.h>
#include <string.h>

#define FRAME_MAGIC 0x52465846u  /* "FXFR" */
#define SEEK_MAGIC  0x4B535846u  /* "FXSK" */
#define FILE_MAGIC  0x584C4646u  /* "FFLX" */
#define MAX_FRAME_LEN (1u << 22)
#define MAX_WRAP (64u << 20)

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
    switch (info->bits) {
    case 8:  for (size_t i = 0; i < n; i++) d[i] = (int32_t)s[i] - 128; break;
    case 16: for (size_t i = 0; i < n; i++, s += 2) d[i] = (int16_t)(uint16_t)(s[0] | (s[1] << 8)); break;
    case 24: for (size_t i = 0; i < n; i++, s += 3) d[i] = (int32_t)(((uint32_t)s[0] << 8) | ((uint32_t)s[1] << 16) | ((uint32_t)s[2] << 24)) >> 8; break;
    default: for (size_t i = 0; i < n; i++, s += 4) d[i] = (int32_t)ffx_rd32(s); break;
    }
}

void ffx_pack(const ffx_info *info, const int32_t *s, uint8_t *d, size_t n) {
    switch (info->bits) {
    case 8:  for (size_t i = 0; i < n; i++) d[i] = (uint8_t)(s[i] + 128); break;
    case 16: for (size_t i = 0; i < n; i++, d += 2) ffx_wr16(d, (uint32_t)s[i]); break;
    case 24: for (size_t i = 0; i < n; i++, d += 3) { uint32_t v = (uint32_t)s[i]; d[0] = (uint8_t)v; d[1] = (uint8_t)(v >> 8); d[2] = (uint8_t)(v >> 16); } break;
    default: for (size_t i = 0; i < n; i++, d += 4) ffx_wr32(d, (uint32_t)s[i]); break;
    }
}

/* ---- frames ------------------------------------------------------------- */
size_t ffx_frame_max_bytes(const ffx_info *info, uint32_t nframes) {
    ffx_frame_cfg c = to_cfg(info);
    return FFX_FRAME_HEADER_SIZE + ffx_frame_bound(&c, nframes);
}

size_t ffx_encode_frame(const ffx_info *info, int level, const int32_t *samples, uint32_t nframes,
                        uint8_t *out, size_t cap) {
    if (!info_valid(info) || nframes == 0 || nframes > info->frame_len) return 0;
    if (info->sample_type == FFX_TYPE_INT && info->bits < 32) {
        /* reject out-of-range samples: the decoder validates the range */
        int64_t lim = (int64_t)1 << (info->bits - 1);
        size_t n = (size_t)nframes * info->channels;
        for (size_t i = 0; i < n; i++) if (samples[i] >= lim || samples[i] < -lim) return 0;
    }
    ffx_frame_cfg c = to_cfg(info);
    if (cap < FFX_FRAME_HEADER_SIZE) return 0;
    size_t len = ffx_frame_encode(&c, level, samples, nframes, out + FFX_FRAME_HEADER_SIZE, cap - FFX_FRAME_HEADER_SIZE);
    if (!len) return 0;
    ffx_wr32(out, FRAME_MAGIC);
    ffx_wr32(out + 4, (uint32_t)len);
    ffx_wr32(out + 8, nframes);
    ffx_wr32(out + 12, ffx_crc32(0, out + FFX_FRAME_HEADER_SIZE, len));
    return len + FFX_FRAME_HEADER_SIZE;
}

int ffx_parse_frame_header(const uint8_t hdr[16], uint32_t *payload_len, uint32_t *nframes) {
    if (ffx_rd32(hdr) != FRAME_MAGIC) return -1;
    *payload_len = ffx_rd32(hdr + 4);
    *nframes = ffx_rd32(hdr + 8);
    return 0;
}

long ffx_decode_frame(const ffx_info *info, const uint8_t *frame, size_t len, int32_t *out, uint32_t max_frames) {
    uint32_t plen, nf;
    if (len < FFX_FRAME_HEADER_SIZE || ffx_parse_frame_header(frame, &plen, &nf) < 0) return FFX_ERR_CORRUPT;
    if ((size_t)plen > len - FFX_FRAME_HEADER_SIZE || nf == 0 || nf > max_frames || nf > info->frame_len) return FFX_ERR_CORRUPT;
    if (ffx_crc32(0, frame + FFX_FRAME_HEADER_SIZE, plen) != ffx_rd32(frame + 12)) return FFX_ERR_CORRUPT;
    ffx_frame_cfg c = to_cfg(info);
    long r = ffx_frame_decode(&c, frame + FFX_FRAME_HEADER_SIZE, plen, out, nf);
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
    ffx_wr16(o + 6, info->md5_valid ? 1 : 0);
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

/* ---- decoder ------------------------------------------------------------ */
struct ffx_decoder {
    ffx_io io;
    ffx_info info;
    uint8_t *head; uint32_t head_len;
    uint64_t seek_offset, tail_offset; uint32_t tail_len;
    uint64_t data_start;
    uint64_t *seek; uint32_t nseek;
    uint64_t file_pos;            /* current io position */
    uint8_t *buf; size_t buf_cap; /* compressed frame */
    int32_t *pcm;                 /* decoded frame */
    uint32_t pcm_frames, pcm_pos;
    uint64_t frame_index;         /* index of the frame held in pcm (or next to load) */
    uint64_t pos;                 /* sample frame position of next output */
    int eof, crc_check;
};

static int io_read_full(ffx_decoder *d, void *buf, size_t n) {
    uint8_t *p = (uint8_t *)buf;
    size_t got = 0;
    while (got < n) {
        size_t r = d->io.read(d->io.ctx, p + got, n - got);
        if (r == (size_t)-1) return FFX_ERR_IO;
        if (r == 0) break;
        got += r;
    }
    d->file_pos += got;
    return got == n ? 0 : 1; /* 1 = short read (EOF) */
}

static int io_seek(ffx_decoder *d, uint64_t pos) {
    if (!d->io.seek) return FFX_ERR_IO;
    if (d->io.seek(d->io.ctx, pos)) return FFX_ERR_IO;
    d->file_pos = pos;
    return 0;
}

void ffx_decoder_close(ffx_decoder *d) {
    if (!d) return;
    free(d->head); free(d->seek); free(d->buf); free(d->pcm);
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
    if (ffx_rd32(h) != FILE_MAGIC || ffx_rd16(h + 4) != FFX_FORMAT_VERSION) { err = FFX_ERR_FORMAT; goto fail; }
    if (ffx_crc32(0, h, 76) != ffx_rd32(h + 76)) { err = FFX_ERR_CORRUPT; goto fail; }
    ffx_info *i = &d->info;
    i->md5_valid = ffx_rd16(h + 6) & 1;
    i->sample_type = h[8];
    i->bits = h[9];
    i->channels = (int)ffx_rd16(h + 10);
    i->sample_rate = ffx_rd32(h + 12);
    i->total_frames = ffx_rd64(h + 16);
    i->frame_len = ffx_rd32(h + 24);
    i->channel_mask = ffx_rd32(h + 28);
    memcpy(i->md5, h + 32, 16);
    d->seek_offset = ffx_rd64(h + 48);
    d->tail_offset = ffx_rd64(h + 56);
    d->tail_len = ffx_rd32(h + 64);
    d->head_len = ffx_rd32(h + 68);
    if (!info_valid(i) || d->head_len > MAX_WRAP || d->tail_len > MAX_WRAP) { err = FFX_ERR_FORMAT; goto fail; }
    if (d->head_len) {
        d->head = (uint8_t *)malloc(d->head_len);
        if (!d->head) goto fail;
        if (io_read_full(d, d->head, d->head_len)) { err = FFX_ERR_FORMAT; goto fail; }
    }
    d->data_start = FFX_HEADER_FIXED + (uint64_t)d->head_len;
    d->buf_cap = ffx_frame_max_bytes(i, i->frame_len);
    d->buf = (uint8_t *)malloc(d->buf_cap);
    d->pcm = (int32_t *)malloc(sizeof(int32_t) * (size_t)i->frame_len * i->channels);
    if (!d->buf || !d->pcm) goto fail;

    /* seek table */
    if (d->seek_offset && io->seek) {
        uint64_t expect = (i->total_frames + i->frame_len - 1) / i->frame_len;
        uint8_t sh[8];
        if (io_seek(d, d->seek_offset) == 0 && io_read_full(d, sh, 8) == 0 && ffx_rd32(sh) == SEEK_MAGIC) {
            uint32_t cnt = ffx_rd32(sh + 4);
            if (cnt == expect && cnt < (1u << 26)) {
                uint8_t *raw = (uint8_t *)malloc(8 * (size_t)cnt + 4);
                d->seek = (uint64_t *)malloc(sizeof(uint64_t) * (cnt ? cnt : 1));
                if (raw && d->seek && io_read_full(d, raw, 8 * (size_t)cnt + 4) == 0 &&
                    ffx_crc32(0, raw, 8 * (size_t)cnt) == ffx_rd32(raw + 8 * (size_t)cnt)) {
                    for (uint32_t k = 0; k < cnt; k++) d->seek[k] = ffx_rd64(raw + 8 * (size_t)k);
                    d->nseek = cnt;
                } else { free(d->seek); d->seek = NULL; }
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
    uint64_t save = d->file_pos;
    if (io_seek(d, d->tail_offset) || io_read_full(d, t, d->tail_len) || io_seek(d, save)) { free(t); return FFX_ERR_IO; }
    *tail = t; *len = d->tail_len;
    return 0;
}

/* load the frame starting at the current file position */
static int load_frame(ffx_decoder *d) {
    uint8_t *b = d->buf;
    int r = io_read_full(d, b, FFX_FRAME_HEADER_SIZE);
    if (r < 0) return r;
    if (r > 0 || ffx_rd32(b) != FRAME_MAGIC) { d->eof = 1; return 1; }
    uint32_t plen = ffx_rd32(b + 4), nf = ffx_rd32(b + 8);
    if (nf == 0 || nf > d->info.frame_len || (size_t)plen + FFX_FRAME_HEADER_SIZE > d->buf_cap) return FFX_ERR_CORRUPT;
    r = io_read_full(d, b + FFX_FRAME_HEADER_SIZE, plen);
    if (r < 0) return r;
    if (r > 0) return FFX_ERR_CORRUPT;
    if (d->crc_check && ffx_crc32(0, b + FFX_FRAME_HEADER_SIZE, plen) != ffx_rd32(b + 12)) return FFX_ERR_CORRUPT;
    ffx_frame_cfg c = to_cfg(&d->info);
    long got = ffx_frame_decode(&c, b + FFX_FRAME_HEADER_SIZE, plen, d->pcm, nf);
    if (got != (long)nf) return FFX_ERR_CORRUPT;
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
            d->frame_index++;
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

int ffx_decoder_seek(ffx_decoder *d, uint64_t frame) {
    const ffx_info *i = &d->info;
    if (!d->io.seek) return FFX_ERR_IO;
    if (i->total_frames != UINT64_MAX && frame >= i->total_frames) {
        d->pos = i->total_frames; d->pcm_frames = d->pcm_pos = 0; d->eof = 1;
        return 0;
    }
    uint64_t idx = frame / i->frame_len;
    uint64_t off;
    if (d->seek && idx < d->nseek) off = d->seek[idx];
    else {
        /* walk frame headers */
        int r = io_seek(d, d->data_start);
        if (r) return r;
        off = d->data_start;
        for (uint64_t k = 0; k < idx; k++) {
            uint8_t h[FFX_FRAME_HEADER_SIZE];
            if (io_read_full(d, h, sizeof h) || ffx_rd32(h) != FRAME_MAGIC) return FFX_ERR_CORRUPT;
            off += FFX_FRAME_HEADER_SIZE + ffx_rd32(h + 4);
            if (io_seek(d, off)) return FFX_ERR_IO;
        }
    }
    if (io_seek(d, off)) return FFX_ERR_IO;
    d->eof = 0;
    d->pcm_frames = d->pcm_pos = 0;
    int r = load_frame(d);
    if (r < 0) return r;
    if (r > 0) { d->pos = frame; return 0; }
    d->frame_index = idx + 1;
    uint64_t within = frame - idx * i->frame_len;
    if (within > d->pcm_frames) within = d->pcm_frames;
    d->pcm_pos = (uint32_t)within;
    d->pos = frame;
    return 0;
}
