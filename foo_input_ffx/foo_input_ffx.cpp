// foo_input_ffx - FloatFlux (.fflx, and .ffx from 1.x) decoder for foobar2000
//
// Plays FloatFlux lossless files (32-bit float and 8/16/24/32-bit integer PCM),
// supports seeking, APEv2 tags, ReplayGain, embedded album art and embedded cue
// sheets (shown as separate tracks). Damaged files play on: lost frames are
// replaced with silence and logged to the console.
#include "stdafx.h"
#include <helpers/cue_parser.h>
#include "../core/ffx.h"

#include <exception>
#include <vector>

namespace {

static const char *kComponentName = "FloatFlux Decoder";

// Bridges foobar2000's file object to the C decoder. Exceptions must not
// unwind through C frames, so they are captured and rethrown afterwards.
// The file object is shared with other code (tag reading in get_info), so the
// bridge remembers where the decoder left it and goes back there before reading.
struct ffx_file_bridge {
    file::ptr m_file;
    abort_callback *m_abort = nullptr;
    std::exception_ptr m_error;
    bool m_seekable = false;
    t_filesize m_pos = 0;

    void reset(bool seekable) {
        m_seekable = seekable;
        m_pos = 0;
    }

    static size_t read_cb(void *ctx, void *buf, size_t n) {
        auto *self = static_cast<ffx_file_bridge *>(ctx);
        try {
            if (self->m_seekable && self->m_file->get_position(*self->m_abort) != self->m_pos)
                self->m_file->seek(self->m_pos, *self->m_abort);
            size_t r = self->m_file->read(buf, n, *self->m_abort);
            self->m_pos += r;
            return r;
        } catch (...) {
            self->m_error = std::current_exception();
            return (size_t)-1;
        }
    }
    static int seek_cb(void *ctx, uint64_t pos) {
        auto *self = static_cast<ffx_file_bridge *>(ctx);
        try {
            self->m_file->seek(pos, *self->m_abort);
            self->m_pos = pos;
            return 0;
        } catch (...) {
            self->m_error = std::current_exception();
            return -1;
        }
    }
    void rethrow_pending() {
        if (m_error) {
            std::exception_ptr e = m_error;
            m_error = nullptr;
            std::rethrow_exception(e);
        }
    }
};

class input_ffx : public input_stubs {
public:
    ~input_ffx() { close_decoder(); }

    void open(service_ptr_t<file> p_filehint, const char *p_path, t_input_open_reason p_reason, abort_callback &p_abort) {
        m_file = p_filehint;
        m_path = p_path;
        input_open_file_helper(m_file, p_path, p_reason, p_abort);
        m_bridge.m_file = m_file;
        open_decoder(p_abort);
    }

    void get_info(file_info &p_info, abort_callback &p_abort) {
        const ffx_info *i = ffx_decoder_info(m_dec);
        if (i->total_frames != UINT64_MAX)
            p_info.set_length(audio_math::samples_to_time(i->total_frames, i->sample_rate));
        p_info.info_set_int("samplerate", i->sample_rate);
        p_info.info_set_int("channels", i->channels);
        p_info.info_set_int("bitspersample", i->bits);
        if (i->sample_type == FFX_TYPE_FLOAT) p_info.info_set("bitspersample_extra", "floating-point");
        else if (i->bits >= 32) p_info.info_set("bitspersample_extra", "fixed-point");
        if (i->channel_mask) p_info.info_set_wfx_chanMask(i->channel_mask);
        p_info.info_set("codec", "FloatFlux");
        static const char *containers[] = { "WAV", "Wave64", "AIFF", "CAF", "raw PCM" };
        if (i->container >= 0 && i->container <= FFX_CONTAINER_RAW) p_info.info_set("source_format", containers[i->container]);
        p_info.info_set("encoding", "lossless");
        static const char *levels[] = { "fast", "normal", "high", "extra", "insane" };
        pfc::string8 profile = i->sample_type == FFX_TYPE_FLOAT ? "float32" : "PCM";
        if (i->level >= 0 && i->level < 5) profile << ", level " << i->level << " (" << levels[i->level] << ")";
        p_info.info_set("codec_profile", profile);
        if (i->encoder_version) {
            pfc::string8 tool;
            tool << "FloatFlux " << (unsigned)(i->encoder_version >> 16) << "." << (unsigned)((i->encoder_version >> 8) & 255) << "."
                 << (unsigned)(i->encoder_version & 255);
            p_info.info_set("tool", tool);
        }
        if (i->md5_valid) {
            char hex[33];
            for (int k = 0; k < 16; k++) {
                static const char *d = "0123456789abcdef";
                hex[2 * k] = d[i->md5[k] >> 4];
                hex[2 * k + 1] = d[i->md5[k] & 15];
            }
            hex[32] = 0;
            p_info.info_set("md5", hex);
        }
        // average bitrate from the compressed audio size
        double br = ffx_decoder_bitrate(m_dec);
        if (br > 0) p_info.info_set_bitrate((t_int64)(br / 1000.0 + 0.5));

        // trailing APEv2 tags
        try {
            tag_processor::read_trailing(m_file, p_info, p_abort);
        } catch (exception_tag_not_found const &) {
        }
    }

    t_filestats2 get_stats2(unsigned f, abort_callback &a) { return m_file->get_stats2_(f, a); }
    t_filestats get_file_stats(abort_callback &p_abort) { return m_file->get_stats(p_abort); }

    void decode_initialize(unsigned p_flags, abort_callback &p_abort) {
        m_bridge.m_abort = &p_abort;
        // Playback conceals damaged frames with silence and keeps going; the
        // integrity verifier gets an error instead.
        m_conceal = (p_flags & input_flag_testing_integrity) == 0;
        if (!m_file->can_seek()) {
            // non-seekable source: restart from scratch
            m_file->reopen(p_abort);
            open_decoder(p_abort);
        }
        ffx_decoder_set_conceal(m_dec, m_conceal ? 1 : 0);
        ffx_decoder_damage(m_dec, &m_damaged, nullptr);
        if (m_file->can_seek()) check(ffx_decoder_seek(m_dec, 0));
        const ffx_info *i = ffx_decoder_info(m_dec);
        m_chan_config = i->channel_mask ? audio_chunk::g_channel_config_from_wfx(i->channel_mask)
                                        : audio_chunk::g_guess_channel_config(i->channels);
    }

    bool decode_run(audio_chunk &p_chunk, abort_callback &p_abort) {
        m_bridge.m_abort = &p_abort;
        const ffx_info *i = ffx_decoder_info(m_dec);
        const uint32_t block = 4096;
        m_pcm.resize((size_t)block * i->channels);
        const uint64_t pos = ffx_decoder_tell(m_dec);
        long n = ffx_decoder_read(m_dec, m_pcm.data(), block);
        check(n);
        if (n <= 0) return false;
        report_damage(pos, i->sample_rate);
        const size_t samples = (size_t)n * i->channels;
        if (i->sample_type == FFX_TYPE_FLOAT) {
            // the int32 buffer holds native IEEE-754 bit patterns
            p_chunk.set_data_floatingpoint_ex(m_pcm.data(), samples * 4, i->sample_rate, i->channels, 32,
                                              audio_chunk::flags_autoendian(), m_chan_config);
        } else {
            // little endian, unsigned 8-bit (what set_data_fixedpoint expects),
            // whatever the byte layout of the original file
            ffx_info le = *i;
            le.layout = 0;
            const size_t bps = ffx_bytes_per_sample(i);
            m_bytes.resize(samples * bps);
            ffx_pack(&le, m_pcm.data(), m_bytes.data(), samples);
            p_chunk.set_data_fixedpoint(m_bytes.data(), m_bytes.size(), i->sample_rate, i->channels, i->bits, m_chan_config);
        }
        return true;
    }

    void decode_seek(double p_seconds, abort_callback &p_abort) {
        m_file->ensure_seekable();
        m_bridge.m_abort = &p_abort;
        const ffx_info *i = ffx_decoder_info(m_dec);
        uint64_t target = audio_math::time_to_samples(p_seconds, i->sample_rate);
        check(ffx_decoder_seek(m_dec, target));
        report_damage(target, i->sample_rate);
    }

    bool decode_can_seek() { return m_file->can_seek(); }

    void retag(const file_info &p_info, abort_callback &p_abort) {
        // tags live after the codec data; the decoder never reads past its own stream end
        tag_processor::write_apev2(m_file, p_info, p_abort);
    }

    void remove_tags(abort_callback &p_abort) { tag_processor::remove_trailing(m_file, p_abort); }

    static bool g_is_our_content_type(const char *p_content_type) {
        return stricmp_utf8(p_content_type, "audio/x-floatflux") == 0;
    }
    static bool g_is_our_path(const char *p_path, const char *p_extension) {
        (void)p_path;
        return stricmp_utf8(p_extension, "fflx") == 0 || stricmp_utf8(p_extension, "ffx") == 0;
    }
    static const char *g_get_name() { return kComponentName; }
    static const GUID g_get_guid() {
        // {6B0F4E35-8E7C-4C1B-9A57-2F3E1D9C4A11}
        static const GUID guid = { 0x6b0f4e35, 0x8e7c, 0x4c1b, { 0x9a, 0x57, 0x2f, 0x3e, 0x1d, 0x9c, 0x4a, 0x11 } };
        return guid;
    }

private:
    void close_decoder() {
        if (m_dec) {
            ffx_decoder_close(m_dec);
            m_dec = nullptr;
        }
    }

    void open_decoder(abort_callback &p_abort) {
        close_decoder();
        m_bridge.m_abort = &p_abort;
        if (m_file->can_seek()) m_file->seek(0, p_abort);
        m_bridge.reset(m_file->can_seek());
        ffx_io io;
        io.ctx = &m_bridge;
        io.read = &ffx_file_bridge::read_cb;
        io.seek = m_file->can_seek() ? &ffx_file_bridge::seek_cb : nullptr;
        int err = 0;
        m_dec = ffx_decoder_open(&io, &err);
        m_bridge.rethrow_pending();
        if (!m_dec) {
            if (err == FFX_ERR_MEMORY) throw std::bad_alloc();
            if (err == FFX_ERR_FORMAT) throw exception_io_unsupported_format();
            pfc::throw_exception_with_message<exception_io_data>(ffx_strerror(err));
        }
    }

    // log newly concealed frames to the console (once per damaged frame)
    void report_damage(uint64_t pos, uint32_t rate) {
        uint64_t frames = 0;
        ffx_decoder_damage(m_dec, &frames, nullptr);
        if (frames == m_damaged) return;
        m_damaged = frames;
        FB2K_console_formatter() << kComponentName << ": damaged audio replaced with silence near "
                                 << pfc::format_time_ex(audio_math::samples_to_time(pos, rate), 3) << " in \""
                                 << file_path_display(m_path.c_str()) << "\"";
    }

    void check(long r) {
        m_bridge.rethrow_pending();
        if (r < 0) {
            if (r == FFX_ERR_MEMORY) throw std::bad_alloc();
            pfc::throw_exception_with_message<exception_io_data>(ffx_strerror((int)r));
        }
    }

    service_ptr_t<file> m_file;
    pfc::string8 m_path;
    bool m_conceal = true;
    uint64_t m_damaged = 0;
    ffx_file_bridge m_bridge;
    ffx_decoder *m_dec = nullptr;
    unsigned m_chan_config = 0;
    std::vector<int32_t> m_pcm;
    std::vector<uint8_t> m_bytes;
};

// embedded cue sheets ("CUESHEET" tag) become subsongs
static input_cuesheet_factory_t<input_ffx> g_input_ffx_factory;

// Album art lives in the APEv2 tag ("Cover Art (Front)" etc.), read and written
// by foobar2000's standard APEv2 helpers.
// {F9FAF7F4-E9EF-48E1-976F-196B5256EEA0}
static const GUID guid_art_extractor = { 0xf9faf7f4, 0xe9ef, 0x48e1, { 0x97, 0x6f, 0x19, 0x6b, 0x52, 0x56, 0xee, 0xa0 } };
// {0676B5B4-F28B-424B-B58E-9C266F5CF634}
static const GUID guid_art_editor = { 0x0676b5b4, 0xf28b, 0x424b, { 0xb5, 0x8e, 0x9c, 0x26, 0x6f, 0x5c, 0xf6, 0x34 } };
FB2K_SERVICE_FACTORY_PARAMS(album_art_extractor_impl_stdtags, "fflx;ffx", guid_art_extractor);
FB2K_SERVICE_FACTORY_PARAMS(album_art_editor_impl_stdtags, "fflx;ffx", guid_art_editor);

} // namespace

DECLARE_FILE_TYPE("FloatFlux files", "*.FFLX;*.FFX");

DECLARE_COMPONENT_VERSION(
    "FloatFlux Decoder", FFX_VERSION_STRING,
    "FloatFlux lossless audio decoder\n"
    "Lossless compression for 32-bit floating point and integer PCM.\n"
    "Supports seeking, APEv2 tags, ReplayGain, album art and embedded cue sheets.\n"
    "https://github.com/sliots/FloatFlux\n\n"
    "MIT License");

VALIDATE_COMPONENT_FILENAME("foo_input_ffx.dll");
