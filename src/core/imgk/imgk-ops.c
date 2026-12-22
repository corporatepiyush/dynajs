#include "imgk-int.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static float srgb_to_lin_lut[256];
static uint8_t lin_to_srgb_lut[4097];
static int lut_ready = 0;

static void ensure_srgb_luts(void)
{
    if (lut_ready)
        return;
    for (int i = 0; i < 256; i++) {
        double c = (double)i / 255.0;
        srgb_to_lin_lut[i] = (float)((c <= 0.04045) ? (c / 12.92) : pow((c + 0.055) / 1.055, 2.4));
    }
    for (int i = 0; i <= 4096; i++) {
        double c = (double)i / 4096.0;
        double s = (c <= 0.0031308) ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
        lin_to_srgb_lut[i] = imgk_clamp_u8_f64(s * 255.0);
    }
    lut_ready = 1;
}

static uint8_t lin_to_srgb_u8(float v)
{
    if (!(v > 0.0f)) return 0;
    if (v >= 1.0f) return 255;
    int idx = (int)(v * 4096.0f + 0.5f);
    if (idx < 0) idx = 0;
    if (idx > 4096) idx = 4096;
    return lin_to_srgb_lut[idx];
}

static uint8_t srgb_to_lin_u8(uint8_t v)
{
    ensure_srgb_luts();
    return imgk_clamp_u8_f64((double)srgb_to_lin_lut[v] * 255.0);
}


static void rgb_to_lab(double r_srgb, double g_srgb, double b_srgb, uint8_t out[3])
{
    double rl = (r_srgb <= 0.04045) ? (r_srgb / 12.92) : pow((r_srgb + 0.055) / 1.055, 2.4);
    double gl = (g_srgb <= 0.04045) ? (g_srgb / 12.92) : pow((g_srgb + 0.055) / 1.055, 2.4);
    double bl = (b_srgb <= 0.04045) ? (b_srgb / 12.92) : pow((b_srgb + 0.055) / 1.055, 2.4);

    double x = (0.4124564 * rl + 0.3575761 * gl + 0.1804375 * bl) / 0.95047;
    double y = (0.2126729 * rl + 0.7151522 * gl + 0.0721750 * bl) / 1.00000;
    double z = (0.0193339 * rl + 0.1191920 * gl + 0.9503041 * bl) / 1.08883;

    const double eps = 216.0 / 24389.0;
    const double kap = 24389.0 / 27.0;
    double fx = (x > eps) ? cbrt(x) : ((kap * x + 16.0) / 116.0);
    double fy = (y > eps) ? cbrt(y) : ((kap * y + 16.0) / 116.0);
    double fz = (z > eps) ? cbrt(z) : ((kap * z + 16.0) / 116.0);

    double L = 116.0 * fy - 16.0;
    double a = 500.0 * (fx - fy);
    double b = 200.0 * (fy - fz);
    out[0] = imgk_clamp_u8_f64(L * (255.0 / 100.0));
    out[1] = imgk_clamp_u8_f64(a + 128.0);
    out[2] = imgk_clamp_u8_f64(b + 128.0);
}

static void lab_to_rgb(const uint8_t in[3], uint8_t out[3])
{
    double L = (double)in[0] * (100.0 / 255.0);
    double a = (double)in[1] - 128.0;
    double b = (double)in[2] - 128.0;
    double fy = (L + 16.0) / 116.0;
    double fx = a / 500.0 + fy;
    double fz = fy - b / 200.0;

    const double eps = 216.0 / 24389.0;
    const double kap = 24389.0 / 27.0;
    double x = (fx * fx * fx > eps) ? (fx * fx * fx) : ((116.0 * fx - 16.0) / kap);
    double y = (L > kap * eps) ? pow((L + 16.0) / 116.0, 3.0) : (L / kap);
    double z = (fz * fz * fz > eps) ? (fz * fz * fz) : ((116.0 * fz - 16.0) / kap);

    x *= 0.95047;
    y *= 1.00000;
    z *= 1.08883;

    double rl =  3.2404542 * x - 1.5371385 * y - 0.4985314 * z;
    double gl = -0.9692660 * x + 1.8760108 * y + 0.0415560 * z;
    double bl =  0.0556434 * x - 0.2040259 * y + 1.0572252 * z;

    double vals[3] = { rl, gl, bl };
    for (int i = 0; i < 3; i++) {
        double c = vals[i];
        if (c < 0.0) c = 0.0;
        if (c > 1.0) c = 1.0;
        double s = (c <= 0.0031308) ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
        out[i] = imgk_clamp_u8_f64(s * 255.0);
    }
}

static void rgb_to_hsl(double r, double g, double b, uint8_t out[3])
{
    double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    double mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    double l = 0.5 * (mx + mn);
    double h = 0.0, s = 0.0;
    if (mx != mn) {
        double d = mx - mn;
        s = (l > 0.5) ? (d / (2.0 - mx - mn)) : (d / (mx + mn));
        if (mx == r) h = (g - b) / d + (g < b ? 6.0 : 0.0);
        else if (mx == g) h = (b - r) / d + 2.0;
        else h = (r - g) / d + 4.0;
        h /= 6.0;
    }
    out[0] = imgk_clamp_u8_f64(h * 255.0);
    out[1] = imgk_clamp_u8_f64(s * 255.0);
    out[2] = imgk_clamp_u8_f64(l * 255.0);
}

static double hue_to_rgb(double p, double q, double t)
{
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static void hsl_to_rgb(const uint8_t in[3], uint8_t out[3])
{
    double h = in[0] / 255.0, s = in[1] / 255.0, l = in[2] / 255.0;
    if (s == 0.0) {
        uint8_t v = imgk_clamp_u8_f64(l * 255.0);
        out[0] = v; out[1] = v; out[2] = v;
        return;
    }
    double q = (l < 0.5) ? (l * (1.0 + s)) : (l + s - l * s);
    double p = 2.0 * l - q;
    out[0] = imgk_clamp_u8_f64(hue_to_rgb(p, q, h + 1.0 / 3.0) * 255.0);
    out[1] = imgk_clamp_u8_f64(hue_to_rgb(p, q, h) * 255.0);
    out[2] = imgk_clamp_u8_f64(hue_to_rgb(p, q, h - 1.0 / 3.0) * 255.0);
}

static void cs_chunk_to_rgba(const imgk_img_t* src, size_t start, size_t cnt, uint8_t* rgba)
{
    const uint8_t* base = src->data + start * src->channels;
    uint32_t ch = src->channels;
    switch (src->colorspace) {
    case IMGK_CS_CIELAB:
        if (ch >= 4) {
            for (size_t i = 0; i < cnt; i++) {
                lab_to_rgb(base + i * ch, rgba + i * 4u);
                rgba[i * 4u + 3u] = base[i * ch + 3u];
            }
            return;
        }
        if (ch >= 3) {
            for (size_t i = 0; i < cnt; i++) {
                lab_to_rgb(base + i * ch, rgba + i * 4u);
                rgba[i * 4u + 3u] = 255;
            }
            return;
        }
        break;
    case IMGK_CS_HSL:
        if (ch >= 4) {
            for (size_t i = 0; i < cnt; i++) {
                hsl_to_rgb(base + i * ch, rgba + i * 4u);
                rgba[i * 4u + 3u] = base[i * ch + 3u];
            }
            return;
        }
        if (ch >= 3) {
            for (size_t i = 0; i < cnt; i++) {
                hsl_to_rgb(base + i * ch, rgba + i * 4u);
                rgba[i * 4u + 3u] = 255;
            }
            return;
        }
        break;
    case IMGK_CS_CMYK:
        if (ch >= 4) {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* p = base + i * ch;
                double c = p[0] / 255.0, m = p[1] / 255.0, y = p[2] / 255.0, k = p[3] / 255.0;
                rgba[i * 4u] = imgk_clamp_u8_f64(255.0 * (1.0 - c) * (1.0 - k));
                rgba[i * 4u + 1u] = imgk_clamp_u8_f64(255.0 * (1.0 - m) * (1.0 - k));
                rgba[i * 4u + 2u] = imgk_clamp_u8_f64(255.0 * (1.0 - y) * (1.0 - k));
                rgba[i * 4u + 3u] = 255;
            }
            return;
        }
        break;
    case IMGK_CS_LINEAR_RGB:
        if (ch == 4) {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* p = base + i * 4u;
                rgba[i * 4u] = lin_to_srgb_u8(p[0] / 255.0f);
                rgba[i * 4u + 1u] = lin_to_srgb_u8(p[1] / 255.0f);
                rgba[i * 4u + 2u] = lin_to_srgb_u8(p[2] / 255.0f);
                rgba[i * 4u + 3u] = p[3];
            }
        } else if (ch == 3) {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* p = base + i * 3u;
                rgba[i * 4u] = lin_to_srgb_u8(p[0] / 255.0f);
                rgba[i * 4u + 1u] = lin_to_srgb_u8(p[1] / 255.0f);
                rgba[i * 4u + 2u] = lin_to_srgb_u8(p[2] / 255.0f);
                rgba[i * 4u + 3u] = 255;
            }
        } else if (ch == 2) {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* p = base + i * 2u;
                uint8_t v = lin_to_srgb_u8(p[0] / 255.0f);
                rgba[i * 4u] = v; rgba[i * 4u + 1u] = v; rgba[i * 4u + 2u] = v; rgba[i * 4u + 3u] = p[1];
            }
        } else {
            for (size_t i = 0; i < cnt; i++) {
                uint8_t v = lin_to_srgb_u8(base[i] / 255.0f);
                rgba[i * 4u] = v; rgba[i * 4u + 1u] = v; rgba[i * 4u + 2u] = v; rgba[i * 4u + 3u] = 255;
            }
        }
        return;
    case IMGK_CS_SRGB:
    case IMGK_CS_GRAYSCALE:
        break;
    }
    if (ch == 4) {
        memcpy(rgba, base, cnt * 4u);
    } else if (ch == 3) {
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* p = base + i * 3u;
            rgba[i * 4u] = p[0]; rgba[i * 4u + 1u] = p[1]; rgba[i * 4u + 2u] = p[2]; rgba[i * 4u + 3u] = 255;
        }
    } else if (ch == 2) {
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* p = base + i * 2u;
            rgba[i * 4u] = p[0]; rgba[i * 4u + 1u] = p[0]; rgba[i * 4u + 2u] = p[0]; rgba[i * 4u + 3u] = p[1];
        }
    } else {
        for (size_t i = 0; i < cnt; i++) {
            uint8_t v = base[i];
            rgba[i * 4u] = v; rgba[i * 4u + 1u] = v; rgba[i * 4u + 2u] = v; rgba[i * 4u + 3u] = 255;
        }
    }
}

static void cs_rgba_to_dst_chunk(const uint8_t* rgba, size_t cnt, imgk_colorspace_t dst_cs, uint32_t dst_ch, uint8_t* out)
{
    switch (dst_cs) {
    case IMGK_CS_SRGB:
        memcpy(out, rgba, cnt * 4u);
        break;
    case IMGK_CS_LINEAR_RGB:
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* s = rgba + i * 4u;
            uint8_t* o = out + i * 4u;
            o[0] = srgb_to_lin_u8(s[0]);
            o[1] = srgb_to_lin_u8(s[1]);
            o[2] = srgb_to_lin_u8(s[2]);
            o[3] = s[3];
        }
        break;
    case IMGK_CS_GRAYSCALE:
        if (dst_ch == 2u) {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* s = rgba + i * 4u;
                double y = 0.2126 * (double)srgb_to_lin_lut[s[0]]
                    + 0.7152 * (double)srgb_to_lin_lut[s[1]]
                    + 0.0722 * (double)srgb_to_lin_lut[s[2]];
                out[i * 2u] = lin_to_srgb_u8((float)y);
                out[i * 2u + 1u] = s[3];
            }
        } else {
            for (size_t i = 0; i < cnt; i++) {
                const uint8_t* s = rgba + i * 4u;
                double y = 0.2126 * (double)srgb_to_lin_lut[s[0]]
                    + 0.7152 * (double)srgb_to_lin_lut[s[1]]
                    + 0.0722 * (double)srgb_to_lin_lut[s[2]];
                out[i] = lin_to_srgb_u8((float)y);
            }
        }
        break;
    case IMGK_CS_CMYK:
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* s = rgba + i * 4u;
            uint8_t* o = out + i * 4u;
            double r = s[0] / 255.0, g = s[1] / 255.0, b = s[2] / 255.0;
            double mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
            double k = 1.0 - mx;
            if (mx <= 0.0) {
                o[0] = 0; o[1] = 0; o[2] = 0; o[3] = 255;
            } else {
                o[0] = imgk_clamp_u8_f64(255.0 * (1.0 - r - k) / (1.0 - k));
                o[1] = imgk_clamp_u8_f64(255.0 * (1.0 - g - k) / (1.0 - k));
                o[2] = imgk_clamp_u8_f64(255.0 * (1.0 - b - k) / (1.0 - k));
                o[3] = imgk_clamp_u8_f64(255.0 * k);
            }
        }
        break;
    case IMGK_CS_CIELAB:
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* s = rgba + i * 4u;
            uint8_t* o = out + i * 4u;
            rgb_to_lab(s[0] / 255.0, s[1] / 255.0, s[2] / 255.0, o);
            o[3] = s[3];
        }
        break;
    case IMGK_CS_HSL:
        for (size_t i = 0; i < cnt; i++) {
            const uint8_t* s = rgba + i * 4u;
            uint8_t* o = out + i * 4u;
            rgb_to_hsl(s[0] / 255.0, s[1] / 255.0, s[2] / 255.0, o);
            o[3] = s[3];
        }
        break;
    }
}

int imgk_convert_colorspace(const imgk_img_t* src, imgk_colorspace_t dst_cs, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    int rc = imgk_check_dims(src->width, src->height);
    if (rc != IMGK_OK)
        return rc;
    ensure_srgb_luts();
    memset(dst, 0, sizeof(*dst));

    uint32_t dst_ch = 4;
    if (dst_cs == IMGK_CS_GRAYSCALE)
        dst_ch = (src->channels == 4 || src->channels == 2) ? 2u : 1u;

    size_t npix = (size_t)src->width * src->height;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes(npix * dst_ch, 1, 0, (void**)&out);
    if (rc != IMGK_OK)
        return rc;

    uint8_t tile[256u * 4u];
    for (size_t base = 0; base < npix; base += 256u) {
        size_t chunk = npix - base;
        if (chunk > 256u) chunk = 256u;
        cs_chunk_to_rgba(src, base, chunk, tile);
        cs_rgba_to_dst_chunk(tile, chunk, dst_cs, dst_ch, out + base * dst_ch);
    }
    dst->data = out;
    dst->width = src->width;
    dst->height = src->height;
    dst->channels = dst_ch;
    dst->colorspace = dst_cs;
    return IMGK_OK;
}

static int ensure_rgba4(const imgk_img_t* src, imgk_img_t* tmp, const imgk_img_t** out)
{
    if (src->channels == 4 && src->colorspace == IMGK_CS_SRGB) {
        *out = src;
        return IMGK_OK;
    }
    int rc = imgk_convert_colorspace(src, IMGK_CS_SRGB, tmp);
    if (rc == IMGK_OK)
        *out = tmp;
    return rc;
}

static double sinc_fn(double x)
{
    if (fabs(x) < 1e-8) return 1.0;
    double px = M_PI * x;
    return sin(px) / px;
}

static double filter_weight(imgk_filter_t f, double x, double* radius_out)
{
    double ax = fabs(x);
    if (f == IMGK_FILTER_NEAREST) {
        *radius_out = 0.5;
        return ax < 0.5 ? 1.0 : 0.0;
    }
    if (f == IMGK_FILTER_BILINEAR) {
        *radius_out = 1.0;
        return ax < 1.0 ? (1.0 - ax) : 0.0;
    }
    if (f == IMGK_FILTER_BICUBIC) {
        *radius_out = 2.0;
        const double a = -0.5;
        if (ax < 1.0) return (a + 2.0) * ax * ax * ax - (a + 3.0) * ax * ax + 1.0;
        if (ax < 2.0) return a * ax * ax * ax - 5.0 * a * ax * ax + 8.0 * a * ax - 4.0 * a;
        return 0.0;
    }
    if (f == IMGK_FILTER_MITCHELL) {
        *radius_out = 2.0;
        const double B = 1.0 / 3.0, C = 1.0 / 3.0;
        if (ax < 1.0) {
            return ((12.0 - 9.0 * B - 6.0 * C) * ax * ax * ax
                    + (-18.0 + 12.0 * B + 6.0 * C) * ax * ax
                    + (6.0 - 2.0 * B)) / 6.0;
        }
        if (ax < 2.0) {
            return ((-B - 6.0 * C) * ax * ax * ax
                    + (6.0 * B + 30.0 * C) * ax * ax
                    + (-12.0 * B - 48.0 * C) * ax
                    + (8.0 * B + 24.0 * C)) / 6.0;
        }
        return 0.0;
    }
    double a = (f == IMGK_FILTER_LANCZOS2) ? 2.0 : 3.0;
    *radius_out = a;
    if (ax >= a) return 0.0;
    return sinc_fn(ax) * sinc_fn(ax / a);
}

typedef struct {
    int start;
    int count;
    int off;
} ResampleSpan;

static int build_resample_plan(uint32_t in_n, uint32_t out_n, imgk_filter_t f,
                               ResampleSpan** spans_out, float** weights_out, int* max_taps_out)
{
    double radius = 3.0;
    filter_weight(f, 0.0, &radius);
    double scale = (double)out_n / (double)in_n;
    double support = (scale < 1.0) ? (radius / scale) : radius;
    double fscale = (scale < 1.0) ? scale : 1.0;

    uint32_t rad_i = (f == IMGK_FILTER_LANCZOS3) ? 3u : ((f == IMGK_FILTER_NEAREST || f == IMGK_FILTER_BILINEAR) ? 1u : 2u);
    uint64_t taps64 = (in_n > out_n)
        ? (((uint64_t)rad_i * 2u * (uint64_t)in_n + out_n - 1u) / out_n + 4u)
        : ((uint64_t)rad_i * 2u + 4u);
    if (taps64 > (uint64_t)in_n)
        taps64 = (uint64_t)in_n;
    if (taps64 < 1u)
        taps64 = 1u;
    int max_taps = (int)taps64;

    ResampleSpan* spans = NULL;
    float* weights = NULL;
    if (imgk_alloc_bytes(out_n, sizeof(ResampleSpan), 1, (void**)&spans) != IMGK_OK)
        return IMGK_ERR_NOMEM;
    if ((uint64_t)out_n > SIZE_MAX / (size_t)max_taps
        || imgk_alloc_bytes((size_t)out_n * (size_t)max_taps, sizeof(float), 1, (void**)&weights) != IMGK_OK) {
        free(spans);
        return IMGK_ERR_NOMEM;
    }

    int wcursor = 0;
    for (uint32_t i = 0; i < out_n; i++) {
        double center = ((double)i + 0.5) / scale - 0.5;
        int left = (int)ceil(center - support);
        int right = (int)floor(center + support);
        if (left < 0) left = 0;
        if (right >= (int)in_n) right = (int)in_n - 1;
        if (right < left) {
            left = right = (center < 0.0) ? 0 : (int)in_n - 1;
        }
        int cnt = right - left + 1;
        if (cnt > max_taps)
            cnt = max_taps;
        spans[i].start = left;
        spans[i].count = cnt;
        spans[i].off = wcursor;
        double sum = 0.0;
        for (int j = 0; j < cnt; j++) {
            double r_unused = 0.0;
            double w = filter_weight(f, ((double)(left + j) - center) * fscale, &r_unused);
            weights[wcursor + j] = (float)w;
            sum += w;
        }
        if (fabs(sum) > 1e-12) {
            float inv = (float)(1.0 / sum);
            for (int j = 0; j < cnt; j++)
                weights[wcursor + j] *= inv;
        } else {
            weights[wcursor] = 1.0f;
            spans[i].count = 1;
        }
        wcursor += cnt;
    }
    *spans_out = spans;
    *weights_out = weights;
    *max_taps_out = max_taps;
    return IMGK_OK;
}

static void h_resample_row(const uint8_t* src_row, int linear, const ResampleSpan* spans,
                           const float* weights, uint32_t out_w, float* dst_row_rgba)
{
    if (linear) {
        for (uint32_t x = 0; x < out_w; x++) {
            ResampleSpan sp = spans[x];
            const float* w = weights + sp.off;
#if defined(IMGK_NEON)
            float32x4_t acc = vdupq_n_f32(0.0f);
            for (int k = 0; k < sp.count; k++) {
                const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
                float tmp[4] = { srgb_to_lin_lut[p[0]], srgb_to_lin_lut[p[1]], srgb_to_lin_lut[p[2]], (float)p[3] / 255.0f };
                acc = vmlaq_n_f32(acc, vld1q_f32(tmp), w[k]);
            }
            vst1q_f32(dst_row_rgba + (size_t)x * 4u, acc);
#elif defined(IMGK_AVX2)
            __m128 acc = _mm_setzero_ps();
            for (int k = 0; k < sp.count; k++) {
                const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
                __m128 px = _mm_set_ps((float)p[3] / 255.0f, srgb_to_lin_lut[p[2]], srgb_to_lin_lut[p[1]], srgb_to_lin_lut[p[0]]);
                acc = _mm_add_ps(acc, _mm_mul_ps(px, _mm_set1_ps(w[k])));
            }
            _mm_storeu_ps(dst_row_rgba + (size_t)x * 4u, acc);
#else
            float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
            for (int k = 0; k < sp.count; k++) {
                const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
                float wt = w[k];
                a0 += srgb_to_lin_lut[p[0]] * wt;
                a1 += srgb_to_lin_lut[p[1]] * wt;
                a2 += srgb_to_lin_lut[p[2]] * wt;
                a3 += ((float)p[3] / 255.0f) * wt;
            }
            float* o = dst_row_rgba + (size_t)x * 4u;
            o[0] = a0; o[1] = a1; o[2] = a2; o[3] = a3;
#endif
        }
        return;
    }
    for (uint32_t x = 0; x < out_w; x++) {
        ResampleSpan sp = spans[x];
        const float* w = weights + sp.off;
#if defined(IMGK_NEON)
        float32x4_t acc = vdupq_n_f32(0.0f);
        for (int k = 0; k < sp.count; k++) {
            const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
            float tmp[4] = { (float)p[0], (float)p[1], (float)p[2], (float)p[3] };
            acc = vmlaq_n_f32(acc, vld1q_f32(tmp), w[k]);
        }
        vst1q_f32(dst_row_rgba + (size_t)x * 4u, acc);
#elif defined(IMGK_AVX2)
        __m128 acc = _mm_setzero_ps();
        for (int k = 0; k < sp.count; k++) {
            const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
            __m128 px = _mm_set_ps((float)p[3], (float)p[2], (float)p[1], (float)p[0]);
            acc = _mm_add_ps(acc, _mm_mul_ps(px, _mm_set1_ps(w[k])));
        }
        _mm_storeu_ps(dst_row_rgba + (size_t)x * 4u, acc);
#else
        float a0 = 0.0f, a1 = 0.0f, a2 = 0.0f, a3 = 0.0f;
        for (int k = 0; k < sp.count; k++) {
            const uint8_t* p = src_row + (size_t)(sp.start + k) * 4u;
            float wt = w[k];
            a0 += (float)p[0] * wt;
            a1 += (float)p[1] * wt;
            a2 += (float)p[2] * wt;
            a3 += (float)p[3] * wt;
        }
        float* o = dst_row_rgba + (size_t)x * 4u;
        o[0] = a0; o[1] = a1; o[2] = a2; o[3] = a3;
#endif
    }
}

static int resize_rgba_exact(const imgk_img_t* src, uint32_t out_w, uint32_t out_h,
                             imgk_filter_t filter, int linear, imgk_img_t* dst)
{
    int rc = imgk_check_dims(out_w, out_h);
    if (rc != IMGK_OK)
        return rc;
    ensure_srgb_luts();
    ResampleSpan *hsp = NULL, *vsp = NULL;
    float *hw = NULL, *vw = NULL;
    int max_ht = 0, max_vt = 0;
    if (build_resample_plan(src->width, out_w, filter, &hsp, &hw, &max_ht) != IMGK_OK)
        return IMGK_ERR_NOMEM;
    if (build_resample_plan(src->height, out_h, filter, &vsp, &vw, &max_vt) != IMGK_OK) {
        free(hsp); free(hw);
        return IMGK_ERR_NOMEM;
    }
    (void)max_ht;

    uint8_t* out_px = NULL;
    if (imgk_alloc_bytes((size_t)out_w * out_h * 4u, 1, 0, (void**)&out_px) != IMGK_OK) {
        free(hsp); free(hw); free(vsp); free(vw);
        return IMGK_ERR_NOMEM;
    }

    size_t ring_rows = (size_t)max_vt + 1u;
    if (ring_rows > src->height)
        ring_rows = src->height;
    size_t row_floats = (size_t)out_w * 4u;
    float* ring = NULL;
    int* ring_idx = NULL;
    if (ring_rows > SIZE_MAX / row_floats
        || imgk_alloc_bytes(ring_rows * row_floats, sizeof(float), 1, (void**)&ring) != IMGK_OK
        || imgk_alloc_bytes(ring_rows, sizeof(int), 0, (void**)&ring_idx) != IMGK_OK) {
        free(ring); free(ring_idx); free(out_px);
        free(hsp); free(hw); free(vsp); free(vw);
        return IMGK_ERR_NOMEM;
    }
    for (size_t i = 0; i < ring_rows; i++)
        ring_idx[i] = -1;

    float* accum = (float*)malloc(row_floats * sizeof(float));
    if (!accum) {
        free(ring); free(ring_idx); free(out_px);
        free(hsp); free(hw); free(vsp); free(vw);
        return IMGK_ERR_NOMEM;
    }

    for (uint32_t y = 0; y < out_h; y++) {
        ResampleSpan sp = vsp[y];
        const float* w = vw + sp.off;
        memset(accum, 0, row_floats * sizeof(float));
        for (int k = 0; k < sp.count; k++) {
            int sy = sp.start + k;
            size_t slot = (size_t)sy % ring_rows;
            float* rbuf = ring + slot * row_floats;
            if (ring_idx[slot] != sy) {
                h_resample_row(src->data + (size_t)sy * src->width * 4u, linear, hsp, hw, out_w, rbuf);
                ring_idx[slot] = sy;
            }
            float wt = w[k];
#if defined(IMGK_NEON)
            float32x4_t wv = vdupq_n_f32(wt);
            size_t n4 = row_floats & ~(size_t)3u;
            for (size_t i = 0; i < n4; i += 4u) {
                float32x4_t av = vld1q_f32(accum + i);
                float32x4_t rv = vld1q_f32(rbuf + i);
                vst1q_f32(accum + i, vmlaq_f32(av, rv, wv));
            }
            for (size_t i = n4; i < row_floats; i++)
                accum[i] += rbuf[i] * wt;
#elif defined(IMGK_AVX2)
            __m256 wv = _mm256_set1_ps(wt);
            size_t n8 = row_floats & ~(size_t)7u;
            for (size_t i = 0; i < n8; i += 8u) {
                __m256 av = _mm256_loadu_ps(accum + i);
                __m256 rv = _mm256_loadu_ps(rbuf + i);
                _mm256_storeu_ps(accum + i, _mm256_add_ps(av, _mm256_mul_ps(rv, wv)));
            }
            for (size_t i = n8; i < row_floats; i++)
                accum[i] += rbuf[i] * wt;
#else
            for (size_t i = 0; i < row_floats; i++)
                accum[i] += rbuf[i] * wt;
#endif
        }
        uint8_t* dst_row = out_px + (size_t)y * out_w * 4u;
        if (linear) {
            for (uint32_t x = 0; x < out_w; x++) {
                const float* a = accum + (size_t)x * 4u;
                uint8_t* o = dst_row + (size_t)x * 4u;
                o[0] = lin_to_srgb_u8(a[0]);
                o[1] = lin_to_srgb_u8(a[1]);
                o[2] = lin_to_srgb_u8(a[2]);
                o[3] = imgk_clamp_u8_f64((double)a[3] * 255.0);
            }
        } else {
            for (uint32_t x = 0; x < out_w; x++) {
                const float* a = accum + (size_t)x * 4u;
                uint8_t* o = dst_row + (size_t)x * 4u;
                o[0] = imgk_clamp_u8_f64((double)a[0]);
                o[1] = imgk_clamp_u8_f64((double)a[1]);
                o[2] = imgk_clamp_u8_f64((double)a[2]);
                o[3] = imgk_clamp_u8_f64((double)a[3]);
            }
        }
    }
    free(accum);
    free(ring);
    free(ring_idx);
    free(hsp); free(hw); free(vsp); free(vw);
    dst->data = out_px;
    dst->width = out_w;
    dst->height = out_h;
    dst->channels = 4;
    dst->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

int imgk_resize(const imgk_img_t* src, const imgk_resize_opts_t* opts, imgk_img_t* dst)
{
    if (!src || !src->data || !opts || !dst)
        return IMGK_ERR_INVAL;
    imgk_img_t tmp_rgba = { 0 };
    const imgk_img_t* rgba = NULL;
    int rc = ensure_rgba4(src, &tmp_rgba, &rgba);
    if (rc != IMGK_OK)
        return rc;

    uint32_t tw = opts->width, th = opts->height;
    if (tw == 0 && th == 0) {
        tw = rgba->width;
        th = rgba->height;
    } else if (tw == 0) {
        tw = (uint32_t)llround((double)rgba->width * (double)th / (double)rgba->height);
        if (tw < 1u) tw = 1u;
    } else if (th == 0) {
        th = (uint32_t)llround((double)rgba->height * (double)tw / (double)rgba->width);
        if (th < 1u) th = 1u;
    }
    rc = imgk_check_dims(tw, th);
    if (rc != IMGK_OK) {
        imgk_img_free(&tmp_rgba);
        return rc;
    }

    if (opts->fit == IMGK_FIT_FILL) {
        rc = resize_rgba_exact(rgba, tw, th, opts->filter, opts->linear_light, dst);
        imgk_img_free(&tmp_rgba);
        return rc;
    }
    if (opts->fit == IMGK_FIT_INSIDE || opts->fit == IMGK_FIT_OUTSIDE) {
        double sx = (double)tw / (double)rgba->width;
        double sy = (double)th / (double)rgba->height;
        double sc = (opts->fit == IMGK_FIT_INSIDE) ? (sx < sy ? sx : sy) : (sx > sy ? sx : sy);
        uint32_t rw = (uint32_t)llround((double)rgba->width * sc);
        uint32_t rh = (uint32_t)llround((double)rgba->height * sc);
        if (rw < 1u) rw = 1u;
        if (rh < 1u) rh = 1u;
        rc = resize_rgba_exact(rgba, rw, rh, opts->filter, opts->linear_light, dst);
        imgk_img_free(&tmp_rgba);
        return rc;
    }
    if (opts->fit == IMGK_FIT_CONTAIN) {
        double sx = (double)tw / (double)rgba->width;
        double sy = (double)th / (double)rgba->height;
        double sc = sx < sy ? sx : sy;
        uint32_t rw = (uint32_t)llround((double)rgba->width * sc);
        uint32_t rh = (uint32_t)llround((double)rgba->height * sc);
        if (rw < 1u) rw = 1u;
        if (rh < 1u) rh = 1u;
        if (rw > tw) rw = tw;
        if (rh > th) rh = th;
        imgk_img_t scaled = { 0 };
        rc = resize_rgba_exact(rgba, rw, rh, opts->filter, opts->linear_light, &scaled);
        imgk_img_free(&tmp_rgba);
        if (rc != IMGK_OK) return rc;
        uint8_t* canvas = NULL;
        rc = imgk_alloc_bytes((size_t)tw * th * 4u, 1, 0, (void**)&canvas);
        if (rc != IMGK_OK) { imgk_img_free(&scaled); return rc; }
        for (size_t i = 0; i < (size_t)tw * th; i++)
            memcpy(canvas + i * 4u, opts->bg, 4);
        uint32_t ox = (uint32_t)llround((double)(tw - rw) * opts->pos_x);
        uint32_t oy = (uint32_t)llround((double)(th - rh) * opts->pos_y);
        for (uint32_t y = 0; y < rh; y++)
            memcpy(canvas + ((size_t)(oy + y) * tw + ox) * 4u, scaled.data + (size_t)y * rw * 4u, (size_t)rw * 4u);
        imgk_img_free(&scaled);
        dst->data = canvas;
        dst->width = tw;
        dst->height = th;
        dst->channels = 4;
        dst->colorspace = IMGK_CS_SRGB;
        return IMGK_OK;
    }

    double sx = (double)tw / (double)rgba->width;
    double sy = (double)th / (double)rgba->height;
    double sc = sx > sy ? sx : sy;
    uint32_t rw = (uint32_t)llround((double)rgba->width * sc);
    uint32_t rh = (uint32_t)llround((double)rgba->height * sc);
    if (rw < tw) rw = tw;
    if (rh < th) rh = th;
    imgk_img_t scaled = { 0 };
    rc = resize_rgba_exact(rgba, rw, rh, opts->filter, opts->linear_light, &scaled);
    imgk_img_free(&tmp_rgba);
    if (rc != IMGK_OK)
        return rc;
    uint32_t cx = (uint32_t)llround((double)(rw - tw) * opts->pos_x);
    uint32_t cy = (uint32_t)llround((double)(rh - th) * opts->pos_y);
    rc = imgk_crop(&scaled, cx, cy, tw, th, dst);
    imgk_img_free(&scaled);
    return rc;
}

int imgk_crop(const imgk_img_t* src, uint32_t left, uint32_t top, uint32_t width, uint32_t height,
              imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    if (width == 0 || height == 0)
        return IMGK_ERR_INVAL;
    if ((uint64_t)left + width > src->width || (uint64_t)top + height > src->height)
        return IMGK_ERR_INVAL;
    int rc = imgk_check_dims(width, height);
    if (rc != IMGK_OK)
        return rc;
    uint8_t* out = NULL;
    size_t row = (size_t)width * src->channels;
    rc = imgk_alloc_bytes((size_t)height * row, 1, 0, (void**)&out);
    if (rc != IMGK_OK)
        return rc;
    for (uint32_t y = 0; y < height; y++) {
        const uint8_t* srow = src->data + ((size_t)(top + y) * src->width + left) * src->channels;
        memcpy(out + (size_t)y * row, srow, row);
    }
    dst->data = out;
    dst->width = width;
    dst->height = height;
    dst->channels = src->channels;
    dst->colorspace = src->colorspace;
    return IMGK_OK;
}

int imgk_rotate_ortho(const imgk_img_t* src, int deg, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    int d = ((deg % 360) + 360) % 360;
    if (d != 0 && d != 90 && d != 180 && d != 270)
        return IMGK_ERR_INVAL;
    uint32_t nw = (d == 90 || d == 270) ? src->height : src->width;
    uint32_t nh = (d == 90 || d == 270) ? src->width : src->height;
    uint32_t ch = src->channels;
    uint8_t* out = NULL;
    int rc = imgk_alloc_bytes((size_t)nw * nh * ch, 1, 0, (void**)&out);
    if (rc != IMGK_OK)
        return rc;
    if (d == 0) {
        memcpy(out, src->data, (size_t)nw * nh * ch);
    } else if (d == 90) {
        for (uint32_t y = 0; y < src->height; y++) {
            uint32_t dx = src->height - 1u - y;
            for (uint32_t x = 0; x < src->width; x++)
                memcpy(out + ((size_t)x * nw + dx) * ch, src->data + ((size_t)y * src->width + x) * ch, ch);
        }
    } else if (d == 180) {
        for (uint32_t y = 0; y < src->height; y++) {
            const uint8_t* srow = src->data + (size_t)y * src->width * ch;
            uint8_t* drow = out + (size_t)(src->height - 1u - y) * nw * ch;
            for (uint32_t x = 0; x < src->width; x++)
                memcpy(drow + (size_t)(src->width - 1u - x) * ch, srow + (size_t)x * ch, ch);
        }
    } else {
        for (uint32_t y = 0; y < src->height; y++) {
            for (uint32_t x = 0; x < src->width; x++) {
                uint32_t dy = src->width - 1u - x;
                memcpy(out + ((size_t)dy * nw + y) * ch, src->data + ((size_t)y * src->width + x) * ch, ch);
            }
        }
    }
    dst->data = out;
    dst->width = nw;
    dst->height = nh;
    dst->channels = ch;
    dst->colorspace = src->colorspace;
    return IMGK_OK;
}

int imgk_flip(const imgk_img_t* src, int vertical, int horizontal, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    uint32_t w = src->width, h = src->height, ch = src->channels;
    uint8_t* out = NULL;
    int rc = imgk_alloc_bytes((size_t)w * h * ch, 1, 0, (void**)&out);
    if (rc != IMGK_OK)
        return rc;
    for (uint32_t y = 0; y < h; y++) {
        uint32_t sy = vertical ? (h - 1u - y) : y;
        const uint8_t* srow = src->data + (size_t)sy * w * ch;
        uint8_t* drow = out + (size_t)y * w * ch;
        if (!horizontal) {
            memcpy(drow, srow, (size_t)w * ch);
        } else {
            for (uint32_t x = 0; x < w; x++)
                memcpy(drow + (size_t)x * ch, srow + (size_t)(w - 1u - x) * ch, ch);
        }
    }
    dst->data = out;
    dst->width = w;
    dst->height = h;
    dst->channels = ch;
    dst->colorspace = src->colorspace;
    return IMGK_OK;
}

static void affine_nearest(const imgk_img_t* rgba, double inv0, double inv1, double inv2, double inv3,
                           double cx_in, double cy_in, double cx_out, double cy_out, double tx, double ty,
                           const uint8_t bgp[4], uint32_t out_w, uint32_t out_h, uint8_t* out)
{
    double max_fx = (double)rgba->width - 0.5;
    double max_fy = (double)rgba->height - 0.5;
    for (uint32_t y = 0; y < out_h; y++) {
        double dy = ((double)y + 0.5) - cy_out - ty;
        uint8_t* drow = out + (size_t)y * out_w * 4u;
        for (uint32_t x = 0; x < out_w; x++) {
            double dx = ((double)x + 0.5) - cx_out - tx;
            double fx = inv0 * dx + inv1 * dy + cx_in - 0.5;
            double fy = inv2 * dx + inv3 * dy + cy_in - 0.5;
            uint8_t* dst = drow + (size_t)x * 4u;
            if (fx < -0.5 || fy < -0.5 || fx > max_fx || fy > max_fy) {
                memcpy(dst, bgp, 4);
                continue;
            }
            int ix = (int)llround(fx);
            int iy = (int)llround(fy);
            if (ix < 0 || iy < 0 || ix >= (int)rgba->width || iy >= (int)rgba->height)
                memcpy(dst, bgp, 4);
            else
                memcpy(dst, rgba->data + ((size_t)iy * rgba->width + (size_t)ix) * 4u, 4);
        }
    }
}

static void affine_bilinear(const imgk_img_t* rgba, double inv0, double inv1, double inv2, double inv3,
                            double cx_in, double cy_in, double cx_out, double cy_out, double tx, double ty,
                            const uint8_t bgp[4], uint32_t out_w, uint32_t out_h, uint8_t* out)
{
    double max_fx = (double)rgba->width - 0.5;
    double max_fy = (double)rgba->height - 0.5;
    for (uint32_t y = 0; y < out_h; y++) {
        double dy = ((double)y + 0.5) - cy_out - ty;
        uint8_t* drow = out + (size_t)y * out_w * 4u;
        for (uint32_t x = 0; x < out_w; x++) {
            double dx = ((double)x + 0.5) - cx_out - tx;
            double fx = inv0 * dx + inv1 * dy + cx_in - 0.5;
            double fy = inv2 * dx + inv3 * dy + cy_in - 0.5;
            uint8_t* dst = drow + (size_t)x * 4u;
            if (fx < -0.5 || fy < -0.5 || fx > max_fx || fy > max_fy) {
                memcpy(dst, bgp, 4);
                continue;
            }
            int x0 = (int)floor(fx), y0 = (int)floor(fy);
            double u = fx - x0, v = fy - y0;
            double acc[4] = { 0, 0, 0, 0 };
            for (int j = 0; j < 2; j++) {
                double wy = (j == 0) ? (1.0 - v) : v;
                int iy = y0 + j;
                for (int i = 0; i < 2; i++) {
                    double w = wy * ((i == 0) ? (1.0 - u) : u);
                    int ix = x0 + i;
                    const uint8_t* p = (ix >= 0 && iy >= 0 && ix < (int)rgba->width && iy < (int)rgba->height)
                        ? (rgba->data + ((size_t)iy * rgba->width + (size_t)ix) * 4u)
                        : bgp;
                    for (int c = 0; c < 4; c++) acc[c] += p[c] * w;
                }
            }
            for (int c = 0; c < 4; c++) dst[c] = imgk_clamp_u8_f64(acc[c]);
        }
    }
}

static void affine_filtered(const imgk_img_t* rgba, double inv0, double inv1, double inv2, double inv3,
                            double cx_in, double cy_in, double cx_out, double cy_out, double tx, double ty,
                            const uint8_t bgp[4], imgk_filter_t filter, uint32_t out_w, uint32_t out_h, uint8_t* out)
{
    double r = 2.0, r_u = 0.0;
    filter_weight(filter, 0.0, &r);
    int ir = (int)ceil(r);
    double max_fx = (double)rgba->width - 0.5;
    double max_fy = (double)rgba->height - 0.5;
    for (uint32_t y = 0; y < out_h; y++) {
        double dy = ((double)y + 0.5) - cy_out - ty;
        uint8_t* drow = out + (size_t)y * out_w * 4u;
        for (uint32_t x = 0; x < out_w; x++) {
            double dx = ((double)x + 0.5) - cx_out - tx;
            double fx = inv0 * dx + inv1 * dy + cx_in - 0.5;
            double fy = inv2 * dx + inv3 * dy + cy_in - 0.5;
            uint8_t* dst = drow + (size_t)x * 4u;
            if (fx < -0.5 || fy < -0.5 || fx > max_fx || fy > max_fy) {
                memcpy(dst, bgp, 4);
                continue;
            }
            int cx = (int)floor(fx), cy = (int)floor(fy);
            double acc[4] = { 0, 0, 0, 0 }, wsum = 0.0;
            for (int j = -ir; j <= ir; j++) {
                double wy = filter_weight(filter, (double)(cy + j) - fy, &r_u);
                if (fabs(wy) < 1e-9) continue;
                int iy = cy + j;
                for (int i = -ir; i <= ir; i++) {
                    double wx = filter_weight(filter, (double)(cx + i) - fx, &r_u);
                    double w = wx * wy;
                    if (fabs(w) < 1e-9) continue;
                    int ix = cx + i;
                    const uint8_t* p = (ix >= 0 && iy >= 0 && ix < (int)rgba->width && iy < (int)rgba->height)
                        ? (rgba->data + ((size_t)iy * rgba->width + (size_t)ix) * 4u)
                        : bgp;
                    for (int c = 0; c < 4; c++) acc[c] += p[c] * w;
                    wsum += w;
                }
            }
            if (fabs(wsum) > 1e-9) {
                for (int c = 0; c < 4; c++) dst[c] = imgk_clamp_u8_f64(acc[c] / wsum);
            } else {
                memcpy(dst, bgp, 4);
            }
        }
    }
}

int imgk_affine(const imgk_img_t* src, const double m[4], double tx, double ty,
                const uint8_t bg[4], imgk_filter_t filter,
                uint32_t out_w, uint32_t out_h, imgk_img_t* dst)
{
    if (!src || !src->data || !m || !dst)
        return IMGK_ERR_INVAL;
    double det = m[0] * m[3] - m[1] * m[2];
    if (fabs(det) < 1e-12)
        return IMGK_ERR_INVAL;

    imgk_img_t tmp_rgba = { 0 };
    const imgk_img_t* rgba = NULL;
    int rc = ensure_rgba4(src, &tmp_rgba, &rgba);
    if (rc != IMGK_OK)
        return rc;

    double w_in = (double)rgba->width, h_in = (double)rgba->height;
    double cx_in = w_in * 0.5, cy_in = h_in * 0.5;
    if (out_w == 0 || out_h == 0) {
        double xs[4] = { 0, w_in, 0, w_in }, ys[4] = { 0, 0, h_in, h_in };
        double mnx = 1e30, mxx = -1e30, mny = 1e30, mxy = -1e30;
        for (int i = 0; i < 4; i++) {
            double rx = xs[i] - cx_in, ry = ys[i] - cy_in;
            double ox = m[0] * rx + m[1] * ry;
            double oy = m[2] * rx + m[3] * ry;
            if (ox < mnx) mnx = ox;
            if (ox > mxx) mxx = ox;
            if (oy < mny) mny = oy;
            if (oy > mxy) mxy = oy;
        }
        if (out_w == 0) out_w = (uint32_t)ceil(mxx - mnx);
        if (out_h == 0) out_h = (uint32_t)ceil(mxy - mny);
        if (out_w < 1u) out_w = 1u;
        if (out_h < 1u) out_h = 1u;
    }
    rc = imgk_check_dims(out_w, out_h);
    if (rc != IMGK_OK) { imgk_img_free(&tmp_rgba); return rc; }

    uint8_t* out = NULL;
    rc = imgk_alloc_bytes((size_t)out_w * out_h * 4u, 1, 0, (void**)&out);
    if (rc != IMGK_OK) { imgk_img_free(&tmp_rgba); return rc; }

    double inv0 =  m[3] / det, inv1 = -m[1] / det;
    double inv2 = -m[2] / det, inv3 =  m[0] / det;
    double cx_out = (double)out_w * 0.5, cy_out = (double)out_h * 0.5;
    uint8_t def_bg[4] = { 0, 0, 0, 0 };
    const uint8_t* bgp = bg ? bg : def_bg;

    if (filter == IMGK_FILTER_NEAREST) {
        affine_nearest(rgba, inv0, inv1, inv2, inv3, cx_in, cy_in, cx_out, cy_out, tx, ty, bgp, out_w, out_h, out);
    } else if (filter == IMGK_FILTER_BILINEAR) {
        affine_bilinear(rgba, inv0, inv1, inv2, inv3, cx_in, cy_in, cx_out, cy_out, tx, ty, bgp, out_w, out_h, out);
    } else {
        affine_filtered(rgba, inv0, inv1, inv2, inv3, cx_in, cy_in, cx_out, cy_out, tx, ty, bgp, filter, out_w, out_h, out);
    }
    imgk_img_free(&tmp_rgba);
    dst->data = out;
    dst->width = out_w;
    dst->height = out_h;
    dst->channels = 4;
    dst->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

int imgk_auto_orient(const imgk_img_t* src, uint32_t orientation, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    if (orientation <= 1u || orientation > 8u)
        return imgk_flip(src, 0, 0, dst);
    if (orientation == 2u) return imgk_flip(src, 0, 1, dst);
    if (orientation == 3u) return imgk_rotate_ortho(src, 180, dst);
    if (orientation == 4u) return imgk_flip(src, 1, 0, dst);
    if (orientation == 6u) return imgk_rotate_ortho(src, 90, dst);
    if (orientation == 8u) return imgk_rotate_ortho(src, 270, dst);
    imgk_img_t tmp = { 0 };
    int rc = imgk_rotate_ortho(src, orientation == 5u ? 90 : 270, &tmp);
    if (rc != IMGK_OK) return rc;
    rc = imgk_flip(&tmp, 0, 1, dst);
    imgk_img_free(&tmp);
    return rc;
}

int imgk_blur(const imgk_img_t* src, double sigma, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    if (sigma <= 0.0)
        return imgk_flip(src, 0, 0, dst);
    if (sigma > 100.0) sigma = 100.0;
    imgk_img_t tmp_rgba = { 0 };
    const imgk_img_t* rgba = NULL;
    int rc = ensure_rgba4(src, &tmp_rgba, &rgba);
    if (rc != IMGK_OK) return rc;

    int rad = (int)ceil(sigma * 3.0);
    if (rad < 1) rad = 1;
    int ksz = 2 * rad + 1;
    float* kern = (float*)malloc((size_t)ksz * sizeof(float));
    float* horiz = NULL;
    uint8_t* out = NULL;
    if (!kern || imgk_alloc_bytes((size_t)rgba->width * rgba->height * 4u, sizeof(float), 0, (void**)&horiz) != IMGK_OK
        || imgk_alloc_bytes((size_t)rgba->width * rgba->height * 4u, 1, 0, (void**)&out) != IMGK_OK) {
        free(kern); free(horiz); free(out); imgk_img_free(&tmp_rgba);
        return IMGK_ERR_NOMEM;
    }
    double sum = 0.0;
    for (int i = -rad; i <= rad; i++) {
        double v = exp(-((double)i * i) / (2.0 * sigma * sigma));
        kern[i + rad] = (float)v;
        sum += v;
    }
    for (int i = 0; i < ksz; i++) kern[i] /= (float)sum;

    uint32_t w = rgba->width, h = rgba->height;
    for (uint32_t y = 0; y < h; y++) {
        const uint8_t* srow = rgba->data + (size_t)y * w * 4u;
        float* hrow = horiz + (size_t)y * w * 4u;
        for (uint32_t x = 0; x < w; x++) {
            float a0 = 0, a1 = 0, a2 = 0, a3 = 0;
            for (int k = -rad; k <= rad; k++) {
                int sx = (int)x + k;
                if (sx < 0) sx = 0;
                if (sx >= (int)w) sx = (int)w - 1;
                float wt = kern[k + rad];
                const uint8_t* p = srow + (size_t)sx * 4u;
                a0 += p[0] * wt; a1 += p[1] * wt; a2 += p[2] * wt; a3 += p[3] * wt;
            }
            hrow[(size_t)x * 4u] = a0; hrow[(size_t)x * 4u + 1u] = a1;
            hrow[(size_t)x * 4u + 2u] = a2; hrow[(size_t)x * 4u + 3u] = a3;
        }
    }
    for (uint32_t y = 0; y < h; y++) {
        uint8_t* drow = out + (size_t)y * w * 4u;
        for (uint32_t x = 0; x < w; x++) {
            float a0 = 0, a1 = 0, a2 = 0, a3 = 0;
            for (int k = -rad; k <= rad; k++) {
                int sy = (int)y + k;
                if (sy < 0) sy = 0;
                if (sy >= (int)h) sy = (int)h - 1;
                float wt = kern[k + rad];
                const float* p = horiz + ((size_t)sy * w + x) * 4u;
                a0 += p[0] * wt; a1 += p[1] * wt; a2 += p[2] * wt; a3 += p[3] * wt;
            }
            drow[(size_t)x * 4u] = imgk_clamp_u8_f64((double)a0);
            drow[(size_t)x * 4u + 1u] = imgk_clamp_u8_f64((double)a1);
            drow[(size_t)x * 4u + 2u] = imgk_clamp_u8_f64((double)a2);
            drow[(size_t)x * 4u + 3u] = imgk_clamp_u8_f64((double)a3);
        }
    }
    free(kern);
    free(horiz);
    imgk_img_free(&tmp_rgba);
    dst->data = out;
    dst->width = w;
    dst->height = h;
    dst->channels = 4;
    dst->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

int imgk_sharpen(const imgk_img_t* src, double sigma, double flat, double jagged, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    if (sigma <= 0.0) sigma = 1.0;
    imgk_img_t blurred = { 0 };
    int rc = imgk_blur(src, sigma, &blurred);
    if (rc != IMGK_OK) return rc;
    imgk_img_t tmp_rgba = { 0 };
    const imgk_img_t* rgba = NULL;
    rc = ensure_rgba4(src, &tmp_rgba, &rgba);
    if (rc != IMGK_OK) { imgk_img_free(&blurred); return rc; }

    size_t npix = (size_t)rgba->width * rgba->height;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes(npix * 4u, 1, 0, (void**)&out);
    if (rc != IMGK_OK) { imgk_img_free(&blurred); imgk_img_free(&tmp_rgba); return rc; }

    for (size_t i = 0; i < npix; i++) {
        for (int c = 0; c < 3; c++) {
            double s = rgba->data[i * 4u + (size_t)c];
            double b = blurred.data[i * 4u + (size_t)c];
            double diff = s - b;
            double gain = (fabs(diff) < 8.0) ? flat : jagged;
            out[i * 4u + (size_t)c] = imgk_clamp_u8_f64(s + diff * gain);
        }
        out[i * 4u + 3u] = rgba->data[i * 4u + 3u];
    }
    imgk_img_free(&blurred);
    imgk_img_free(&tmp_rgba);
    dst->data = out;
    dst->width = rgba->width;
    dst->height = rgba->height;
    dst->channels = 4;
    dst->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static uint8_t hist_median_val(const uint32_t hist[256], uint32_t target)
{
    uint32_t acc = 0;
    for (int i = 0; i < 256; i++) {
        acc += hist[i];
        if (acc > target)
            return (uint8_t)i;
    }
    return 255;
}

int imgk_median(const imgk_img_t* src, uint32_t radius, imgk_img_t* dst)
{
    if (!src || !src->data || !dst)
        return IMGK_ERR_INVAL;
    if (radius == 0)
        return imgk_flip(src, 0, 0, dst);
    if (radius > 32u) radius = 32u;
    imgk_img_t tmp_rgba = { 0 };
    const imgk_img_t* rgba = NULL;
    int rc = ensure_rgba4(src, &tmp_rgba, &rgba);
    if (rc != IMGK_OK) return rc;

    uint32_t w = rgba->width, h = rgba->height;
    uint8_t* out = NULL;
    rc = imgk_alloc_bytes((size_t)w * h * 4u, 1, 0, (void**)&out);
    if (rc != IMGK_OK) { imgk_img_free(&tmp_rgba); return rc; }

    int r = (int)radius;
    uint32_t win_sz = (uint32_t)((2 * r + 1) * (2 * r + 1));
    uint32_t half = win_sz / 2u;

    for (uint32_t y = 0; y < h; y++) {
        uint32_t hist[4][256];
        memset(hist, 0, sizeof(hist));
        for (int dy = -r; dy <= r; dy++) {
            int sy = (int)y + dy;
            if (sy < 0) sy = 0;
            if (sy >= (int)h) sy = (int)h - 1;
            for (int dx = -r; dx <= r; dx++) {
                int sx = dx < 0 ? 0 : (dx >= (int)w ? (int)w - 1 : dx);
                const uint8_t* p = rgba->data + ((size_t)sy * w + (size_t)sx) * 4u;
                for (int c = 0; c < 4; c++) hist[c][p[c]]++;
            }
        }
        for (uint32_t x = 0; x < w; x++) {
            uint8_t* o = out + ((size_t)y * w + x) * 4u;
            for (int c = 0; c < 4; c++)
                o[c] = hist_median_val(hist[c], half);
            if (x + 1u < w) {
                int rx_out = (int)x - r;
                if (rx_out < 0) rx_out = 0;
                int rx_in = (int)x + r + 1;
                if (rx_in >= (int)w) rx_in = (int)w - 1;
                for (int dy = -r; dy <= r; dy++) {
                    int sy = (int)y + dy;
                    if (sy < 0) sy = 0;
                    if (sy >= (int)h) sy = (int)h - 1;
                    const uint8_t* po = rgba->data + ((size_t)sy * w + (size_t)rx_out) * 4u;
                    const uint8_t* pi = rgba->data + ((size_t)sy * w + (size_t)rx_in) * 4u;
                    for (int c = 0; c < 4; c++) {
                        hist[c][po[c]]--;
                        hist[c][pi[c]]++;
                    }
                }
            }
        }
    }
    imgk_img_free(&tmp_rgba);
    dst->data = out;
    dst->width = w;
    dst->height = h;
    dst->channels = 4;
    dst->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static void composite_contig_span(imgk_blend_t blend, const uint8_t* sp, uint8_t* dp,
                                  uint32_t count, double opacity)
{
    switch (blend) {
    case IMGK_BLEND_OVER:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double oa = sa + da * (1.0 - sa);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sr * sa + dr * da * (1.0 - sa)) / oa;
                cg = (sg * sa + dg * da * (1.0 - sa)) / oa;
                cb = (sb * sa + db * da * (1.0 - sa)) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_IN:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sa = (sp[3] / 255.0) * opacity, da = dp[3] / 255.0;
            dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
            dp[3] = imgk_clamp_u8_f64((sa * da) * 255.0);
        }
        break;
    case IMGK_BLEND_OUT:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sa = (sp[3] / 255.0) * opacity, da = dp[3] / 255.0;
            dp[0] = sp[0]; dp[1] = sp[1]; dp[2] = sp[2];
            dp[3] = imgk_clamp_u8_f64((sa * (1.0 - da)) * 255.0);
        }
        break;
    case IMGK_BLEND_ATOP:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double oa = da, cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sr * sa * da + dr * da * (1.0 - sa)) / oa;
                cg = (sg * sa * da + dg * da * (1.0 - sa)) / oa;
                cb = (sb * sa * da + db * da * (1.0 - sa)) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_XOR:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double oa = sa * (1.0 - da) + da * (1.0 - sa);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sr * sa * (1.0 - da) + dr * da * (1.0 - sa)) / oa;
                cg = (sg * sa * (1.0 - da) + dg * da * (1.0 - sa)) / oa;
                cb = (sb * sa * (1.0 - da) + db * da * (1.0 - sa)) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_DEST_OVER:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double oa = da + sa * (1.0 - da);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (dr * da + sr * sa * (1.0 - da)) / oa;
                cg = (dg * da + sg * sa * (1.0 - da)) / oa;
                cb = (db * da + sb * sa * (1.0 - da)) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_SCREEN:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double br = sr + dr - sr * dr, bg = sg + dg - sg * dg, bb = sb + db - sb * db;
            double oa = sa + da * (1.0 - sa);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) / oa;
                cg = (sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) / oa;
                cb = (sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_ADD:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double br = sr + dr, bg = sg + dg, bb = sb + db;
            if (br > 1.0) br = 1.0;
            if (bg > 1.0) bg = 1.0;
            if (bb > 1.0) bb = 1.0;
            double oa = sa + da * (1.0 - sa);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) / oa;
                cg = (sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) / oa;
                cb = (sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    case IMGK_BLEND_MULTIPLY:
        for (uint32_t i = 0; i < count; i++, sp += 4u, dp += 4u) {
            double sr = sp[0] / 255.0, sg = sp[1] / 255.0, sb = sp[2] / 255.0, sa = (sp[3] / 255.0) * opacity;
            double dr = dp[0] / 255.0, dg = dp[1] / 255.0, db = dp[2] / 255.0, da = dp[3] / 255.0;
            double br = sr * dr, bg = sg * dg, bb = sb * db;
            double oa = sa + da * (1.0 - sa);
            double cr = 0.0, cg = 0.0, cb = 0.0;
            if (oa > 1e-9) {
                cr = (sa * (1.0 - da) * sr + sa * da * br + (1.0 - sa) * da * dr) / oa;
                cg = (sa * (1.0 - da) * sg + sa * da * bg + (1.0 - sa) * da * dg) / oa;
                cb = (sa * (1.0 - da) * sb + sa * da * bb + (1.0 - sa) * da * db) / oa;
            }
            dp[0] = imgk_clamp_u8_f64(cr * 255.0);
            dp[1] = imgk_clamp_u8_f64(cg * 255.0);
            dp[2] = imgk_clamp_u8_f64(cb * 255.0);
            dp[3] = imgk_clamp_u8_f64(oa * 255.0);
        }
        break;
    }
}

int imgk_composite(const imgk_img_t* dst_in, const imgk_img_t* overlay,
                   int32_t left, int32_t top, imgk_blend_t blend, double opacity, int tile,
                   imgk_img_t* out)
{
    if (!dst_in || !dst_in->data || !overlay || !overlay->data || !out)
        return IMGK_ERR_INVAL;
    imgk_img_t td = { 0 }, to = { 0 };
    const imgk_img_t *d = NULL, *s = NULL;
    int rc = ensure_rgba4(dst_in, &td, &d);
    if (rc != IMGK_OK) return rc;
    rc = ensure_rgba4(overlay, &to, &s);
    if (rc != IMGK_OK) { imgk_img_free(&td); return rc; }

    size_t bytes = (size_t)d->width * d->height * 4u;
    uint8_t* px = NULL;
    rc = imgk_alloc_bytes(bytes, 1, 0, (void**)&px);
    if (rc != IMGK_OK) { imgk_img_free(&td); imgk_img_free(&to); return rc; }
    memcpy(px, d->data, bytes);
    if (opacity < 0.0) opacity = 0.0;
    if (opacity > 1.0) opacity = 1.0;

    if (tile && s->width > 0 && s->height > 0) {
        int64_t sx0_init = (-(int64_t)left) % (int64_t)s->width;
        if (sx0_init < 0) sx0_init += (int64_t)s->width;
        for (uint32_t y = 0; y < d->height; y++) {
            int64_t sy = ((int64_t)y - top) % (int64_t)s->height;
            if (sy < 0) sy += (int64_t)s->height;
            const uint8_t* s_row = s->data + (size_t)sy * s->width * 4u;
            uint8_t* d_row = px + (size_t)y * d->width * 4u;
            uint32_t sx0 = (uint32_t)sx0_init;
            uint32_t x = 0;
            while (x < d->width) {
                uint32_t span = s->width - sx0;
                uint32_t rem = d->width - x;
                if (span > rem) span = rem;
                composite_contig_span(blend, s_row + (size_t)sx0 * 4u, d_row + (size_t)x * 4u, span, opacity);
                x += span;
                sx0 = 0;
            }
        }
    } else if (s->width > 0 && s->height > 0) {
        int64_t x0_s = left > 0 ? (int64_t)left : 0;
        int64_t y0_s = top > 0 ? (int64_t)top : 0;
        int64_t x1_s = (int64_t)d->width < (int64_t)left + (int64_t)s->width
            ? (int64_t)d->width : (int64_t)left + (int64_t)s->width;
        int64_t y1_s = (int64_t)d->height < (int64_t)top + (int64_t)s->height
            ? (int64_t)d->height : (int64_t)top + (int64_t)s->height;
        if (x0_s < x1_s && y0_s < y1_s) {
            uint32_t x0 = (uint32_t)x0_s;
            uint32_t span = (uint32_t)(x1_s - x0_s);
            uint32_t sx_off = (uint32_t)(x0_s - left);
            for (uint32_t y = (uint32_t)y0_s; y < (uint32_t)y1_s; y++) {
                uint32_t sy = (uint32_t)((int64_t)y - top);
                const uint8_t* sp = s->data + ((size_t)sy * s->width + sx_off) * 4u;
                uint8_t* dp = px + ((size_t)y * d->width + x0) * 4u;
                composite_contig_span(blend, sp, dp, span, opacity);
            }
        }
    }
    imgk_img_free(&td);
    imgk_img_free(&to);
    out->data = px;
    out->width = d->width;
    out->height = d->height;
    out->channels = 4;
    out->colorspace = IMGK_CS_SRGB;
    return IMGK_OK;
}

static int cmp_f64(const void* a, const void* b)
{
    double da = *(const double*)a, db = *(const double*)b;
    return (da > db) - (da < db);
}

static int luma_downsample(const imgk_img_t* src, uint32_t w, uint32_t h, double* out)
{
    imgk_img_t gray = { 0 }, tiny = { 0 };
    int rc = imgk_convert_colorspace(src, IMGK_CS_GRAYSCALE, &gray);
    if (rc != IMGK_OK) return rc;
    imgk_resize_opts_t ro = { 0 };
    ro.width = w;
    ro.height = h;
    ro.fit = IMGK_FIT_FILL;
    ro.filter = IMGK_FILTER_BILINEAR;
    rc = imgk_resize(&gray, &ro, &tiny);
    imgk_img_free(&gray);
    if (rc != IMGK_OK) return rc;
    for (uint32_t i = 0; i < w * h; i++)
        out[i] = (double)tiny.data[(size_t)i * tiny.channels];
    imgk_img_free(&tiny);
    return IMGK_OK;
}

int imgk_phash(const imgk_img_t* src, uint64_t* out_hash)
{
    if (!src || !src->data || !out_hash)
        return IMGK_ERR_INVAL;
    double pix[32 * 32];
    int rc = luma_downsample(src, 32, 32, pix);
    if (rc != IMGK_OK) return rc;

    double cos_t[32][32];
    for (int k = 0; k < 32; k++)
        for (int n = 0; n < 32; n++)
            cos_t[k][n] = cos((M_PI * (2.0 * n + 1.0) * k) / 64.0);

    double tmp[32 * 8];
    for (int y = 0; y < 32; y++) {
        for (int u = 0; u < 8; u++) {
            double s = 0.0;
            for (int x = 0; x < 32; x++)
                s += pix[y * 32 + x] * cos_t[u][x];
            tmp[y * 8 + u] = s;
        }
    }
    double vals[64];
    double sorted[64];
    for (int v = 0; v < 8; v++) {
        for (int u = 0; u < 8; u++) {
            double s = 0.0;
            for (int y = 0; y < 32; y++)
                s += tmp[y * 8 + u] * cos_t[v][y];
            vals[v * 8 + u] = s;
            sorted[v * 8 + u] = s;
        }
    }
    sorted[0] = sorted[1];
    qsort(sorted + 1, 63, sizeof(double), cmp_f64);
    double med = sorted[32];
    uint64_t h = 0;
    for (int i = 0; i < 64; i++) {
        if (vals[i] > med)
            h |= (1ull << (63 - i));
    }
    *out_hash = h;
    return IMGK_OK;
}

int imgk_dhash(const imgk_img_t* src, uint64_t* out_hash)
{
    if (!src || !src->data || !out_hash)
        return IMGK_ERR_INVAL;
    double pix[9 * 8];
    int rc = luma_downsample(src, 9, 8, pix);
    if (rc != IMGK_OK) return rc;
    uint64_t h = 0;
    int bit = 63;
    for (int y = 0; y < 8; y++) {
        for (int x = 0; x < 8; x++) {
            if (pix[y * 9 + x] < pix[y * 9 + x + 1])
                h |= (1ull << bit);
            bit--;
        }
    }
    *out_hash = h;
    return IMGK_OK;
}

uint32_t imgk_hamming(uint64_t a, uint64_t b)
{
    uint64_t x = a ^ b;
#if defined(__GNUC__) || defined(__clang__)
    return (uint32_t)__builtin_popcountll(x);
#else
    uint32_t c = 0;
    while (x) { x &= (x - 1ull); c++; }
    return c;
#endif
}
