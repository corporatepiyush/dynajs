#include "audiok-int.h"

#include <dlfcn.h>

void audiok_pcm_free(audiok_pcm_t* pcm)
{
    if (!pcm) return;
    free(pcm->samples);
    memset(pcm, 0, sizeof(*pcm));
}

const char* audiok_format_name(audiok_format_t fmt)
{
    switch (fmt) {
    case AUDIOK_FMT_WAV:     return "wav";
    case AUDIOK_FMT_AIFF:    return "aiff";
    case AUDIOK_FMT_FLAC:    return "flac";
    case AUDIOK_FMT_MP3:     return "mp3";
    case AUDIOK_FMT_OPUS:    return "opus";
    case AUDIOK_FMT_RAW_F32: return "raw-f32";
    case AUDIOK_FMT_RAW_S16: return "raw-s16";
    case AUDIOK_FMT_UNKNOWN:
    default:                 return "unknown";
    }
}

audiok_format_t audiok_format_from_name(const char* s)
{
    if (!s) return AUDIOK_FMT_UNKNOWN;
    if (strcmp(s, "wav") == 0 || strcmp(s, "wave") == 0) return AUDIOK_FMT_WAV;
    if (strcmp(s, "aiff") == 0 || strcmp(s, "aif") == 0) return AUDIOK_FMT_AIFF;
    if (strcmp(s, "flac") == 0) return AUDIOK_FMT_FLAC;
    if (strcmp(s, "mp3") == 0) return AUDIOK_FMT_MP3;
    if (strcmp(s, "opus") == 0 || strcmp(s, "ogg") == 0) return AUDIOK_FMT_OPUS;
    if (strcmp(s, "raw-f32") == 0 || strcmp(s, "f32") == 0) return AUDIOK_FMT_RAW_F32;
    if (strcmp(s, "raw-s16") == 0 || strcmp(s, "s16") == 0) return AUDIOK_FMT_RAW_S16;
    return AUDIOK_FMT_UNKNOWN;
}

audiok_format_t audiok_detect(const uint8_t* buf, size_t len)
{
    if (!buf || len < 4)
        return AUDIOK_FMT_UNKNOWN;
    if (len >= 12 && memcmp(buf, "RIFF", 4) == 0 && memcmp(buf + 8, "WAVE", 4) == 0)
        return AUDIOK_FMT_WAV;
    if (len >= 12 && memcmp(buf, "RF64", 4) == 0 && memcmp(buf + 8, "WAVE", 4) == 0)
        return AUDIOK_FMT_WAV;
    if (len >= 12 && memcmp(buf, "FORM", 4) == 0
        && (memcmp(buf + 8, "AIFF", 4) == 0 || memcmp(buf + 8, "AIFC", 4) == 0))
        return AUDIOK_FMT_AIFF;
    if (len >= 4 && memcmp(buf, "fLaC", 4) == 0)
        return AUDIOK_FMT_FLAC;
    if (len >= 36 && memcmp(buf, "OggS", 4) == 0 && memcmp(buf + 28, "OpusHead", 8) == 0)
        return AUDIOK_FMT_OPUS;
    if (len >= 10 && memcmp(buf, "ID3", 3) == 0)
        return AUDIOK_FMT_MP3;
    if (buf[0] == 0xFF && (buf[1] & 0xE0u) == 0xE0u && ((buf[1] >> 1) & 3u) == 1u)
        return AUDIOK_FMT_MP3;
    return AUDIOK_FMT_UNKNOWN;
}

static int wav_probe_internal(const uint8_t* buf, size_t len, audiok_info_t* info,
                              uint16_t* audio_fmt_out, size_t* data_off_out, size_t* data_sz_out)
{
    if (len < 12 || (memcmp(buf, "RIFF", 4) != 0 && memcmp(buf, "RF64", 4) != 0)
        || memcmp(buf + 8, "WAVE", 4) != 0)
        return AUDIOK_ERR_FORMAT;

    int got_fmt = 0, got_data = 0;
    uint16_t afmt = 0, ch = 0, bps = 0, blk_align = 0;
    uint32_t rate = 0;
    size_t doff = 0, dsz = 0;
    uint64_t ds64_data = 0;
    int has_ds64 = 0;

    size_t pos = 12;
    while (pos + 8u <= len) {
        const uint8_t* id = buf + pos;
        uint32_t csz = ak_rd_u32le(buf + pos + 4u);
        pos += 8u;
        uint64_t use_sz = csz;
        if (memcmp(id, "ds64", 4) == 0 && csz >= 28u && pos + 28u <= len) {
            ds64_data = (uint64_t)ak_rd_u32le(buf + pos + 8u)
                | ((uint64_t)ak_rd_u32le(buf + pos + 12u) << 32);
            has_ds64 = 1;
        } else if (memcmp(id, "fmt ", 4) == 0 && csz >= 16u && pos + csz <= len) {
            afmt = ak_rd_u16le(buf + pos);
            ch = ak_rd_u16le(buf + pos + 2u);
            rate = ak_rd_u32le(buf + pos + 4u);
            blk_align = ak_rd_u16le(buf + pos + 12u);
            bps = ak_rd_u16le(buf + pos + 14u);
            if (afmt == 0xFFFEu && csz >= 40u)
                afmt = ak_rd_u16le(buf + pos + 24u);
            got_fmt = 1;
        } else if (memcmp(id, "data", 4) == 0) {
            if (csz == 0xFFFFFFFFu && has_ds64) use_sz = ds64_data;
            if (use_sz > len - pos) use_sz = len - pos;
            doff = pos;
            dsz = (size_t)use_sz;
            got_data = 1;
            break;
        }
        size_t adv = csz + (csz & 1u);
        if (adv > len - pos) break;
        pos += adv;
    }
    if (!got_fmt || !got_data) return AUDIOK_ERR_FORMAT;
    if (rate < AUDIOK_MIN_RATE || rate > AUDIOK_MAX_RATE || ch == 0 || ch > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_LIMIT;
    if ((afmt != 1u && afmt != 3u) || (bps != 8u && bps != 16u && bps != 24u && bps != 32u && bps != 64u))
        return AUDIOK_ERR_UNSUPPORTED;
    uint32_t frame_bytes = (uint32_t)ch * (bps / 8u);
    if (frame_bytes == 0 || (blk_align != 0 && blk_align < frame_bytes))
        return AUDIOK_ERR_FORMAT;
    size_t frames = dsz / frame_bytes;
    if (frames > AUDIOK_MAX_FRAMES) return AUDIOK_ERR_LIMIT;

    if (info) {
        memset(info, 0, sizeof(*info));
        info->format = AUDIOK_FMT_WAV;
        info->sample_rate = rate;
        info->channels = ch;
        info->bits_per_sample = bps;
        info->bitrate_kbps = (rate * ch * bps) / 1000u;
        info->frames = frames;
        info->duration_sec = (double)frames / (double)rate;
        info->is_lossless = 1;
    }
    if (audio_fmt_out) *audio_fmt_out = afmt;
    if (data_off_out) *data_off_out = doff;
    if (data_sz_out) *data_sz_out = dsz;
    return AUDIOK_OK;
}

static int wav_decode_img(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info)
{
    audiok_info_t inf = { 0 };
    uint16_t afmt = 0;
    size_t doff = 0, dsz = 0;
    int rc = wav_probe_internal(buf, len, &inf, &afmt, &doff, &dsz);
    if (rc != AUDIOK_OK) return rc;
    size_t n = inf.frames * inf.channels;
    float* out = NULL;
    if (ak_alloc(n > 0 ? n : 1u, sizeof(float), 0, (void**)&out) != AUDIOK_OK)
        return AUDIOK_ERR_NOMEM;

    const uint8_t* p = buf + doff;
    uint32_t bps = inf.bits_per_sample;
    if (afmt == 1u) {
        if (bps == 8u) {
            for (size_t i = 0; i < n; i++)
                out[i] = ((float)p[i] - 128.0f) / 128.0f;
        } else if (bps == 16u) {
            for (size_t i = 0; i < n; i++) {
                int16_t v = (int16_t)ak_rd_u16le(p + i * 2u);
                out[i] = (float)v / 32768.0f;
            }
        } else if (bps == 24u) {
            for (size_t i = 0; i < n; i++) {
                uint32_t u = (uint32_t)p[i * 3u] | ((uint32_t)p[i * 3u + 1u] << 8) | ((uint32_t)p[i * 3u + 2u] << 16);
                if (u & 0x800000u) u |= 0xFF000000u;
                out[i] = (float)(int32_t)u / 8388608.0f;
            }
        } else if (bps == 32u) {
            for (size_t i = 0; i < n; i++) {
                int32_t v = (int32_t)ak_rd_u32le(p + i * 4u);
                out[i] = (float)((double)v / 2147483648.0);
            }
        }
    } else {
        if (bps == 32u) {
            for (size_t i = 0; i < n; i++) {
                float fv = 0.0f;
                memcpy(&fv, p + i * 4u, 4);
                out[i] = fv;
            }
        } else if (bps == 64u) {
            for (size_t i = 0; i < n; i++) {
                double dv = 0.0;
                memcpy(&dv, p + i * 8u, 8);
                out[i] = (float)dv;
            }
        }
    }
    pcm->samples = out;
    pcm->sample_rate = inf.sample_rate;
    pcm->channels = inf.channels;
    pcm->frames = inf.frames;
    if (info) *info = inf;
    return AUDIOK_OK;
}

static int wav_encode_pcm(const audiok_pcm_t* pcm, const audiok_encode_opts_t* opts,
                          uint8_t** out_buf, size_t* out_len)
{
    int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
    if (rc != AUDIOK_OK) return rc;
    int bps = (opts && opts->bits_per_sample) ? opts->bits_per_sample : 16;
    if (bps != 16 && bps != 24 && bps != 32) bps = 16;
    int is_float = (bps == 32);
    size_t n = pcm->frames * pcm->channels;
    size_t byte_per_samp = (size_t)bps / 8u;
    if (n > (SIZE_MAX - 44u) / byte_per_samp) return AUDIOK_ERR_NOMEM;
    size_t data_bytes = n * byte_per_samp;
    if (data_bytes > UINT32_MAX - 44u) return AUDIOK_ERR_LIMIT;

    uint8_t* out = (uint8_t*)malloc(44u + data_bytes);
    if (!out) return AUDIOK_ERR_NOMEM;
    memcpy(out, "RIFF", 4);
    ak_wr_u32le(out + 4, (uint32_t)(36u + data_bytes));
    memcpy(out + 8, "WAVEfmt ", 8);
    ak_wr_u32le(out + 16, 16u);
    ak_wr_u16le(out + 20, is_float ? 3u : 1u);
    ak_wr_u16le(out + 22, (uint16_t)pcm->channels);
    ak_wr_u32le(out + 24, pcm->sample_rate);
    uint32_t block_align = pcm->channels * (uint32_t)byte_per_samp;
    ak_wr_u32le(out + 28, pcm->sample_rate * block_align);
    ak_wr_u16le(out + 32, (uint16_t)block_align);
    ak_wr_u16le(out + 34, (uint16_t)bps);
    memcpy(out + 36, "data", 4);
    ak_wr_u32le(out + 40, (uint32_t)data_bytes);

    uint8_t* dst = out + 44u;
    if (bps == 16) {
        for (size_t i = 0; i < n; i++) {
            float s = ak_clamp_f32((double)pcm->samples[i]);
            int32_t iv = (int32_t)llround((double)s * 32767.0);
            if (iv > 32767) iv = 32767;
            if (iv < -32768) iv = -32768;
            ak_wr_u16le(dst + i * 2u, (uint16_t)(int16_t)iv);
        }
    } else if (bps == 24) {
        for (size_t i = 0; i < n; i++) {
            float s = ak_clamp_f32((double)pcm->samples[i]);
            int32_t iv = (int32_t)llround((double)s * 8388607.0);
            if (iv > 8388607) iv = 8388607;
            if (iv < -8388608) iv = -8388608;
            uint32_t u = (uint32_t)iv;
            dst[i * 3u] = (uint8_t)(u & 0xFFu);
            dst[i * 3u + 1u] = (uint8_t)((u >> 8) & 0xFFu);
            dst[i * 3u + 2u] = (uint8_t)((u >> 16) & 0xFFu);
        }
    } else {
        for (size_t i = 0; i < n; i++) {
            float s = ak_clamp_f32((double)pcm->samples[i]);
            memcpy(dst + i * 4u, &s, 4);
        }
    }
    *out_buf = out;
    *out_len = 44u + data_bytes;
    return AUDIOK_OK;
}

static double aiff_read_f80(const uint8_t p[10])
{
    uint16_t exp = (uint16_t)(((uint16_t)(p[0] & 0x7Fu) << 8) | p[1]);
    uint64_t mant = 0;
    for (int i = 0; i < 8; i++)
        mant = (mant << 8) | p[2 + i];
    if (exp == 0 && mant == 0) return 0.0;
    double val = ldexp((double)mant, (int)exp - 16383 - 63);
    return (p[0] & 0x80u) ? -val : val;
}

static void aiff_write_f80(uint8_t p[10], uint32_t rate)
{
    memset(p, 0, 10);
    int e = 0;
    double m = frexp((double)rate, &e);
    uint16_t exp = (uint16_t)(16383 + e - 1);
    uint64_t mant = (uint64_t)llround(m * 18446744073709551616.0 * 0.5) << 1;
    p[0] = (uint8_t)(exp >> 8);
    p[1] = (uint8_t)(exp & 0xFFu);
    for (int i = 0; i < 8; i++)
        p[2 + i] = (uint8_t)((mant >> ((7 - i) * 8)) & 0xFFu);
}

static int aiff_probe_internal(const uint8_t* buf, size_t len, audiok_info_t* info,
                               size_t* ssnd_off, size_t* ssnd_sz)
{
    if (len < 12 || memcmp(buf, "FORM", 4) != 0 || memcmp(buf + 8, "AIFF", 4) != 0)
        return AUDIOK_ERR_FORMAT;
    int got_comm = 0, got_ssnd = 0;
    uint16_t ch = 0, bps = 0;
    uint32_t frames = 0, rate = 0;
    size_t off = 0, sz = 0;
    size_t pos = 12;
    while (pos + 8u <= len) {
        const uint8_t* id = buf + pos;
        uint32_t csz = ak_rd_u32be(buf + pos + 4u);
        pos += 8u;
        if (csz > len - pos) break;
        if (memcmp(id, "COMM", 4) == 0 && csz >= 18u) {
            ch = ak_rd_u16be(buf + pos);
            frames = ak_rd_u32be(buf + pos + 2u);
            bps = ak_rd_u16be(buf + pos + 6u);
            rate = (uint32_t)llround(aiff_read_f80(buf + pos + 8u));
            got_comm = 1;
        } else if (memcmp(id, "SSND", 4) == 0 && csz >= 8u) {
            uint32_t pad_off = ak_rd_u32be(buf + pos);
            if (8u + (uint64_t)pad_off <= csz) {
                off = pos + 8u + pad_off;
                sz = csz - (8u + pad_off);
                got_ssnd = 1;
            }
        }
        size_t adv = csz + (csz & 1u);
        if (adv > len - pos) break;
        pos += adv;
    }
    if (!got_comm || !got_ssnd) return AUDIOK_ERR_FORMAT;
    if (rate < AUDIOK_MIN_RATE || rate > AUDIOK_MAX_RATE || ch == 0 || ch > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_LIMIT;
    if (bps != 8u && bps != 16u && bps != 24u && bps != 32u) return AUDIOK_ERR_UNSUPPORTED;
    if (frames > AUDIOK_MAX_FRAMES) return AUDIOK_ERR_LIMIT;
    if (info) {
        memset(info, 0, sizeof(*info));
        info->format = AUDIOK_FMT_AIFF;
        info->sample_rate = rate;
        info->channels = ch;
        info->bits_per_sample = bps;
        info->bitrate_kbps = (rate * ch * bps) / 1000u;
        info->frames = frames;
        info->duration_sec = (double)frames / (double)rate;
        info->is_lossless = 1;
    }
    if (ssnd_off) *ssnd_off = off;
    if (ssnd_sz) *ssnd_sz = sz;
    return AUDIOK_OK;
}

static int aiff_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info)
{
    audiok_info_t inf = { 0 };
    size_t off = 0, sz = 0;
    int rc = aiff_probe_internal(buf, len, &inf, &off, &sz);
    if (rc != AUDIOK_OK) return rc;
    size_t n = inf.frames * inf.channels;
    size_t bytes_per = inf.bits_per_sample / 8u;
    if (n > sz / bytes_per) return AUDIOK_ERR_FORMAT;
    float* out = NULL;
    if (ak_alloc(n > 0 ? n : 1u, sizeof(float), 0, (void**)&out) != AUDIOK_OK)
        return AUDIOK_ERR_NOMEM;
    const uint8_t* p = buf + off;
    if (inf.bits_per_sample == 8u) {
        for (size_t i = 0; i < n; i++)
            out[i] = (float)(int8_t)p[i] / 128.0f;
    } else if (inf.bits_per_sample == 16u) {
        for (size_t i = 0; i < n; i++)
            out[i] = (float)(int16_t)ak_rd_u16be(p + i * 2u) / 32768.0f;
    } else if (inf.bits_per_sample == 24u) {
        for (size_t i = 0; i < n; i++) {
            uint32_t u = ((uint32_t)p[i * 3u] << 16) | ((uint32_t)p[i * 3u + 1u] << 8) | p[i * 3u + 2u];
            if (u & 0x800000u) u |= 0xFF000000u;
            out[i] = (float)(int32_t)u / 8388608.0f;
        }
    } else {
        for (size_t i = 0; i < n; i++)
            out[i] = (float)((double)(int32_t)ak_rd_u32be(p + i * 4u) / 2147483648.0);
    }
    pcm->samples = out;
    pcm->sample_rate = inf.sample_rate;
    pcm->channels = inf.channels;
    pcm->frames = inf.frames;
    if (info) *info = inf;
    return AUDIOK_OK;
}

static int aiff_encode_pcm(const audiok_pcm_t* pcm, uint8_t** out_buf, size_t* out_len)
{
    int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
    if (rc != AUDIOK_OK) return rc;
    size_t n = pcm->frames * pcm->channels;
    if (n > (SIZE_MAX - 54u) / 2u) return AUDIOK_ERR_NOMEM;
    size_t data_bytes = n * 2u;
    if (data_bytes > UINT32_MAX - 54u) return AUDIOK_ERR_LIMIT;
    uint8_t* out = (uint8_t*)malloc(54u + data_bytes);
    if (!out) return AUDIOK_ERR_NOMEM;
    memcpy(out, "FORM", 4);
    ak_wr_u32be(out + 4, (uint32_t)(46u + data_bytes));
    memcpy(out + 8, "AIFFCOMM", 8);
    ak_wr_u32be(out + 16, 18u);
    ak_wr_u16be(out + 20, (uint16_t)pcm->channels);
    ak_wr_u32be(out + 22, (uint32_t)pcm->frames);
    ak_wr_u16be(out + 26, 16u);
    aiff_write_f80(out + 28, pcm->sample_rate);
    memcpy(out + 38, "SSND", 4);
    ak_wr_u32be(out + 42, (uint32_t)(8u + data_bytes));
    ak_wr_u32be(out + 46, 0u);
    ak_wr_u32be(out + 50, 0u);
    uint8_t* dst = out + 54u;
    for (size_t i = 0; i < n; i++) {
        float s = ak_clamp_f32((double)pcm->samples[i]);
        int32_t iv = (int32_t)llround((double)s * 32767.0);
        if (iv > 32767) iv = 32767;
        if (iv < -32768) iv = -32768;
        ak_wr_u16be(dst + i * 2u, (uint16_t)(int16_t)iv);
    }
    *out_buf = out;
    *out_len = 54u + data_bytes;
    return AUDIOK_OK;
}

static uint8_t flac_crc8(const uint8_t* d, size_t n)
{
    uint8_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= d[i];
        for (int b = 0; b < 8; b++)
            c = (c & 0x80u) ? (uint8_t)(((uint32_t)c << 1) ^ 0x07u) : (uint8_t)((uint32_t)c << 1);
    }
    return c;
}

static uint16_t flac_crc16(const uint8_t* d, size_t n)
{
    uint16_t c = 0;
    for (size_t i = 0; i < n; i++) {
        c ^= (uint16_t)((uint32_t)d[i] << 8);
        for (int b = 0; b < 8; b++)
            c = (c & 0x8000u) ? (uint16_t)(((uint32_t)c << 1) ^ 0x8005u) : (uint16_t)((uint32_t)c << 1);
    }
    return c;
}

typedef struct {
    const uint8_t* data;
    size_t len;
    size_t pos;
    uint64_t buf;
    int cnt;
    int err;
} FlacBr;

static void flac_align(FlacBr* br)
{
    int drop = br->cnt & 7;
    br->cnt -= drop;
    if (br->cnt > 0)
        br->buf &= ((1ull << br->cnt) - 1ull);
    else
        br->buf = 0;
}

static uint32_t flac_bits(FlacBr* br, int n)
{
    if (n == 0) return 0;
    while (br->cnt < n) {
        if (br->pos >= br->len) { br->err = AUDIOK_ERR_FORMAT; return 0; }
        br->buf = (br->buf << 8) | br->data[br->pos++];
        br->cnt += 8;
    }
    br->cnt -= n;
    uint32_t v = (uint32_t)(br->buf >> br->cnt) & (n == 32 ? 0xFFFFFFFFu : ((1u << n) - 1u));
    return v;
}

static int32_t flac_sbits(FlacBr* br, int n)
{
    uint32_t u = flac_bits(br, n);
    if (n > 0 && n < 32 && (u & (1u << (n - 1))))
        u |= ~((1u << n) - 1u);
    return (int32_t)u;
}

static uint64_t flac_utf8(FlacBr* br)
{
    uint32_t c0 = flac_bits(br, 8);
    if (br->err != AUDIOK_OK) return 0;
    if ((c0 & 0x80u) == 0) return c0;
    int extra = 0;
    uint32_t mask = 0x3Fu;
    if ((c0 & 0xE0u) == 0xC0u) { extra = 1; mask = 0x1Fu; }
    else if ((c0 & 0xF0u) == 0xE0u) { extra = 2; mask = 0x0Fu; }
    else if ((c0 & 0xF8u) == 0xF0u) { extra = 3; mask = 0x07u; }
    else if ((c0 & 0xFCu) == 0xF8u) { extra = 4; mask = 0x03u; }
    else if ((c0 & 0xFEu) == 0xFCu) { extra = 5; mask = 0x01u; }
    else { br->err = AUDIOK_ERR_FORMAT; return 0; }
    uint64_t v = c0 & mask;
    for (int i = 0; i < extra; i++) {
        uint32_t c = flac_bits(br, 8);
        if (br->err != AUDIOK_OK || (c & 0xC0u) != 0x80u) { br->err = AUDIOK_ERR_FORMAT; return 0; }
        v = (v << 6) | (c & 0x3Fu);
    }
    return v;
}

static uint32_t flac_unary(FlacBr* br)
{
    uint32_t q = 0;
    while (flac_bits(br, 1) == 0 && br->err == AUDIOK_OK) {
        q++;
        if (q > (1u << 20)) { br->err = AUDIOK_ERR_FORMAT; return 0; }
    }
    return q;
}

static int flac_probe_internal(const uint8_t* buf, size_t len, audiok_info_t* info, size_t* audio_off)
{
    if (len < 42 || memcmp(buf, "fLaC", 4) != 0)
        return AUDIOK_ERR_FORMAT;
    size_t pos = 4;
    int got_streaminfo = 0;
    uint32_t rate = 0, ch = 0, bps = 0;
    uint64_t total_samples = 0;
    while (pos + 4u <= len) {
        uint8_t h = buf[pos];
        int last = (h & 0x80u) != 0;
        uint8_t typ = h & 0x7Fu;
        uint32_t blen = ((uint32_t)buf[pos + 1] << 16) | ((uint32_t)buf[pos + 2] << 8) | buf[pos + 3];
        pos += 4u;
        if (blen > len - pos) return AUDIOK_ERR_FORMAT;
        if (typ == 0 && blen >= 34u) {
            uint32_t rcb = ak_rd_u32be(buf + pos + 10u);
            rate = (rcb >> 12) & 0xFFFFFu;
            ch = ((rcb >> 9) & 7u) + 1u;
            bps = ((rcb >> 4) & 0x1Fu) + 1u;
            total_samples = ((uint64_t)(rcb & 0xFu) << 32) | ak_rd_u32be(buf + pos + 14u);
            got_streaminfo = 1;
        }
        pos += blen;
        if (last) break;
    }
    if (!got_streaminfo) return AUDIOK_ERR_FORMAT;
    if (rate < AUDIOK_MIN_RATE || rate > AUDIOK_MAX_RATE || ch == 0 || ch > AUDIOK_MAX_CHANNELS)
        return AUDIOK_ERR_LIMIT;
    if (total_samples > AUDIOK_MAX_FRAMES) return AUDIOK_ERR_LIMIT;
    if (info) {
        memset(info, 0, sizeof(*info));
        info->format = AUDIOK_FMT_FLAC;
        info->sample_rate = rate;
        info->channels = ch;
        info->bits_per_sample = bps;
        info->frames = (size_t)total_samples;
        info->duration_sec = (double)total_samples / (double)rate;
        info->bitrate_kbps = (total_samples > 0 && rate > 0)
            ? (uint32_t)(((double)len * 8.0 * (double)rate) / ((double)total_samples * 1000.0)) : 0u;
        info->is_lossless = 1;
    }
    if (audio_off) *audio_off = pos;
    return AUDIOK_OK;
}

static int flac_decode_residual(FlacBr* br, uint32_t n, uint32_t order, int32_t* out)
{
    uint32_t method = flac_bits(br, 2);
    if (br->err != AUDIOK_OK || method > 1u) return AUDIOK_ERR_FORMAT;
    uint32_t porder = flac_bits(br, 4);
    uint32_t nparts = 1u << porder;
    if (n == 0 || (n % nparts) != 0) return AUDIOK_ERR_FORMAT;
    uint32_t psamp = n / nparts;
    if (psamp <= order && nparts == 1u) return AUDIOK_ERR_FORMAT;
    int param_bits = (method == 0u) ? 4 : 5;
    uint32_t esc_val = (1u << param_bits) - 1u;

    uint32_t pos = order;
    for (uint32_t p = 0; p < nparts; p++) {
        uint32_t k = flac_bits(br, param_bits);
        uint32_t cnt = (p == 0) ? (psamp - order) : psamp;
        if (k == esc_val) {
            int eb = (int)flac_bits(br, 5);
            for (uint32_t i = 0; i < cnt && br->err == AUDIOK_OK; i++)
                out[pos++] = flac_sbits(br, eb);
        } else {
            for (uint32_t i = 0; i < cnt && br->err == AUDIOK_OK; i++) {
                uint32_t q = flac_unary(br);
                uint32_t r = flac_bits(br, (int)k);
                uint32_t u = (q << k) | r;
                out[pos++] = (u & 1u) ? -(int32_t)(u >> 1) - 1 : (int32_t)(u >> 1);
            }
        }
        if (br->err != AUDIOK_OK) return AUDIOK_ERR_FORMAT;
    }
    return AUDIOK_OK;
}

static int flac_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info)
{
    audiok_info_t inf = { 0 };
    size_t aoff = 0;
    int rc = flac_probe_internal(buf, len, &inf, &aoff);
    if (rc != AUDIOK_OK) return rc;
    if (inf.bits_per_sample < 4 || inf.bits_per_sample > 32) return AUDIOK_ERR_UNSUPPORTED;

    static const uint16_t bsz_tab[16] = { 0,192,576,1152,2304,4608,0,0,256,512,1024,2048,4096,8192,16384,32768 };
    static const uint32_t sr_tab[16] = { 0,88200,176400,192000,8000,16000,22050,24000,32000,44100,48000,96000,0,0,0,0 };
    static const uint8_t bps_tab[8] = { 0, 8, 12, 0, 16, 20, 24, 32 };

    size_t cap_frames = inf.frames ? inf.frames : 65536u;
    float* out = NULL;
    if (ak_alloc(cap_frames * inf.channels, sizeof(float), 0, (void**)&out) != AUDIOK_OK)
        return AUDIOK_ERR_NOMEM;
    size_t out_frames = 0;

    int32_t* sub_buf[AUDIOK_MAX_CHANNELS] = { 0 };
    for (uint32_t c = 0; c < inf.channels; c++) {
        if (ak_alloc(65536u, sizeof(int32_t), 0, (void**)&sub_buf[c]) != AUDIOK_OK) {
            for (uint32_t j = 0; j < c; j++) free(sub_buf[j]);
            free(out);
            return AUDIOK_ERR_NOMEM;
        }
    }

    FlacBr br = { buf, len, aoff, 0, 0, AUDIOK_OK };
    while (br.pos < br.len) {
        size_t frame_start = br.pos;
        uint32_t sync = flac_bits(&br, 15);
        if (br.err != AUDIOK_OK || sync != 0x7FFCu) { rc = AUDIOK_ERR_FORMAT; break; }
        (void)flac_bits(&br, 1);
        uint32_t bscode = flac_bits(&br, 4);
        uint32_t srcode = flac_bits(&br, 4);
        uint32_t chcode = flac_bits(&br, 4);
        uint32_t bpscode = flac_bits(&br, 3);
        (void)flac_bits(&br, 1);
        (void)flac_utf8(&br);
        if (br.err != AUDIOK_OK) { rc = AUDIOK_ERR_FORMAT; break; }

        uint32_t bsz = bsz_tab[bscode];
        if (bscode == 6) bsz = flac_bits(&br, 8) + 1u;
        else if (bscode == 7) bsz = flac_bits(&br, 16) + 1u;
        if (bsz == 0 || bsz > 65535u) { rc = AUDIOK_ERR_FORMAT; break; }

        uint32_t sr = sr_tab[srcode];
        if (srcode == 0) sr = inf.sample_rate;
        else if (srcode == 12) sr = flac_bits(&br, 8) * 1000u;
        else if (srcode == 13) sr = flac_bits(&br, 16);
        else if (srcode == 14) sr = flac_bits(&br, 16) * 10u;
        (void)sr;

        uint32_t ch = (chcode <= 7u) ? (chcode + 1u) : 2u;
        uint32_t bps = bpscode ? bps_tab[bpscode] : inf.bits_per_sample;
        if (ch != inf.channels || bps == 0) { rc = AUDIOK_ERR_FORMAT; break; }

        size_t hdr_end = br.pos;
        uint32_t got_crc8 = flac_bits(&br, 8);
        if (br.err != AUDIOK_OK || flac_crc8(buf + frame_start, hdr_end - frame_start) != (uint8_t)got_crc8) {
            rc = AUDIOK_ERR_FORMAT;
            break;
        }

        for (uint32_t c = 0; c < ch; c++) {
            uint32_t sbps = bps;
            if (chcode == 8u && c == 1u) sbps++;
            else if (chcode == 9u && c == 0u) sbps++;
            else if (chcode == 10u && c == 1u) sbps++;

            (void)flac_bits(&br, 1);
            uint32_t styp = flac_bits(&br, 6);
            uint32_t wasted = 0;
            if (flac_bits(&br, 1)) {
                wasted = 1u + flac_unary(&br);
                if (wasted >= sbps) { rc = AUDIOK_ERR_FORMAT; break; }
                sbps -= wasted;
            }
            if (br.err != AUDIOK_OK) { rc = AUDIOK_ERR_FORMAT; break; }
            int32_t* dst = sub_buf[c];

            if (styp == 0u) {
                int32_t v = flac_sbits(&br, (int)sbps);
                for (uint32_t i = 0; i < bsz; i++) dst[i] = v;
            } else if (styp == 1u) {
                for (uint32_t i = 0; i < bsz; i++) dst[i] = flac_sbits(&br, (int)sbps);
            } else if (styp >= 8u && styp <= 12u) {
                uint32_t ord = styp - 8u;
                for (uint32_t i = 0; i < ord; i++) dst[i] = flac_sbits(&br, (int)sbps);
                rc = flac_decode_residual(&br, bsz, ord, dst);
                if (rc != AUDIOK_OK) break;
                if (ord == 1u) {
                    for (uint32_t i = 1u; i < bsz; i++)
                        dst[i] = (int32_t)((int64_t)dst[i - 1u] + dst[i]);
                } else if (ord == 2u) {
                    for (uint32_t i = 2u; i < bsz; i++)
                        dst[i] = (int32_t)(2ll * dst[i - 1u] - dst[i - 2u] + dst[i]);
                } else if (ord == 3u) {
                    for (uint32_t i = 3u; i < bsz; i++)
                        dst[i] = (int32_t)(3ll * dst[i - 1u] - 3ll * dst[i - 2u] + dst[i - 3u] + dst[i]);
                } else if (ord == 4u) {
                    for (uint32_t i = 4u; i < bsz; i++)
                        dst[i] = (int32_t)(4ll * dst[i - 1u] - 6ll * dst[i - 2u] + 4ll * dst[i - 3u] - dst[i - 4u] + dst[i]);
                }
            } else if (styp >= 32u) {
                uint32_t ord = (styp - 32u) + 1u;
                for (uint32_t i = 0; i < ord; i++) dst[i] = flac_sbits(&br, (int)sbps);
                uint32_t qprec = flac_bits(&br, 4) + 1u;
                int32_t shift = flac_sbits(&br, 5);
                if (shift < 0) { rc = AUDIOK_ERR_FORMAT; break; }
                int32_t coefs[32];
                for (uint32_t j = 0; j < ord; j++) coefs[j] = flac_sbits(&br, (int)qprec);
                if (br.err != AUDIOK_OK) { rc = AUDIOK_ERR_FORMAT; break; }
                rc = flac_decode_residual(&br, bsz, ord, dst);
                if (rc != AUDIOK_OK) break;
                for (uint32_t i = ord; i < bsz; i++) {
                    int64_t sum = 0;
                    for (uint32_t j = 0; j < ord; j++)
                        sum += (int64_t)coefs[j] * (int64_t)dst[i - 1u - j];
                    dst[i] = (int32_t)((sum >> shift) + dst[i]);
                }
            } else {
                rc = AUDIOK_ERR_FORMAT;
                break;
            }
            if (wasted > 0) {
                for (uint32_t i = 0; i < bsz; i++)
                    dst[i] = (int32_t)((uint32_t)dst[i] << wasted);
            }
        }
        if (rc != AUDIOK_OK) break;
        flac_align(&br);
        size_t body_end = br.pos;
        uint32_t got_crc16 = flac_bits(&br, 16);
        if (br.err != AUDIOK_OK || flac_crc16(buf + frame_start, body_end - frame_start) != (uint16_t)got_crc16) {
            rc = AUDIOK_ERR_FORMAT;
            break;
        }

        if (chcode == 8u) {
            for (uint32_t i = 0; i < bsz; i++) sub_buf[1][i] = sub_buf[0][i] - sub_buf[1][i];
        } else if (chcode == 9u) {
            for (uint32_t i = 0; i < bsz; i++) sub_buf[0][i] = sub_buf[0][i] + sub_buf[1][i];
        } else if (chcode == 10u) {
            for (uint32_t i = 0; i < bsz; i++) {
                int64_t mid = sub_buf[0][i];
                int64_t side = sub_buf[1][i];
                mid = (mid << 1) | (side & 1);
                sub_buf[0][i] = (int32_t)((mid + side) >> 1);
                sub_buf[1][i] = (int32_t)((mid - side) >> 1);
            }
        }

        if (out_frames + bsz > cap_frames) {
            size_t nc = cap_frames * 2u;
            while (nc < out_frames + bsz) nc *= 2u;
            if (nc > AUDIOK_MAX_FRAMES || nc > SIZE_MAX / ch / sizeof(float)) { rc = AUDIOK_ERR_LIMIT; break; }
            size_t new_sz = nc * ch * sizeof(float);
            float* p = (float*)realloc(out, new_sz);
            if (!p) { rc = AUDIOK_ERR_NOMEM; break; }
            out = p;
            cap_frames = nc;
        }
        double scale = 1.0 / (double)(1ull << (bps - 1u));
        for (uint32_t i = 0; i < bsz; i++) {
            for (uint32_t c = 0; c < ch; c++)
                out[(out_frames + i) * ch + c] = (float)((double)sub_buf[c][i] * scale);
        }
        out_frames += bsz;
    }

    for (uint32_t c = 0; c < inf.channels; c++) free(sub_buf[c]);
    if (rc != AUDIOK_OK) {
        free(out);
        return rc;
    }
    pcm->samples = out;
    pcm->sample_rate = inf.sample_rate;
    pcm->channels = inf.channels;
    pcm->frames = out_frames;
    if (info) {
        *info = inf;
        info->frames = out_frames;
        info->duration_sec = (double)out_frames / (double)inf.sample_rate;
    }
    return AUDIOK_OK;
}

typedef struct {
    AkBuf* b;
    uint64_t buf;
    int cnt;
    int err;
} FlacBw;

static void flac_put_bits(FlacBw* bw, uint32_t v, int n)
{
    if (bw->err != AUDIOK_OK || n <= 0) return;
    bw->buf = (bw->buf << n) | ((uint64_t)v & (n == 32 ? 0xFFFFFFFFull : ((1ull << n) - 1ull)));
    bw->cnt += n;
    while (bw->cnt >= 8) {
        bw->cnt -= 8;
        if (akbuf_u8(bw->b, (uint8_t)((bw->buf >> bw->cnt) & 0xFFu)) != AUDIOK_OK) {
            bw->err = AUDIOK_ERR_NOMEM;
            return;
        }
    }
}

static void flac_put_sbits(FlacBw* bw, int32_t v, int n)
{
    flac_put_bits(bw, (uint32_t)v, n);
}

static void flac_put_utf8(FlacBw* bw, uint32_t v)
{
    if (v < 0x80u) {
        flac_put_bits(bw, v, 8);
    } else if (v < 0x800u) {
        flac_put_bits(bw, 0xC0u | (v >> 6), 8);
        flac_put_bits(bw, 0x80u | (v & 0x3Fu), 8);
    } else if (v < 0x10000u) {
        flac_put_bits(bw, 0xE0u | (v >> 12), 8);
        flac_put_bits(bw, 0x80u | ((v >> 6) & 0x3Fu), 8);
        flac_put_bits(bw, 0x80u | (v & 0x3Fu), 8);
    } else {
        flac_put_bits(bw, 0xF0u | (v >> 18), 8);
        flac_put_bits(bw, 0x80u | ((v >> 12) & 0x3Fu), 8);
        flac_put_bits(bw, 0x80u | ((v >> 6) & 0x3Fu), 8);
        flac_put_bits(bw, 0x80u | (v & 0x3Fu), 8);
    }
}

static void flac_put_align(FlacBw* bw)
{
    if (bw->cnt > 0) flac_put_bits(bw, 0, 8 - bw->cnt);
}

static int flac_encode_pcm(const audiok_pcm_t* pcm, uint8_t** out_buf, size_t* out_len)
{
    int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
    if (rc != AUDIOK_OK) return rc;

    static const uint32_t sr_codes[12][2] = {
        {88200,1},{176400,2},{192000,3},{8000,4},{16000,5},{22050,6},
        {24000,7},{32000,8},{44100,9},{48000,10},{96000,11},{0,0}
    };
    uint32_t sr_code = 13u;
    for (int i = 0; i < 11; i++) {
        if (sr_codes[i][0] == pcm->sample_rate) { sr_code = sr_codes[i][1]; break; }
    }
    if (sr_code == 13u && pcm->sample_rate > 65535u)
        return AUDIOK_ERR_UNSUPPORTED;

    AkBuf out = { 0 };
    rc = akbuf_append(&out, "fLaC", 4);
    uint8_t si[38] = { 0 };
    si[0] = 0x80u;
    si[3] = 34u;
    ak_wr_u16be(si + 4, 4096u);
    ak_wr_u16be(si + 6, 4096u);
    uint32_t rcb = ((pcm->sample_rate & 0xFFFFFu) << 12)
        | (((pcm->channels - 1u) & 7u) << 9)
        | (15u << 4)
        | (uint32_t)((pcm->frames >> 32) & 0xFu);
    ak_wr_u32be(si + 14, rcb);
    ak_wr_u32be(si + 18, (uint32_t)(pcm->frames & 0xFFFFFFFFu));
    if (rc == AUDIOK_OK) rc = akbuf_append(&out, si, 38u);
    if (rc != AUDIOK_OK) { free(out.data); return rc; }

    int32_t sub[AUDIOK_MAX_CHANNELS][4096];
    int32_t res[5][4096];
    uint32_t frame_idx = 0;
    size_t pos = 0;
    FlacBw bw = { &out, 0, 0, AUDIOK_OK };

    while (pos < pcm->frames && bw.err == AUDIOK_OK) {
        uint32_t bsz = (pcm->frames - pos > 4096u) ? 4096u : (uint32_t)(pcm->frames - pos);
        for (uint32_t i = 0; i < bsz; i++) {
            for (uint32_t c = 0; c < pcm->channels; c++) {
                float s = ak_clamp_f32((double)pcm->samples[(pos + i) * pcm->channels + c]);
                int32_t iv = (int32_t)llround((double)s * 32767.0);
                if (iv > 32767) iv = 32767;
                if (iv < -32768) iv = -32768;
                sub[c][i] = iv;
            }
        }

        size_t fstart = out.len;
        flac_put_bits(&bw, 0x3FFEu, 14);
        flac_put_bits(&bw, 0u, 1);
        flac_put_bits(&bw, 0u, 1);
        uint32_t bscode = (bsz == 4096u) ? 12u : ((bsz <= 256u) ? 6u : 7u);
        flac_put_bits(&bw, bscode, 4);
        flac_put_bits(&bw, sr_code, 4);
        flac_put_bits(&bw, pcm->channels - 1u, 4);
        flac_put_bits(&bw, 4u, 3);
        flac_put_bits(&bw, 0u, 1);
        flac_put_utf8(&bw, frame_idx++);
        if (bscode == 6u) flac_put_bits(&bw, bsz - 1u, 8);
        else if (bscode == 7u) flac_put_bits(&bw, bsz - 1u, 16);
        if (sr_code == 13u) flac_put_bits(&bw, pcm->sample_rate, 16);
        uint8_t crc8 = flac_crc8(out.data + fstart, out.len - fstart);
        flac_put_bits(&bw, crc8, 8);

        for (uint32_t c = 0; c < pcm->channels && bw.err == AUDIOK_OK; c++) {
            const int32_t* s = sub[c];
            uint32_t best_ord = 0;
            uint32_t best_k = 0;
            uint64_t best_bits = UINT64_MAX;
            for (uint32_t ord = 0; ord <= 4u; ord++) {
                if (ord >= bsz) break;
                uint64_t abs_sum = 0;
                int32_t* rd = res[ord];
                if (ord == 0u) {
                    for (uint32_t i = 0; i < bsz; i++) {
                        int32_t r = s[i];
                        rd[i] = r;
                        abs_sum += (uint64_t)(r < 0 ? -(int64_t)r : (int64_t)r);
                    }
                } else if (ord == 1u) {
                    for (uint32_t i = 1u; i < bsz; i++) {
                        int32_t r = (int32_t)((int64_t)s[i] - s[i - 1u]);
                        rd[i] = r;
                        abs_sum += (uint64_t)(r < 0 ? -(int64_t)r : (int64_t)r);
                    }
                } else if (ord == 2u) {
                    for (uint32_t i = 2u; i < bsz; i++) {
                        int32_t r = (int32_t)((int64_t)s[i] - (2ll * s[i - 1u] - s[i - 2u]));
                        rd[i] = r;
                        abs_sum += (uint64_t)(r < 0 ? -(int64_t)r : (int64_t)r);
                    }
                } else if (ord == 3u) {
                    for (uint32_t i = 3u; i < bsz; i++) {
                        int32_t r = (int32_t)((int64_t)s[i] - (3ll * s[i - 1u] - 3ll * s[i - 2u] + s[i - 3u]));
                        rd[i] = r;
                        abs_sum += (uint64_t)(r < 0 ? -(int64_t)r : (int64_t)r);
                    }
                } else {
                    for (uint32_t i = 4u; i < bsz; i++) {
                        int32_t r = (int32_t)((int64_t)s[i] - (4ll * s[i - 1u] - 6ll * s[i - 2u] + 4ll * s[i - 3u] - s[i - 4u]));
                        rd[i] = r;
                        abs_sum += (uint64_t)(r < 0 ? -(int64_t)r : (int64_t)r);
                    }
                }
                uint32_t cnt = bsz - ord;
                uint64_t mean = abs_sum / (cnt ? cnt : 1u);
                uint32_t k = 0;
                while (k < 14u && (1ull << k) < mean) k++;
                uint64_t est = (uint64_t)ord * 16u;
                for (uint32_t i = ord; i < bsz; i++) {
                    int32_t r = res[ord][i];
                    uint32_t u = (r < 0) ? ((uint32_t)(-(int64_t)r - 1) << 1) | 1u : ((uint32_t)r << 1);
                    est += (u >> k) + 1u + k;
                }
                if (est < best_bits) {
                    best_bits = est;
                    best_ord = ord;
                    best_k = k;
                }
            }
            if ((uint64_t)bsz * 16u + 16u <= best_bits) {
                flac_put_bits(&bw, 0u, 1);
                flac_put_bits(&bw, 1u, 6);
                flac_put_bits(&bw, 0u, 1);
                for (uint32_t i = 0; i < bsz; i++)
                    flac_put_sbits(&bw, s[i], 16);
            } else {
                flac_put_bits(&bw, 0u, 1);
                flac_put_bits(&bw, 8u + best_ord, 6);
                flac_put_bits(&bw, 0u, 1);
                for (uint32_t i = 0; i < best_ord; i++)
                    flac_put_sbits(&bw, s[i], 16);
                flac_put_bits(&bw, 0u, 2);
                flac_put_bits(&bw, 0u, 4);
                uint32_t esc = 14u;
                uint64_t worst_q = 0;
                for (uint32_t i = best_ord; i < bsz; i++) {
                    int32_t r = res[best_ord][i];
                    uint32_t u = (r < 0) ? ((uint32_t)(-(int64_t)r - 1) << 1) | 1u : ((uint32_t)r << 1);
                    if ((u >> best_k) > worst_q) worst_q = (u >> best_k);
                }
                if (worst_q > 4096u) {
                    flac_put_bits(&bw, esc + 1u, 4);
                    flac_put_bits(&bw, 24u, 5);
                    for (uint32_t i = best_ord; i < bsz; i++)
                        flac_put_sbits(&bw, res[best_ord][i], 24);
                } else {
                    flac_put_bits(&bw, best_k, 4);
                    for (uint32_t i = best_ord; i < bsz; i++) {
                        int32_t r = res[best_ord][i];
                        uint32_t u = (r < 0) ? ((uint32_t)(-(int64_t)r - 1) << 1) | 1u : ((uint32_t)r << 1);
                        uint32_t q = u >> best_k;
                        while (q--) flac_put_bits(&bw, 0u, 1);
                        flac_put_bits(&bw, 1u, 1);
                        flac_put_bits(&bw, u & ((1u << best_k) - 1u), (int)best_k);
                    }
                }
            }
        }
        flac_put_align(&bw);
        uint16_t crc16 = flac_crc16(out.data + fstart, out.len - fstart);
        flac_put_bits(&bw, crc16, 16);
        pos += bsz;
    }
    if (bw.err != AUDIOK_OK) {
        free(out.data);
        return bw.err;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return AUDIOK_OK;
}

typedef struct OpusEncoder OpusEncoder;
typedef struct OpusDecoder OpusDecoder;

typedef struct {
    int loaded;
    void* dl;
    OpusEncoder* (*enc_create)(int32_t fs, int ch, int app, int* err);
    void (*enc_destroy)(OpusEncoder*);
    int32_t (*enc_float)(OpusEncoder*, const float* pcm, int frame_size, unsigned char* data, int32_t max_bytes);
    int (*enc_ctl)(OpusEncoder*, int req, ...);
    OpusDecoder* (*dec_create)(int32_t fs, int ch, int* err);
    void (*dec_destroy)(OpusDecoder*);
    int (*dec_float)(OpusDecoder*, const unsigned char* data, int32_t len, float* pcm, int frame_size, int decode_fec);
} AkOpusApi;

static AkOpusApi g_opus_api;

static void codec_load_sym(void* dl, const char* sym, void* dst)
{
    void* p = dlsym(dl, sym);
    memcpy(dst, &p, sizeof(p));
}

static int load_opus_api(AkOpusApi* api)
{
    if (g_opus_api.loaded == 1) {
        *api = g_opus_api;
        return 0;
    }
    if (g_opus_api.loaded == -1)
        return -1;
    static const char* const cands[] = {
#if defined(__APPLE__)
        "/opt/homebrew/opt/opus/lib/libopus.0.dylib",
        "/opt/homebrew/lib/libopus.0.dylib",
        "/usr/local/lib/libopus.0.dylib",
        "libopus.0.dylib",
#else
        "libopus.so.0",
        "libopus.so",
#endif
        NULL
    };
    void* dl = NULL;
    for (int i = 0; cands[i]; i++) {
        dl = dlopen(cands[i], RTLD_LAZY);
        if (dl) break;
    }
    if (!dl) {
        g_opus_api.loaded = -1;
        return -1;
    }
    g_opus_api.dl = dl;
    codec_load_sym(dl, "opus_encoder_create", &g_opus_api.enc_create);
    codec_load_sym(dl, "opus_encoder_destroy", &g_opus_api.enc_destroy);
    codec_load_sym(dl, "opus_encode_float", &g_opus_api.enc_float);
    codec_load_sym(dl, "opus_encoder_ctl", &g_opus_api.enc_ctl);
    codec_load_sym(dl, "opus_decoder_create", &g_opus_api.dec_create);
    codec_load_sym(dl, "opus_decoder_destroy", &g_opus_api.dec_destroy);
    codec_load_sym(dl, "opus_decode_float", &g_opus_api.dec_float);
    if (!g_opus_api.enc_create || !g_opus_api.enc_destroy || !g_opus_api.enc_float
        || !g_opus_api.dec_create || !g_opus_api.dec_destroy || !g_opus_api.dec_float) {
        dlclose(dl);
        g_opus_api.loaded = -1;
        return -1;
    }
    g_opus_api.loaded = 1;
    *api = g_opus_api;
    return 0;
}

int audiok_has_opus(void)
{
    AkOpusApi api;
    return load_opus_api(&api) == 0;
}

static uint32_t ogg_crc32(const uint8_t* d, size_t n)
{
    uint32_t crc = 0;
    for (size_t i = 0; i < n; i++) {
        crc ^= (uint32_t)d[i] << 24;
        for (int b = 0; b < 8; b++)
            crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    }
    return crc;
}

static int ogg_write_page(AkBuf* out, uint8_t htype, uint64_t granule, uint32_t serial,
                          uint32_t seq, const uint8_t* data, size_t len)
{
    size_t nseg = (len / 255u) + 1u;
    if (nseg > 255u) return AUDIOK_ERR_LIMIT;
    size_t hdr_sz = 27u + nseg;
    size_t start = out->len;
    uint8_t hdr[27 + 255];
    memset(hdr, 0, hdr_sz);
    memcpy(hdr, "OggS", 4);
    hdr[4] = 0;
    hdr[5] = htype;
    ak_wr_u32le(hdr + 6, (uint32_t)(granule & 0xFFFFFFFFu));
    ak_wr_u32le(hdr + 10, (uint32_t)(granule >> 32));
    ak_wr_u32le(hdr + 14, serial);
    ak_wr_u32le(hdr + 18, seq);
    hdr[26] = (uint8_t)nseg;
    size_t rem = len;
    for (size_t i = 0; i < nseg - 1u; i++) {
        hdr[27 + i] = 255u;
        rem -= 255u;
    }
    hdr[27 + nseg - 1u] = (uint8_t)rem;
    if (akbuf_append(out, hdr, hdr_sz) != AUDIOK_OK || akbuf_append(out, data, len) != AUDIOK_OK)
        return AUDIOK_ERR_NOMEM;
    uint32_t crc = ogg_crc32(out->data + start, out->len - start);
    ak_wr_u32le(out->data + start + 22u, crc);
    return AUDIOK_OK;
}

int audiok_opus_probe(const uint8_t* buf, size_t len, audiok_info_t* info)
{
    if (len < 47 || memcmp(buf, "OggS", 4) != 0)
        return AUDIOK_ERR_FORMAT;
    uint8_t nseg = buf[26];
    if (27u + nseg + 19u > len) return AUDIOK_ERR_FORMAT;
    const uint8_t* head = buf + 27u + nseg;
    if (memcmp(head, "OpusHead", 8) != 0 || head[8] != 1u)
        return AUDIOK_ERR_FORMAT;
    uint8_t ch = head[9];
    uint16_t preskip = ak_rd_u16le(head + 10);
    uint32_t orig_sr = ak_rd_u32le(head + 12);
    if (ch == 0 || ch > AUDIOK_MAX_CHANNELS) return AUDIOK_ERR_FORMAT;

    uint64_t last_granule = 0;
    size_t pos = 0;
    while (pos + 27u <= len && memcmp(buf + pos, "OggS", 4) == 0) {
        uint8_t ns = buf[pos + 26u];
        if (pos + 27u + ns > len) break;
        size_t pay = 0;
        for (uint8_t i = 0; i < ns; i++) pay += buf[pos + 27u + i];
        uint64_t g = (uint64_t)ak_rd_u32le(buf + pos + 6u)
            | ((uint64_t)ak_rd_u32le(buf + pos + 10u) << 32);
        if (g != UINT64_MAX && g > last_granule) last_granule = g;
        if (pos + 27u + ns + pay > len) break;
        pos += 27u + ns + pay;
    }
    size_t frames = (last_granule > preskip) ? (size_t)(last_granule - preskip) : 0u;
    if (info) {
        memset(info, 0, sizeof(*info));
        info->format = AUDIOK_FMT_OPUS;
        info->sample_rate = orig_sr >= AUDIOK_MIN_RATE && orig_sr <= AUDIOK_MAX_RATE ? orig_sr : 48000u;
        info->channels = ch;
        info->bits_per_sample = 32;
        info->frames = frames;
        info->duration_sec = (double)frames / 48000.0;
        info->bitrate_kbps = (frames > 0) ? (uint32_t)(((double)len * 8.0 * 48000.0) / ((double)frames * 1000.0)) : 0u;
        info->is_lossless = 0;
    }
    return AUDIOK_OK;
}

int audiok_opus_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info)
{
    audiok_info_t inf = { 0 };
    int rc = audiok_opus_probe(buf, len, &inf);
    if (rc != AUDIOK_OK) return rc;
    AkOpusApi api;
    if (load_opus_api(&api) != 0)
        return AUDIOK_ERR_UNSUPPORTED;

    uint32_t ch = inf.channels;
    uint16_t preskip = ak_rd_u16le(buf + 27u + buf[26] + 10u);
    int err = 0;
    OpusDecoder* dec = api.dec_create(48000, (int)ch, &err);
    if (!dec || err != 0) {
        if (dec) api.dec_destroy(dec);
        return AUDIOK_ERR_DEVICE;
    }

    size_t cap = (inf.frames ? inf.frames : 48000u) + preskip + 5760u;
    float* out = NULL;
    if (ak_alloc(cap * ch, sizeof(float), 0, (void**)&out) != AUDIOK_OK) {
        api.dec_destroy(dec);
        return AUDIOK_ERR_NOMEM;
    }
    size_t total = 0;
    size_t pkt_idx = 0;
    uint8_t* pkt_acc = NULL;
    size_t pkt_len = 0;
    size_t pkt_cap = 0;
    size_t pos = 0;
    rc = AUDIOK_OK;

    while (pos + 27u <= len && memcmp(buf + pos, "OggS", 4) == 0) {
        uint8_t ns = buf[pos + 26u];
        if (pos + 27u + ns > len) break;
        const uint8_t* segs = buf + pos + 27u;
        size_t pay_off = pos + 27u + ns;
        size_t pay_total = 0;
        for (uint8_t i = 0; i < ns; i++) pay_total += segs[i];
        if (pay_off + pay_total > len) break;

        size_t pcur = pay_off;
        for (uint8_t i = 0; i < ns; i++) {
            uint8_t s = segs[i];
            if (pkt_len + s > pkt_cap) {
                size_t nc = pkt_cap ? pkt_cap * 2u : 4096u;
                while (nc < pkt_len + s) nc *= 2u;
                uint8_t* p = (uint8_t*)realloc(pkt_acc, nc);
                if (!p) { rc = AUDIOK_ERR_NOMEM; break; }
                pkt_acc = p;
                pkt_cap = nc;
            }
            memcpy(pkt_acc + pkt_len, buf + pcur, s);
            pkt_len += s;
            pcur += s;
            if (s < 255u) {
                if (pkt_idx >= 2u && pkt_len > 0) {
                    if (total + 5760u > cap) {
                        size_t nc = cap * 2u;
                        if (nc > AUDIOK_MAX_FRAMES || nc > SIZE_MAX / ch / sizeof(float)) { rc = AUDIOK_ERR_LIMIT; break; }
                        size_t new_sz = nc * ch * sizeof(float);
                        float* np = (float*)realloc(out, new_sz);
                        if (!np) { rc = AUDIOK_ERR_NOMEM; break; }
                        out = np;
                        cap = nc;
                    }
                    int nf = api.dec_float(dec, pkt_acc, (int32_t)pkt_len, out + total * ch, 5760, 0);
                    if (nf > 0) total += (size_t)nf;
                }
                pkt_idx++;
                pkt_len = 0;
            }
        }
        if (rc != AUDIOK_OK) break;
        pos = pay_off + pay_total;
    }
    free(pkt_acc);
    api.dec_destroy(dec);
    if (rc != AUDIOK_OK) { free(out); return rc; }

    if (total > preskip) {
        size_t keep = total - preskip;
        if (inf.frames > 0 && keep > inf.frames) keep = inf.frames;
        memmove(out, out + (size_t)preskip * ch, keep * ch * sizeof(float));
        total = keep;
    } else {
        total = 0;
    }
    pcm->samples = out;
    pcm->sample_rate = 48000u;
    pcm->channels = ch;
    pcm->frames = total;
    if (info) {
        *info = inf;
        info->sample_rate = 48000u;
        info->frames = total;
        info->duration_sec = (double)total / 48000.0;
    }
    return AUDIOK_OK;
}

int audiok_opus_encode(const audiok_pcm_t* pcm, const audiok_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len)
{
    int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
    if (rc != AUDIOK_OK) return rc;
    if (pcm->channels > 2u) return AUDIOK_ERR_UNSUPPORTED;
    AkOpusApi api;
    if (load_opus_api(&api) != 0)
        return AUDIOK_ERR_UNSUPPORTED;

    audiok_pcm_t rs48 = { 0 };
    const audiok_pcm_t* src = pcm;
    int need_free = 0;
    if (pcm->sample_rate != 48000u) {
        rc = audiok_resample_oneshot(pcm, 48000u, NULL, &rs48);
        if (rc != AUDIOK_OK) return rc;
        src = &rs48;
        need_free = 1;
    }

    int err = 0;
    OpusEncoder* enc = api.enc_create(48000, (int)src->channels, 2049, &err);
    if (!enc || err != 0) {
        if (enc) api.enc_destroy(enc);
        if (need_free) audiok_pcm_free(&rs48);
        return AUDIOK_ERR_DEVICE;
    }
    if (opts && opts->bitrate_kbps >= 6 && opts->bitrate_kbps <= 510 && api.enc_ctl)
        api.enc_ctl(enc, 4002, opts->bitrate_kbps * 1000);

    uint16_t preskip = 312u;
    AkBuf out = { 0 };
    uint32_t serial = 0x44594E41u;
    uint32_t seq = 0;

    uint8_t head[19];
    memcpy(head, "OpusHead", 8);
    head[8] = 1;
    head[9] = (uint8_t)src->channels;
    ak_wr_u16le(head + 10, preskip);
    ak_wr_u32le(head + 12, pcm->sample_rate);
    ak_wr_u16le(head + 16, 0);
    head[18] = 0;
    rc = ogg_write_page(&out, 2u, 0u, serial, seq++, head, 19u);

    static const uint8_t tags[16] = { 'O','p','u','s','T','a','g','s', 0,0,0,0, 0,0,0,0 };
    if (rc == AUDIOK_OK) rc = ogg_write_page(&out, 0u, 0u, serial, seq++, tags, 16u);

    float frame[960 * 2];
    uint8_t pkt[4096];
    size_t pos = 0;
    uint64_t gran = preskip;
    while (pos < src->frames && rc == AUDIOK_OK) {
        uint32_t n = (src->frames - pos >= 960u) ? 960u : (uint32_t)(src->frames - pos);
        memset(frame, 0, sizeof(frame));
        memcpy(frame, src->samples + pos * src->channels, (size_t)n * src->channels * sizeof(float));
        int32_t plen = api.enc_float(enc, frame, 960, pkt, sizeof(pkt));
        if (plen < 0) { rc = AUDIOK_ERR_FORMAT; break; }
        gran += n;
        int eos = (pos + n >= src->frames);
        rc = ogg_write_page(&out, eos ? 4u : 0u, gran, serial, seq++, pkt, (size_t)plen);
        pos += n;
    }

    api.enc_destroy(enc);
    if (need_free) audiok_pcm_free(&rs48);
    if (rc != AUDIOK_OK) { free(out.data); return rc; }
    *out_buf = out.data;
    *out_len = out.len;
    return AUDIOK_OK;
}

int audiok_probe(const uint8_t* buf, size_t len, audiok_info_t* info)
{
    if (!buf || !info || len < 4) return AUDIOK_ERR_INVAL;
    audiok_format_t fmt = audiok_detect(buf, len);
    switch (fmt) {
    case AUDIOK_FMT_WAV:  return wav_probe_internal(buf, len, info, NULL, NULL, NULL);
    case AUDIOK_FMT_AIFF: return aiff_probe_internal(buf, len, info, NULL, NULL);
    case AUDIOK_FMT_FLAC: return flac_probe_internal(buf, len, info, NULL);
    case AUDIOK_FMT_MP3:  return audiok_mp3_probe(buf, len, info);
    case AUDIOK_FMT_OPUS: return audiok_opus_probe(buf, len, info);
    case AUDIOK_FMT_RAW_F32:
    case AUDIOK_FMT_RAW_S16:
    case AUDIOK_FMT_UNKNOWN:
    default:              return AUDIOK_ERR_FORMAT;
    }
}

int audiok_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm_out, audiok_info_t* info_out)
{
    if (!buf || !pcm_out || len < 4) return AUDIOK_ERR_INVAL;
    memset(pcm_out, 0, sizeof(*pcm_out));
    audiok_format_t fmt = audiok_detect(buf, len);
    switch (fmt) {
    case AUDIOK_FMT_WAV:  return wav_decode_img(buf, len, pcm_out, info_out);
    case AUDIOK_FMT_AIFF: return aiff_decode(buf, len, pcm_out, info_out);
    case AUDIOK_FMT_FLAC: return flac_decode(buf, len, pcm_out, info_out);
    case AUDIOK_FMT_MP3:  return audiok_mp3_decode(buf, len, pcm_out, info_out);
    case AUDIOK_FMT_OPUS: return audiok_opus_decode(buf, len, pcm_out, info_out);
    case AUDIOK_FMT_RAW_F32:
    case AUDIOK_FMT_RAW_S16:
    case AUDIOK_FMT_UNKNOWN:
    default:              return AUDIOK_ERR_FORMAT;
    }
}

int audiok_encode(const audiok_pcm_t* pcm, audiok_format_t fmt, const audiok_encode_opts_t* opts,
                  uint8_t** out_buf, size_t* out_len)
{
    if (!pcm || !pcm->samples || !out_buf || !out_len) return AUDIOK_ERR_INVAL;
    *out_buf = NULL;
    *out_len = 0;
    switch (fmt) {
    case AUDIOK_FMT_WAV:  return wav_encode_pcm(pcm, opts, out_buf, out_len);
    case AUDIOK_FMT_AIFF: return aiff_encode_pcm(pcm, out_buf, out_len);
    case AUDIOK_FMT_FLAC: return flac_encode_pcm(pcm, out_buf, out_len);
    case AUDIOK_FMT_MP3:  return audiok_mp3_encode(pcm, opts, out_buf, out_len);
    case AUDIOK_FMT_OPUS: return audiok_opus_encode(pcm, opts, out_buf, out_len);
    case AUDIOK_FMT_RAW_F32: {
        int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
        if (rc != AUDIOK_OK) return rc;
        size_t bytes = pcm->frames * pcm->channels * sizeof(float);
        uint8_t* raw = (uint8_t*)malloc(bytes ? bytes : 1u);
        if (!raw) return AUDIOK_ERR_NOMEM;
        if (bytes) memcpy(raw, pcm->samples, bytes);
        *out_buf = raw;
        *out_len = bytes;
        return AUDIOK_OK;
    }
    case AUDIOK_FMT_RAW_S16: {
        int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
        if (rc != AUDIOK_OK) return rc;
        size_t n = pcm->frames * pcm->channels;
        if (n > SIZE_MAX / 2u) return AUDIOK_ERR_NOMEM;
        uint8_t* raw = (uint8_t*)calloc(n ? n : 1u, 2u);
        if (!raw) return AUDIOK_ERR_NOMEM;
        for (size_t i = 0; i < n; i++) {
            float s = ak_clamp_f32((double)pcm->samples[i]);
            int32_t iv = (int32_t)llround((double)s * 32767.0);
            ak_wr_u16le(raw + i * 2u, (uint16_t)(int16_t)iv);
        }
        *out_buf = raw;
        *out_len = n * 2u;
        return AUDIOK_OK;
    }
    case AUDIOK_FMT_UNKNOWN:
    default:
        return AUDIOK_ERR_UNSUPPORTED;
    }
}
