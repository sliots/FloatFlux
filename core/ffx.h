/* FloatFlux - lossless audio codec for IEEE float and integer PCM.
 * Public API (C99). */
#ifndef FFX_H
#define FFX_H

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

#define FFX_VERSION_MAJOR 2
#define FFX_VERSION_MINOR 0
#define FFX_VERSION_PATCH 0
#define FFX_STR_(x) #x
#define FFX_STR(x) FFX_STR_(x)
#define FFX_VERSION_STRING FFX_STR(FFX_VERSION_MAJOR) "." FFX_STR(FFX_VERSION_MINOR) "." FFX_STR(FFX_VERSION_PATCH)
#define FFX_VERSION_NUM ((FFX_VERSION_MAJOR << 16) | (FFX_VERSION_MINOR << 8) | FFX_VERSION_PATCH)
#define FFX_FORMAT_VERSION 2   /* written by the encoder; versions 1 and 2 are read */
#define FFX_FILE_EXTENSION ".fflx"

/* Symbols are exported from the shared library (floatflux.dll / libfloatflux).
 * Define FFX_SHARED when using the DLL on Windows; FFX_BUILDING is set while
 * building the library itself. Static builds need neither. */
#if defined(_WIN32) && defined(FFX_SHARED)
#  if defined(FFX_BUILDING)
#    define FFX_API __declspec(dllexport)
#  else
#    define FFX_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(FFX_BUILDING)
#  define FFX_API __attribute__((visibility("default")))
#else
#  define FFX_API
#endif

#define FFX_TYPE_INT   0
#define FFX_TYPE_FLOAT 1

/* original file container, restored on decode */
#define FFX_CONTAINER_WAV  0   /* RIFF WAVE, RF64, BW64 */
#define FFX_CONTAINER_W64  1   /* Sony Wave64 */
#define FFX_CONTAINER_AIFF 2   /* AIFF / AIFF-C */
#define FFX_CONTAINER_CAF  3   /* Apple Core Audio Format */
#define FFX_CONTAINER_RAW  4   /* headerless PCM */

/* byte layout of the PCM data (ffx_info.layout); 0 = WAV layout */
#define FFX_LAYOUT_BIG_ENDIAN 1
#define FFX_LAYOUT_SIGNED8    2   /* 8-bit samples are signed (WAV's are unsigned) */

#define FFX_LEVEL_FAST    0
#define FFX_LEVEL_NORMAL  1
#define FFX_LEVEL_HIGH    2
#define FFX_LEVEL_EXTRA   3
#define FFX_LEVEL_INSANE  4
#define FFX_LEVEL_DEFAULT FFX_LEVEL_NORMAL

/* error codes (negative return values) */
#define FFX_OK            0
#define FFX_ERR_IO       -1
#define FFX_ERR_FORMAT   -2   /* not a FloatFlux stream / unsupported version */
#define FFX_ERR_CORRUPT  -3   /* CRC mismatch or undecodable frame */
#define FFX_ERR_MEMORY   -4
#define FFX_ERR_PARAM    -5

typedef struct ffx_info {
    int sample_type;        /* FFX_TYPE_INT / FFX_TYPE_FLOAT */
    int bits;               /* bits per sample in the PCM container (8,16,24,32); 32 for float */
    int channels;           /* 1..32 */
    uint32_t sample_rate;
    uint64_t total_frames;  /* sample frames (samples per channel) */
    uint32_t frame_len;     /* sample frames per codec frame */
    uint32_t channel_mask;  /* WAVE_FORMAT_EXTENSIBLE speaker mask, 0 = unspecified */
    int md5_valid;
    uint8_t md5[16];        /* MD5 of the PCM data bytes as stored in the original file (see layout) */
    int level;              /* compression level used by the encoder, -1 if unknown */
    uint32_t encoder_version; /* encoder FFX_VERSION_NUM, 0 if unknown */
    int container;          /* FFX_CONTAINER_* of the original file */
    int layout;             /* FFX_LAYOUT_* flags of the PCM bytes (packing, MD5) */
    int format_version;     /* stream format version (decoder: of the file; 0 = current) */
} ffx_info;

/* ---- MD5 ---------------------------------------------------------------- */
typedef struct ffx_md5 { uint32_t a, b, c, d; uint64_t count; uint8_t buf[64]; } ffx_md5;
FFX_API void ffx_md5_init(ffx_md5 *ctx);
FFX_API void ffx_md5_update(ffx_md5 *ctx, const void *data, size_t size);
FFX_API void ffx_md5_final(ffx_md5 *ctx, uint8_t out[16]);

/* ---- Sample packing (PCM bytes <-> codec int32 representation) ----------- */
/* Codec representation: interleaved int32; integers sign-extended, floats as raw bit pattern.
 * The byte layout follows info->layout (0 = little endian, unsigned 8-bit as in WAV). */
FFX_API size_t ffx_bytes_per_sample(const ffx_info *info);
FFX_API void ffx_unpack(const ffx_info *info, const uint8_t *src, int32_t *dst, size_t samples);
FFX_API void ffx_pack(const ffx_info *info, const int32_t *src, uint8_t *dst, size_t samples);

/* ---- Frame codec -------------------------------------------------------
 * Frame header, format 2 (20 bytes): "FXFR" u32 payload_len, u32 nframes,
 * u32 frame index, u32 crc32(bytes 4..15 + payload).
 * Format 1 (16 bytes) had no index and a CRC of the payload only. The frame
 * functions use info->format_version (0 = current). */
#define FFX_FRAME_HEADER_SIZE 20
#define FFX_FRAME_HEADER_SIZE_V1 16
FFX_API size_t ffx_frame_header_size(const ffx_info *info);
/* Worst case size of one encoded frame including its header. */
FFX_API size_t ffx_frame_max_bytes(const ffx_info *info, uint32_t nframes);
/* Encode frame number `index` (header + payload) into out. Returns bytes written, 0 on error. */
FFX_API size_t ffx_encode_frame(const ffx_info *info, int level, const int32_t *samples, uint32_t nframes,
                                uint32_t index, uint8_t *out, size_t cap);
/* Decode a frame (header + payload). Returns sample frames decoded or a negative error. */
FFX_API long ffx_decode_frame(const ffx_info *info, const uint8_t *frame, size_t len, int32_t *out, uint32_t max_frames);
/* Parse a frame header: payload length, sample frames and (format 2) frame index.
 * Returns 0 if the magic is present. */
FFX_API int ffx_parse_frame_header(const ffx_info *info, const uint8_t *hdr, uint32_t *payload_len, uint32_t *nframes, uint32_t *index);

/* ---- Stream header ------------------------------------------------------ */
#define FFX_HEADER_FIXED 80
/* Header = 80 fixed bytes + `head_len` wrapper bytes (original file header). */
FFX_API size_t ffx_header_size(uint32_t head_len);
FFX_API void ffx_write_header(uint8_t *out, const ffx_info *info, const uint8_t *head, uint32_t head_len,
                      uint64_t seek_offset, uint64_t tail_offset, uint32_t tail_len);
/* Canonical WAV header (<= 68 bytes) for `data_bytes` of PCM; returns its length.
 * Uses WAVE_FORMAT_EXTENSIBLE for > 2 channels, a channel mask or > 16-bit PCM. */
FFX_API size_t ffx_wav_header(uint8_t *out /* >= 68 bytes */, const ffx_info *info, uint64_t data_bytes);
/* Choose the codec frame length for a stream */
FFX_API uint32_t ffx_default_frame_len(uint32_t sample_rate, int channels);

/* Seek table: "FXSK", u32 count, count x u64 frame offsets, u32 crc */
FFX_API size_t ffx_seek_table_size(uint32_t count);
FFX_API void ffx_write_seek_table(uint8_t *out, const uint64_t *offsets, uint32_t count);

/* ---- Decoder (stream reader) -------------------------------------------- */
typedef struct ffx_io {
    void *ctx;
    /* read up to n bytes; return bytes read (0 at EOF), or (size_t)-1 on error */
    size_t (*read)(void *ctx, void *buf, size_t n);
    /* absolute seek; return 0 on success. May be NULL for non-seekable streams. */
    int (*seek)(void *ctx, uint64_t pos);
} ffx_io;

/* ---- Encoder (stream writer) -------------------------------------------- */
/* Writes a complete .ffx file through callbacks (the output must be seekable:
 * the header is rewritten at the end). Single-threaded; for parallel encoding
 * see cli/ffx_cli.c, which uses ffx_encode_frame() directly. */
typedef struct ffx_out {
    void *ctx;
    size_t (*write)(void *ctx, const void *buf, size_t n);   /* return n on success */
    int (*seek)(void *ctx, uint64_t pos);                     /* return 0 on success */
} ffx_out;
typedef struct ffx_encoder ffx_encoder;
typedef struct ffx_tags ffx_tags;
/* info: sample_type, bits, channels, sample_rate, channel_mask, container, layout
 * (frame_len 0 = default). head: the original file bytes before the PCM data,
 * restored on decode; NULL with FFX_CONTAINER_WAV makes the encoder write a
 * canonical WAV header, NULL with FFX_CONTAINER_RAW stores no header. */
FFX_API ffx_encoder *ffx_encoder_open(const ffx_out *out, const ffx_info *info, int level,
                                      const uint8_t *head, uint32_t head_len, int *error);
/* Interleaved samples in codec representation (see ffx_unpack). Returns 0 or <0. */
FFX_API int ffx_encoder_write(ffx_encoder *e, const int32_t *samples, uint32_t nframes);
/* Write the remaining frames, seek table, tail bytes (original WAV bytes after the
 * PCM data, may be NULL), tags (may be NULL) and the final header; frees e. */
FFX_API int ffx_encoder_finish(ffx_encoder *e, const uint8_t *tail, uint32_t tail_len, const ffx_tags *tags);
/* Free without finishing (the output is incomplete). */
FFX_API void ffx_encoder_abort(ffx_encoder *e);

typedef struct ffx_decoder ffx_decoder;

/* The decoder assumes it is the only reader of `io` between calls to
 * ffx_decoder_read(); after other code used the same stream, call
 * ffx_decoder_seek() (which always repositions it) before reading again. */
FFX_API ffx_decoder *ffx_decoder_open(const ffx_io *io, int *error);
FFX_API void ffx_decoder_close(ffx_decoder *d);
FFX_API const ffx_info *ffx_decoder_info(const ffx_decoder *d);
/* Decode up to max_frames interleaved sample frames. Returns count, 0 at end, <0 on error. */
FFX_API long ffx_decoder_read(ffx_decoder *d, int32_t *out, uint32_t max_frames);
/* Seek to an absolute sample frame. Requires a seekable io. */
FFX_API int ffx_decoder_seek(ffx_decoder *d, uint64_t frame);
/* Position the stream so that the next ffx_decoder_read_frame() returns codec
 * frame `index` (nothing is decoded). Requires a seekable io. */
FFX_API int ffx_decoder_seek_frame(ffx_decoder *d, uint64_t index);
FFX_API uint64_t ffx_decoder_tell(const ffx_decoder *d);
/* Average compressed bitrate in bits per second (0 if unknown). */
FFX_API double ffx_decoder_bitrate(const ffx_decoder *d);
/* Original file wrapper (bytes before / after the PCM data). Tail requires seekable io. */
FFX_API const uint8_t *ffx_decoder_head(const ffx_decoder *d, uint32_t *len);
FFX_API int ffx_decoder_read_tail(ffx_decoder *d, uint8_t **tail, uint32_t *len); /* caller frees with ffx_free() */
FFX_API void ffx_decoder_tail_info(const ffx_decoder *d, uint64_t *offset, uint32_t *len);
/* Byte offset just past the codec data (seek table / tail); trailing tags start at or after it. */
FFX_API uint64_t ffx_decoder_stream_end(const ffx_decoder *d);
/* Enable/disable frame CRC checks (on by default). */
FFX_API void ffx_decoder_set_crc_check(ffx_decoder *d, int enable);

/* ---- Damaged files -------------------------------------------------------
 * With concealment enabled, ffx_decoder_read() replaces every frame that is
 * missing, truncated or fails its CRC with silence of the same length and keeps
 * going, so the output always has the original length. Off by default: damaged
 * frames make ffx_decoder_read() return FFX_ERR_CORRUPT. */
FFX_API void ffx_decoder_set_conceal(ffx_decoder *d, int enable);
/* Frames and sample frames concealed so far (including frames reported lost by
 * ffx_decoder_read_frame). */
FFX_API void ffx_decoder_damage(const ffx_decoder *d, uint64_t *frames, uint64_t *samples);
/* 1 if the file has a seek table that is damaged (seeking falls back to a scan). */
FFX_API int ffx_decoder_seek_table_damaged(const ffx_decoder *d);
/* Frame headers found damaged and rebuilt from the seek table (audio not affected). */
FFX_API uint64_t ffx_decoder_repaired_headers(const ffx_decoder *d);
/* Raw access for parallel decoding: read the next compressed frame (header +
 * payload) into buf; cap must be >= ffx_frame_max_bytes(info, info->frame_len).
 * Returns 1 and sets *first_sample / *nframes; *len is the frame size, or 0 if the
 * frame was lost (emit *nframes of silence). Returns 0 at the end of the stream,
 * <0 on I/O error. Decode readable frames with ffx_decode_frame(); a frame that
 * fails there is damaged as well. */
FFX_API int ffx_decoder_read_frame(ffx_decoder *d, uint8_t *buf, size_t cap, size_t *len,
                           uint64_t *first_sample, uint32_t *nframes);

FFX_API const char *ffx_strerror(int err);
/* Free memory returned by the library (use this rather than free() with the DLL). */
FFX_API void ffx_free(void *p);
/* SIMD code path in use: "AVX2", "SSE2", "NEON" or "scalar". */
FFX_API const char *ffx_simd(void);

/* ---- Tags (APEv2, stored after the codec data) ---------------------------
 * Keys are case-insensitive ASCII; text values are UTF-8 (several values are
 * separated by NUL). Pictures are binary items, by convention
 * "Cover Art (Front)", "Cover Art (Back)", ... */
FFX_API ffx_tags *ffx_tags_new(void);
FFX_API void ffx_tags_free(ffx_tags *t);
FFX_API int ffx_tags_count(const ffx_tags *t);
FFX_API const char *ffx_tags_key(const ffx_tags *t, int index);
FFX_API const uint8_t *ffx_tags_value(const ffx_tags *t, int index, uint32_t *size, int *binary);
FFX_API int ffx_tags_find(const ffx_tags *t, const char *key);            /* index or -1 */
FFX_API const char *ffx_tags_get(const ffx_tags *t, const char *key);     /* text value or NULL */
FFX_API int ffx_tags_set(ffx_tags *t, const char *key, const char *value); /* NULL/"" removes */
/* text value of `size` bytes; NUL bytes inside separate multiple values */
FFX_API int ffx_tags_set_text(ffx_tags *t, const char *key, const char *value, uint32_t size);
FFX_API int ffx_tags_set_binary(ffx_tags *t, const char *key, const void *data, uint32_t size);
FFX_API int ffx_tags_remove(ffx_tags *t, const char *key);                /* 1 if removed */
/* key NULL = "Cover Art (Front)" */
FFX_API int ffx_tags_set_picture(ffx_tags *t, const char *key, const char *filename, const void *data, uint32_t size);
FFX_API const uint8_t *ffx_tags_get_picture(const ffx_tags *t, const char *key, const char **filename, uint32_t *size);
/* APEv2 block (header + items + footer); free with ffx_free(). NULL if there are no items. */
FFX_API uint8_t *ffx_tags_serialize(const ffx_tags *t, size_t *len);
/* Read the tag at the end of a seekable stream; `start` = ffx_decoder_stream_end().
 * Returns 1 found, 0 none, <0 error. *tag_offset = where the tag area begins. */
FFX_API int ffx_tags_read(const ffx_io *io, uint64_t start, uint64_t file_size, ffx_tags **out, uint64_t *tag_offset);

/* ---- File helpers (paths are UTF-8 on every platform) --------------------- */
/* fopen()/remove() with UTF-8 paths. Not exported from the DLL (a FILE* must not
 * cross C runtimes); available when linking the library statically. */
FILE *ffx_fopen(const char *path_utf8, const char *mode);
int ffx_remove(const char *path_utf8);
/* Read the tags of a FloatFlux file (*out is an empty set when it has none). */
FFX_API int ffx_file_read_tags(const char *path_utf8, ffx_tags **out);
/* Replace the tags of a FloatFlux file in place; only the bytes after the codec data
 * are rewritten. An empty set removes the tag. */
FFX_API int ffx_file_write_tags(const char *path_utf8, const ffx_tags *t);

#ifdef __cplusplus
}
#endif
#endif
