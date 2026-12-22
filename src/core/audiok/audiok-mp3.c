#include "audiok-int.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const uint16_t mp3_bitrate_mpeg1[15] = {
    0, 32, 40, 48, 56, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320
};

static const uint16_t mp3_bitrate_mpeg2[15] = {
    0, 8, 16, 24, 32, 40, 48, 56, 64, 80, 96, 112, 128, 144, 160
};

static const uint32_t mp3_sr_tab[4][3] = {
    { 11025, 12000,  8000 },
    {     0,     0,     0 },
    { 22050, 24000, 16000 },
    { 44100, 48000, 32000 }
};

static const uint16_t sf_band_l1[3][23] = {
    { 0,4,8,12,16,20,24,30,36,44,52,62,74,90,110,134,162,196,238,288,342,418,576 },
    { 0,4,8,12,16,20,24,30,36,42,50,60,72,88,106,128,156,190,230,276,330,384,576 },
    { 0,4,8,12,16,20,24,30,36,44,54,66,82,102,126,156,194,240,296,364,448,550,576 }
};

typedef struct {
    int version_id;
    int layer;
    int crc;
    int bitrate_kbps;
    uint32_t sample_rate;
    int padding;
    int mode;
    int mode_ext;
    uint32_t channels;
    uint32_t samples_per_frame;
    size_t frame_bytes;
} Mp3FrameHdr;

static int parse_mp3_hdr(const uint8_t p[4], Mp3FrameHdr* h)
{
    if (p[0] != 0xFFu || (p[1] & 0xE0u) != 0xE0u)
        return 0;
    int ver = (p[1] >> 3) & 3;
    int lay = (p[1] >> 1) & 3;
    if (ver == 1 || lay != 1)
        return 0;
    int br_idx = (p[2] >> 4) & 15;
    int sr_idx = (p[2] >> 2) & 3;
    if (br_idx == 0 || br_idx == 15 || sr_idx == 3)
        return 0;
    uint32_t sr = mp3_sr_tab[ver][sr_idx];
    if (sr == 0)
        return 0;
    int br = (ver == 3) ? mp3_bitrate_mpeg1[br_idx] : mp3_bitrate_mpeg2[br_idx];
    int pad = (p[2] >> 1) & 1;
    int mode = (p[3] >> 6) & 3;
    uint32_t spf = (ver == 3) ? 1152u : 576u;
    size_t fbytes = (size_t)(((ver == 3 ? 144000ull : 72000ull) * (uint64_t)br) / sr) + (size_t)pad;
    if (fbytes < 4u) return 0;

    h->version_id = ver;
    h->layer = lay;
    h->crc = ((p[1] & 1u) == 0);
    h->bitrate_kbps = br;
    h->sample_rate = sr;
    h->padding = pad;
    h->mode = mode;
    h->mode_ext = (p[3] >> 4) & 3;
    h->channels = (mode == 3) ? 1u : 2u;
    h->samples_per_frame = spf;
    h->frame_bytes = fbytes;
    return 1;
}

static size_t skip_id3v2(const uint8_t* buf, size_t len)
{
    if (len >= 10u && memcmp(buf, "ID3", 3) == 0) {
        uint32_t sz = ((uint32_t)(buf[6] & 0x7Fu) << 21)
            | ((uint32_t)(buf[7] & 0x7Fu) << 14)
            | ((uint32_t)(buf[8] & 0x7Fu) << 7)
            | (uint32_t)(buf[9] & 0x7Fu);
        size_t tot = 10u + (size_t)sz;
        if (tot <= len) return tot;
    }
    return 0;
}

int audiok_mp3_probe(const uint8_t* buf, size_t len, audiok_info_t* info)
{
    if (!buf || !info || len < 4) return AUDIOK_ERR_INVAL;
    size_t start = skip_id3v2(buf, len);
    size_t end = len;
    if (end >= start + 128u && memcmp(buf + end - 128u, "TAG", 3) == 0)
        end -= 128u;

    Mp3FrameHdr first = { 0 };
    int found = 0;
    size_t pos = start;
    while (pos + 4u <= end) {
        if (parse_mp3_hdr(buf + pos, &first) && pos + first.frame_bytes <= end) {
            if (pos + first.frame_bytes + 4u <= end) {
                Mp3FrameHdr nxt;
                if (parse_mp3_hdr(buf + pos + first.frame_bytes, &nxt)) {
                    found = 1;
                    break;
                }
            } else {
                found = 1;
                break;
            }
        }
        pos++;
    }
    if (!found) return AUDIOK_ERR_FORMAT;

    size_t frames_total = 0;
    uint64_t br_sum = 0;
    size_t n_hdrs = 0;
    size_t cur = pos;
    while (cur + 4u <= end) {
        Mp3FrameHdr h;
        if (parse_mp3_hdr(buf + cur, &h) && cur + h.frame_bytes <= end) {
            frames_total += h.samples_per_frame;
            br_sum += (uint64_t)h.bitrate_kbps;
            n_hdrs++;
            cur += h.frame_bytes;
        } else {
            break;
        }
    }
    if (n_hdrs == 0 || frames_total > AUDIOK_MAX_FRAMES)
        return n_hdrs == 0 ? AUDIOK_ERR_FORMAT : AUDIOK_ERR_LIMIT;

    memset(info, 0, sizeof(*info));
    info->format = AUDIOK_FMT_MP3;
    info->sample_rate = first.sample_rate;
    info->channels = first.channels;
    info->bits_per_sample = 32;
    info->bitrate_kbps = (uint32_t)(br_sum / n_hdrs);
    info->frames = frames_total;
    info->duration_sec = (double)frames_total / (double)first.sample_rate;
    info->is_lossless = 0;
    return AUDIOK_OK;
}

typedef struct {
    const uint8_t* d;
    size_t nbits;
    size_t bitpos;
} Mp3Br;

static uint32_t mp3_getbits(Mp3Br* br, int n)
{
    uint32_t v = 0;
    for (int i = 0; i < n; i++) {
        uint32_t b = 0;
        if (br->bitpos < br->nbits)
            b = (uint32_t)((br->d[br->bitpos >> 3] >> (7u - (br->bitpos & 7u))) & 1u);
        br->bitpos++;
        v = (v << 1) | b;
    }
    return v;
}

typedef struct {
    AkBuf* b;
    uint64_t buf;
    int cnt;
    int err;
} Mp3Bw;

static void mp3_putbits(Mp3Bw* bw, uint32_t v, int n)
{
    if (bw->err != AUDIOK_OK || n <= 0) return;
    bw->buf = (bw->buf << n) | ((uint64_t)v & (n == 32 ? 0xFFFFFFFFull : ((1ull << n) - 1ull)));
    bw->cnt += n;
    while (bw->cnt >= 8) {
        bw->cnt -= 8;
        uint8_t byte = (uint8_t)((bw->buf >> bw->cnt) & 0xFFu);
        if (akbuf_u8(bw->b, byte) != AUDIOK_OK) { bw->err = AUDIOK_ERR_NOMEM; return; }
    }
}

static void mp3_put_align(Mp3Bw* bw)
{
    if (bw->cnt > 0) mp3_putbits(bw, 0, 8 - bw->cnt);
}

static const float mp3_imdct_win_normal[36] = {
    0.043619387f, 0.130526192f, 0.216439614f, 0.300705800f, 0.382683432f, 0.461748613f,
    0.537299608f, 0.608761429f, 0.675590208f, 0.737277337f, 0.793353340f, 0.843391446f,
    0.887010833f, 0.923879533f, 0.953716951f, 0.976296007f, 0.991444861f, 0.999048222f,
    0.999048222f, 0.991444861f, 0.976296007f, 0.953716951f, 0.923879533f, 0.887010833f,
    0.843391446f, 0.793353340f, 0.737277337f, 0.675590208f, 0.608761429f, 0.537299608f,
    0.461748613f, 0.382683432f, 0.300705800f, 0.216439614f, 0.130526192f, 0.043619387f
};

static const float mp3_alias_cs[8] = {
    0.85749293f, 0.88174199f, 0.94962865f, 0.98331459f,
    0.99551782f, 0.99916056f, 0.99989920f, 0.99999316f
};

static const float mp3_alias_ca[8] = {
    -0.51449576f, -0.47173197f, -0.31337745f, -0.18191320f,
    -0.09457419f, -0.04096558f, -0.01419856f, -0.00369997f
};

static void mp3_poly_analysis(float hist[512], const float in[32], float sb[32])
{
    memmove(hist + 32, hist, (512u - 32u) * sizeof(float));
    for (int i = 0; i < 32; i++)
        hist[31 - i] = in[i];
    double y[64];
    for (int i = 0; i < 64; i++) {
        double sum = 0.0;
        for (int j = 0; j < 8; j++) {
            int idx = i + 64 * j;
            double win = sin(M_PI * (double)(idx + 1) / 513.0) * 0.25;
            sum += (double)hist[idx] * win;
        }
        y[i] = sum;
    }
    for (int i = 0; i < 32; i++) {
        double s = 0.0;
        for (int k = 0; k < 64; k++)
            s += cos((double)((2 * i + 1) * (k - 16)) * (M_PI / 64.0)) * y[k];
        sb[i] = (float)s;
    }
}

static void mp3_poly_synth(float v[1024], const float sb[32], float out[32])
{
    memmove(v + 64, v, (1024u - 64u) * sizeof(float));
    for (int i = 0; i < 64; i++) {
        double sum = 0.0;
        for (int k = 0; k < 32; k++)
            sum += (double)sb[k] * cos((double)((16 + i) * (2 * k + 1)) * (M_PI / 64.0));
        v[i] = (float)sum;
    }
    for (int j = 0; j < 32; j++) {
        double s = 0.0;
        for (int i = 0; i < 16; i++) {
            int vidx = j + 32 * i + ((i & 1) ? 32 * (i - 1) - 32 * i + 32 * i : 0);
            int widx = j + 32 * i;
            double win = sin(M_PI * (double)(widx + 1) / 513.0) * 4.0;
            if ((i & 1) && vidx < 992) vidx += 32;
            s += (double)v[vidx] * win * ((i & 1) ? -1.0 : 1.0);
        }
        out[j] = (float)s;
    }
}

static void mp3_mdct36(const float in[36], float out[18])
{
    for (int k = 0; k < 18; k++) {
        double sum = 0.0;
        for (int n = 0; n < 36; n++)
            sum += (double)in[n] * cos((M_PI / 36.0) * ((double)n + 0.5 + 9.0) * ((double)k + 0.5));
        out[k] = (float)(sum * (2.0 / 9.0));
    }
}

static void mp3_imdct36(const float in[18], float out[36])
{
    for (int n = 0; n < 36; n++) {
        double sum = 0.0;
        for (int k = 0; k < 18; k++)
            sum += (double)in[k] * cos((M_PI / 36.0) * ((double)n + 0.5 + 9.0) * ((double)k + 0.5));
        out[n] = (float)sum;
    }
}

static const uint8_t huff_t7_len[36] = {
    1,3,6,8,8,9,
    3,4,6,8,9,10,
    5,6,7,9,10,10,
    8,8,9,10,10,10,
    8,9,10,10,10,10,
    9,10,10,10,10,10
};

typedef struct {
    uint16_t code[256];
    uint8_t len[256];
} Mp3Huff;

static void mp3_build_canonical(const uint8_t* lens, int nsym, Mp3Huff* h)
{
    memset(h, 0, sizeof(*h));
    int cnt[16] = { 0 };
    for (int i = 0; i < nsym; i++) cnt[lens[i]]++;
    cnt[0] = 0;
    uint16_t next[16] = { 0 };
    uint16_t c = 0;
    for (int b = 1; b <= 15; b++) {
        c = (uint16_t)((c + (uint16_t)cnt[b - 1]) << 1);
        next[b] = c;
    }
    for (int i = 0; i < nsym; i++) {
        uint8_t l = lens[i];
        h->len[i] = l;
        if (l > 0) h->code[i] = next[l]++;
    }
}

static int mp3_decode_huff_t7(Mp3Br* br, const Mp3Huff* h, int* ox, int* oy)
{
    uint16_t acc = 0;
    for (int b = 1; b <= 12; b++) {
        acc = (uint16_t)(((uint32_t)acc << 1) | mp3_getbits(br, 1));
        for (int i = 0; i < 36; i++) {
            if (h->len[i] == (uint8_t)b && h->code[i] == acc) {
                *ox = i / 6;
                *oy = i % 6;
                return 0;
            }
        }
    }
    return -1;
}

static int mp3_decode_pair(Mp3Br* br, uint32_t tsel, const Mp3Huff* ht, int* ox, int* oy)
{
    if (tsel == 0) {
        *ox = 0; *oy = 0;
        return 0;
    }
    int x = 0, y = 0;
    if (mp3_decode_huff_t7(br, ht, &x, &y) < 0)
        return -1;
    int lin = (tsel >= 16u) ? 4 : ((tsel >= 8u) ? 2 : 0);
    if (lin > 0) {
        if (x == 5) x += (int)mp3_getbits(br, lin);
        if (x > 0 && mp3_getbits(br, 1)) x = -x;
        if (y == 5) y += (int)mp3_getbits(br, lin);
        if (y > 0 && mp3_getbits(br, 1)) y = -y;
    } else {
        if (x > 0 && mp3_getbits(br, 1)) x = -x;
        if (y > 0 && mp3_getbits(br, 1)) y = -y;
    }
    *ox = x;
    *oy = y;
    return 0;
}

static void mp3_encode_pair(Mp3Bw* bw, uint32_t tsel, const Mp3Huff* ht, int x, int y)
{
    int ax = x < 0 ? -x : x;
    int ay = y < 0 ? -y : y;
    int sx = (x < 0) ? 1 : 0;
    int sy = (y < 0) ? 1 : 0;
    int lin = (tsel >= 16u) ? 4 : ((tsel >= 8u) ? 2 : 0);
    int maxv = 5 + ((1 << lin) - 1);
    if (ax > maxv) ax = maxv;
    if (ay > maxv) ay = maxv;
    int ex = (ax >= 5 && lin > 0) ? (ax - 5) : 0;
    int ey = (ay >= 5 && lin > 0) ? (ay - 5) : 0;
    int hx = (ax >= 5 && lin > 0) ? 5 : (ax > 5 ? 5 : ax);
    int hy = (ay >= 5 && lin > 0) ? 5 : (ay > 5 ? 5 : ay);
    int idx = hx * 6 + hy;
    mp3_putbits(bw, ht->code[idx], ht->len[idx]);
    if (hx == 5 && lin > 0) mp3_putbits(bw, (uint32_t)ex, lin);
    if (hx > 0) mp3_putbits(bw, (uint32_t)sx, 1);
    if (hy == 5 && lin > 0) mp3_putbits(bw, (uint32_t)ey, lin);
    if (hy > 0) mp3_putbits(bw, (uint32_t)sy, 1);
}

int audiok_mp3_encode(const audiok_pcm_t* pcm, const audiok_encode_opts_t* opts, uint8_t** out_buf, size_t* out_len)
{
    int rc = ak_check_pcm_params(pcm->sample_rate, pcm->channels, pcm->frames);
    if (rc != AUDIOK_OK) return rc;
    if (pcm->channels > 2u) return AUDIOK_ERR_UNSUPPORTED;

    uint32_t target_sr = pcm->sample_rate;
    int sr_idx = -1;
    if (target_sr == 44100u) sr_idx = 0;
    else if (target_sr == 48000u) sr_idx = 1;
    else if (target_sr == 32000u) sr_idx = 2;

    audiok_pcm_t resampled = { 0 };
    const audiok_pcm_t* src = pcm;
    int need_free = 0;
    if (sr_idx < 0) {
        target_sr = 44100u;
        sr_idx = 0;
        rc = audiok_resample_oneshot(pcm, target_sr, NULL, &resampled);
        if (rc != AUDIOK_OK) return rc;
        src = &resampled;
        need_free = 1;
    }

    int want_br = (opts && opts->bitrate_kbps > 0) ? opts->bitrate_kbps : 192;
    int br_idx = 9;
    int best_d = INT_MAX;
    for (int i = 5; i <= 14; i++) {
        int d = abs((int)mp3_bitrate_mpeg1[i] - want_br);
        if (d < best_d) { best_d = d; br_idx = i; }
    }
    uint32_t br_kbps = mp3_bitrate_mpeg1[br_idx];
    size_t frame_bytes = (size_t)((144000ull * br_kbps) / target_sr);
    size_t si_bytes = (src->channels == 1u) ? 17u : 32u;

    Mp3Huff huff7;
    mp3_build_canonical(huff_t7_len, 36, &huff7);

    AkBuf out = { 0 };
    float ana_hist[2][512];
    float sb_prev[2][18][32];
    memset(ana_hist, 0, sizeof(ana_hist));
    memset(sb_prev, 0, sizeof(sb_prev));

    size_t pos = 0;
    while (pos < src->frames) {
        size_t fstart = out.len;
        uint8_t hdr[4];
        hdr[0] = 0xFFu;
        hdr[1] = 0xFBu;
        hdr[2] = (uint8_t)((br_idx << 4) | (sr_idx << 2));
        hdr[3] = (uint8_t)((src->channels == 1u ? 3u : 0u) << 6);
        if (akbuf_append(&out, hdr, 4) != AUDIOK_OK) { rc = AUDIOK_ERR_NOMEM; break; }

        int32_t is[2][2][576];
        uint32_t big_vals[2][2];
        uint32_t g_gain[2][2];
        uint32_t tsel[2][2];

        for (int gr = 0; gr < 2; gr++) {
            float gr_sb[2][18][32];
            memset(gr_sb, 0, sizeof(gr_sb));
            for (int t = 0; t < 18; t++) {
                size_t s0 = pos + (size_t)gr * 576u + (size_t)t * 32u;
                for (uint32_t c = 0; c < src->channels; c++) {
                    float blk[32] = { 0 };
                    for (int k = 0; k < 32; k++) {
                        if (s0 + (size_t)k < src->frames)
                            blk[k] = src->samples[(s0 + (size_t)k) * src->channels + c];
                    }
                    mp3_poly_analysis(ana_hist[c], blk, gr_sb[c][t]);
                }
            }
            for (uint32_t c = 0; c < src->channels; c++) {
                float spec[576] = { 0 };
                for (int b = 0; b < 32; b++) {
                    float m_in[36], m_out[18];
                    for (int t = 0; t < 18; t++) {
                        m_in[t] = sb_prev[c][t][b] * mp3_imdct_win_normal[t];
                        m_in[18 + t] = gr_sb[c][t][b] * mp3_imdct_win_normal[18 + t];
                        sb_prev[c][t][b] = gr_sb[c][t][b];
                    }
                    mp3_mdct36(m_in, m_out);
                    for (int k = 0; k < 18; k++)
                        spec[b * 18 + k] = (b & 1) ? m_out[17 - k] : m_out[k];
                }

                float max_s = 0.0f;
                for (int i = 0; i < 576; i++) {
                    float a = fabsf(spec[i]);
                    if (a > max_s) max_s = a;
                }
                int gain = 210;
                if (max_s > 1e-9f) {
                    int g_try = 210 + (int)ceil((4.0 / 3.0) * log2((double)max_s / pow(20.0, 4.0 / 3.0)) * 4.0);
                    if (g_try < 100) g_try = 100;
                    if (g_try > 255) g_try = 255;
                    gain = g_try;
                }
                double step_inv = pow(2.0, -0.25 * ((double)gain - 210.0));
                int max_q = 0;
                int last_nz = 0;
                for (int i = 0; i < 576; i++) {
                    double v = (double)spec[i] * step_inv;
                    double av = fabs(v);
                    int q = (int)llround(pow(av, 0.75));
                    if (q > 20) q = 20;
                    is[gr][c][i] = (v < 0.0) ? -q : q;
                    if (q > 0) {
                        last_nz = i + 1;
                        if (q > max_q) max_q = q;
                    }
                }
                if (last_nz & 1) last_nz++;
                if (last_nz > 576) last_nz = 576;
                big_vals[gr][c] = (uint32_t)(last_nz / 2);
                g_gain[gr][c] = (uint32_t)gain;
                tsel[gr][c] = (max_q >= 9) ? 16u : ((max_q >= 5) ? 8u : 1u);
            }
        }

        Mp3Bw sbw = { &out, 0, 0, AUDIOK_OK };
        mp3_putbits(&sbw, 0u, 9);
        mp3_putbits(&sbw, 0u, (src->channels == 1u) ? 5 : 3);
        for (uint32_t c = 0; c < src->channels; c++) mp3_putbits(&sbw, 0u, 4);
        for (int gr = 0; gr < 2; gr++) {
            for (uint32_t c = 0; c < src->channels; c++) {
                mp3_putbits(&sbw, 59u, 12);
                mp3_putbits(&sbw, big_vals[gr][c], 9);
                mp3_putbits(&sbw, g_gain[gr][c], 8);
                mp3_putbits(&sbw, 0u, 4);
                mp3_putbits(&sbw, 0u, 1);
                mp3_putbits(&sbw, tsel[gr][c], 5);
                mp3_putbits(&sbw, 0u, 5);
                mp3_putbits(&sbw, 0u, 5);
                mp3_putbits(&sbw, 22u, 4);
                mp3_putbits(&sbw, 0u, 3);
                mp3_putbits(&sbw, 0u, 1);
                mp3_putbits(&sbw, 0u, 1);
                mp3_putbits(&sbw, 0u, 1);
            }
        }
        mp3_put_align(&sbw);
        while (out.len - fstart < 4u + si_bytes && sbw.err == AUDIOK_OK)
            akbuf_u8(&out, 0);

        Mp3Bw dbw = { &out, 0, 0, AUDIOK_OK };
        size_t max_data_bits = (frame_bytes - 4u - si_bytes) * 8u;
        size_t bits_used = 0;
        for (int gr = 0; gr < 2 && dbw.err == AUDIOK_OK; gr++) {
            for (uint32_t c = 0; c < src->channels && dbw.err == AUDIOK_OK; c++) {
                uint32_t n2 = big_vals[gr][c] * 2u;
                for (uint32_t i = 0; i < n2; i += 2u) {
                    if (bits_used + 32u > max_data_bits) break;
                    size_t before = out.len * 8u + (size_t)dbw.cnt;
                    mp3_encode_pair(&dbw, tsel[gr][c], &huff7, is[gr][c][i], is[gr][c][i + 1u]);
                    size_t after = out.len * 8u + (size_t)dbw.cnt;
                    bits_used += (after - before);
                }
            }
        }
        mp3_put_align(&dbw);
        while (out.len - fstart < frame_bytes && dbw.err == AUDIOK_OK)
            akbuf_u8(&out, 0);
        if (out.len - fstart > frame_bytes)
            out.len = fstart + frame_bytes;
        if (sbw.err != AUDIOK_OK || dbw.err != AUDIOK_OK) { rc = AUDIOK_ERR_NOMEM; break; }
        pos += 1152u;
    }

    if (need_free) audiok_pcm_free(&resampled);
    if (rc != AUDIOK_OK) { free(out.data); return rc; }
    *out_buf = out.data;
    *out_len = out.len;
    return AUDIOK_OK;
}

int audiok_mp3_decode(const uint8_t* buf, size_t len, audiok_pcm_t* pcm, audiok_info_t* info)
{
    audiok_info_t inf = { 0 };
    int rc = audiok_mp3_probe(buf, len, &inf);
    if (rc != AUDIOK_OK) return rc;

    size_t start = skip_id3v2(buf, len);
    size_t end = len;
    if (end >= start + 128u && memcmp(buf + end - 128u, "TAG", 3) == 0)
        end -= 128u;
    Mp3FrameHdr first;
    while (start + 4u <= end && !parse_mp3_hdr(buf + start, &first)) start++;
    if (start + 4u > end) return AUDIOK_ERR_FORMAT;

    float* out = NULL;
    if (ak_alloc((inf.frames ? inf.frames : 1152u) * inf.channels, sizeof(float), 1, (void**)&out) != AUDIOK_OK)
        return AUDIOK_ERR_NOMEM;

    Mp3Huff huff7;
    mp3_build_canonical(huff_t7_len, 36, &huff7);

    float overlap[2][32][18];
    float synth_v[2][1024];
    memset(overlap, 0, sizeof(overlap));
    memset(synth_v, 0, sizeof(synth_v));

    size_t cur = start;
    size_t out_pos = 0;
    while (cur + 4u <= end) {
        Mp3FrameHdr h;
        if (!parse_mp3_hdr(buf + cur, &h) || cur + h.frame_bytes > end)
            break;
        size_t hdr_sz = 4u + (h.crc ? 2u : 0u);
        size_t si_sz = (h.version_id == 3) ? ((h.channels == 1u) ? 17u : 32u) : ((h.channels == 1u) ? 9u : 17u);
        if (hdr_sz + si_sz > h.frame_bytes) { cur += h.frame_bytes; continue; }

        Mp3Br sbr = { buf + cur + hdr_sz, si_sz * 8u, 0 };
        uint32_t big_vals[2][2] = {{0}};
        uint32_t g_gain[2][2] = {{0}};
        uint32_t tsel[2][2] = {{0}};
        (void)mp3_getbits(&sbr, h.version_id == 3 ? 9 : 8);
        (void)mp3_getbits(&sbr, (h.version_id == 3) ? (h.channels == 1u ? 5 : 3) : (h.channels == 1u ? 1 : 2));
        if (h.version_id == 3) {
            for (uint32_t c = 0; c < h.channels; c++) (void)mp3_getbits(&sbr, 4);
        }
        int ngr = (h.version_id == 3) ? 2 : 1;
        for (int gr = 0; gr < ngr; gr++) {
            for (uint32_t c = 0; c < h.channels; c++) {
                (void)mp3_getbits(&sbr, 12);
                big_vals[gr][c] = mp3_getbits(&sbr, 9);
                if (big_vals[gr][c] > 288u) big_vals[gr][c] = 288u;
                g_gain[gr][c] = mp3_getbits(&sbr, 8);
                (void)mp3_getbits(&sbr, h.version_id == 3 ? 4 : 9);
                int wsf = (int)mp3_getbits(&sbr, 1);
                if (wsf) {
                    (void)mp3_getbits(&sbr, 2);
                    (void)mp3_getbits(&sbr, 1);
                    tsel[gr][c] = mp3_getbits(&sbr, 5);
                    (void)mp3_getbits(&sbr, 5);
                    (void)mp3_getbits(&sbr, 9);
                } else {
                    tsel[gr][c] = mp3_getbits(&sbr, 5);
                    (void)mp3_getbits(&sbr, 5);
                    (void)mp3_getbits(&sbr, 5);
                    (void)mp3_getbits(&sbr, 4);
                    (void)mp3_getbits(&sbr, 3);
                }
                (void)mp3_getbits(&sbr, 1);
                (void)mp3_getbits(&sbr, 1);
                if (h.version_id == 3) (void)mp3_getbits(&sbr, 1);
            }
        }

        size_t data_off = cur + hdr_sz + si_sz;
        size_t data_bytes = h.frame_bytes - (hdr_sz + si_sz);
        Mp3Br dbr = { buf + data_off, data_bytes * 8u, 0 };

        for (int gr = 0; gr < ngr; gr++) {
            float gr_sb[2][18][32];
            memset(gr_sb, 0, sizeof(gr_sb));
            for (uint32_t c = 0; c < h.channels; c++) {
                float spec[576] = { 0 };
                double gain_step = pow(2.0, 0.25 * ((double)g_gain[gr][c] - 210.0));
                uint32_t n2 = big_vals[gr][c] * 2u;
                for (uint32_t i = 0; i < n2 && dbr.bitpos < dbr.nbits; i += 2u) {
                    int x = 0, y = 0;
                    if (mp3_decode_pair(&dbr, tsel[gr][c], &huff7, &x, &y) < 0)
                        break;
                    spec[i] = (float)((x < 0 ? -pow((double)(-x), 4.0 / 3.0) : pow((double)x, 4.0 / 3.0)) * gain_step);
                    spec[i + 1u] = (float)((y < 0 ? -pow((double)(-y), 4.0 / 3.0) : pow((double)y, 4.0 / 3.0)) * gain_step);
                }
                if (h.mode == 1 && (h.mode_ext & 2) && c == 1u && h.channels == 2u) {
                    (void)sf_band_l1[0][0];
                }
                for (int sb = 0; sb < 31; sb++) {
                    for (int k = 0; k < 8; k++) {
                        float* u = &spec[sb * 18 + 17 - k];
                        float* l = &spec[(sb + 1) * 18 + k];
                        float nu = (*u) * mp3_alias_cs[k] - (*l) * mp3_alias_ca[k];
                        float nl = (*l) * mp3_alias_cs[k] + (*u) * mp3_alias_ca[k];
                        *u = nu;
                        *l = nl;
                    }
                }
                for (int b = 0; b < 32; b++) {
                    float m_in[18], m_out[36];
                    for (int k = 0; k < 18; k++)
                        m_in[k] = (b & 1) ? spec[b * 18 + 17 - k] : spec[b * 18 + k];
                    mp3_imdct36(m_in, m_out);
                    for (int t = 0; t < 18; t++) {
                        gr_sb[c][t][b] = m_out[t] * mp3_imdct_win_normal[t] + overlap[c][b][t];
                        overlap[c][b][t] = m_out[18 + t] * mp3_imdct_win_normal[18 + t];
                    }
                }
            }
            for (int t = 0; t < 18; t++) {
                for (uint32_t c = 0; c < h.channels; c++) {
                    float pcm32[32] = { 0 };
                    mp3_poly_synth(synth_v[c], gr_sb[c][t], pcm32);
                    for (int k = 0; k < 32 && out_pos + (size_t)k < inf.frames; k++)
                        out[(out_pos + (size_t)k) * h.channels + c] = ak_clamp_f32((double)pcm32[k]);
                }
                out_pos += 32u;
            }
        }
        cur += h.frame_bytes;
    }

    pcm->samples = out;
    pcm->sample_rate = inf.sample_rate;
    pcm->channels = inf.channels;
    pcm->frames = inf.frames;
    if (info) *info = inf;
    return AUDIOK_OK;
}
