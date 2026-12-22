#include "../dyn-canvask.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static uint8_t clamp_u8(double v)
{
    if (!isfinite(v) || v <= 0.0) return 0;
    if (v >= 255.0) return 255;
    return (uint8_t)llround(v);
}

static double clamp01(double v)
{
    if (!isfinite(v) || v <= 0.0) return 0.0;
    if (v >= 1.0) return 1.0;
    return v;
}

static uint8_t lin_to_srgb_u8(double c)
{
    c = clamp01(c);
    double s = (c <= 0.0031308) ? (12.92 * c) : (1.055 * pow(c, 1.0 / 2.4) - 0.055);
    return clamp_u8(s * 255.0);
}

typedef struct {
    const char* name;
    uint32_t rgb;
} CssNamedColor;

static const CssNamedColor CSS_COLORS[] = {
    {"aliceblue", 0xF0F8FFu}, {"antiquewhite", 0xFAEBD7u}, {"aqua", 0x00FFFFu},
    {"aquamarine", 0x7FFFD4u}, {"azure", 0xF0FFFFu}, {"beige", 0xF5F5DCu},
    {"bisque", 0xFFE4C4u}, {"black", 0x000000u}, {"blanchedalmond", 0xFFEBCDu},
    {"blue", 0x0000FFu}, {"blueviolet", 0x8A2BE2u}, {"brown", 0xA52A2Au},
    {"burlywood", 0xDEB887u}, {"cadetblue", 0x5F9EA0u}, {"chartreuse", 0x7FFF00u},
    {"chocolate", 0xD2691Eu}, {"coral", 0xFF7F50u}, {"cornflowerblue", 0x6495EDu},
    {"cornsilk", 0xFFF8DCu}, {"crimson", 0xDC143Cu}, {"cyan", 0x00FFFFu},
    {"darkblue", 0x00008Bu}, {"darkcyan", 0x008B8Bu}, {"darkgoldenrod", 0xB8860Bu},
    {"darkgray", 0xA9A9A9u}, {"darkgreen", 0x006400u}, {"darkgrey", 0xA9A9A9u},
    {"darkkhaki", 0xBDB76Bu}, {"darkmagenta", 0x8B008Bu}, {"darkolivegreen", 0x556B2Fu},
    {"darkorange", 0xFF8C00u}, {"darkorchid", 0x9932CCu}, {"darkred", 0x8B0000u},
    {"darksalmon", 0xE9967Au}, {"darkseagreen", 0x8FBC8Fu}, {"darkslateblue", 0x483D8Bu},
    {"darkslategray", 0x2F4F4Fu}, {"darkslategrey", 0x2F4F4Fu}, {"darkturquoise", 0x00CED1u},
    {"darkviolet", 0x9400D3u}, {"deeppink", 0xFF1493u}, {"deepskyblue", 0x00BFFFu},
    {"dimgray", 0x696969u}, {"dimgrey", 0x696969u}, {"dodgerblue", 0x1E90FFu},
    {"firebrick", 0xB22222u}, {"floralwhite", 0xFFFAF0u}, {"forestgreen", 0x228B22u},
    {"fuchsia", 0xFF00FFu}, {"gainsboro", 0xDCDCDCu}, {"ghostwhite", 0xF8F8FFu},
    {"gold", 0xFFD700u}, {"goldenrod", 0xDAA520u}, {"gray", 0x808080u},
    {"green", 0x008000u}, {"greenyellow", 0xADFF2Fu}, {"grey", 0x808080u},
    {"honeydew", 0xF0FFF0u}, {"hotpink", 0xFF69B4u}, {"indianred", 0xCD5C5Cu},
    {"indigo", 0x4B0082u}, {"ivory", 0xFFFFF0u}, {"khaki", 0xF0E68Cu},
    {"lavender", 0xE6E6FAu}, {"lavenderblush", 0xFFF0F5u}, {"lawngreen", 0x7CFC00u},
    {"lemonchiffon", 0xFFFACDu}, {"lightblue", 0xADD8E6u}, {"lightcoral", 0xF08080u},
    {"lightcyan", 0xE0FFFFu}, {"lightgoldenrodyellow", 0xFAFAD2u}, {"lightgray", 0xD3D3D3u},
    {"lightgreen", 0x90EE90u}, {"lightgrey", 0xD3D3D3u}, {"lightpink", 0xFFB6C1u},
    {"lightsalmon", 0xFFA07Au}, {"lightseagreen", 0x20B2AAu}, {"lightskyblue", 0x87CEFAu},
    {"lightslategray", 0x778899u}, {"lightslategrey", 0x778899u}, {"lightsteelblue", 0xB0C4DEu},
    {"lightyellow", 0xFFFFE0u}, {"lime", 0x00FF00u}, {"limegreen", 0x32CD32u},
    {"linen", 0xFAF0E6u}, {"magenta", 0xFF00FFu}, {"maroon", 0x800000u},
    {"mediumaquamarine", 0x66CDAAu}, {"mediumblue", 0x0000CDu}, {"mediumorchid", 0xBA55D3u},
    {"mediumpurple", 0x9370DBu}, {"mediumseagreen", 0x3CB371u}, {"mediumslateblue", 0x7B68EEu},
    {"mediumspringgreen", 0x00FA9Au}, {"mediumturquoise", 0x48D1CCu}, {"mediumvioletred", 0xC71585u},
    {"midnightblue", 0x191970u}, {"mintcream", 0xF5FFFAu}, {"mistyrose", 0xFFE4E1u},
    {"moccasin", 0xFFE4B5u}, {"navajowhite", 0xFFDEADu}, {"navy", 0x000080u},
    {"oldlace", 0xFDF5E6u}, {"olive", 0x808000u}, {"olivedrab", 0x6B8E23u},
    {"orange", 0xFFA500u}, {"orangered", 0xFF4500u}, {"orchid", 0xDA70D6u},
    {"palegoldenrod", 0xEEE8AAu}, {"palegreen", 0x98FB98u}, {"paleturquoise", 0xAFEEEEu},
    {"palevioletred", 0xDB7093u}, {"papayawhip", 0xFFEFD5u}, {"peachpuff", 0xFFDAB9u},
    {"peru", 0xCD853Fu}, {"pink", 0xFFC0CBu}, {"plum", 0xDDA0DDu},
    {"powderblue", 0xB0E0E6u}, {"purple", 0x800080u}, {"rebeccapurple", 0x663399u},
    {"red", 0xFF0000u}, {"rosybrown", 0xBC8F8Fu}, {"royalblue", 0x4169E1u},
    {"saddlebrown", 0x8B4513u}, {"salmon", 0xFA8072u}, {"sandybrown", 0xF4A460u},
    {"seagreen", 0x2E8B57u}, {"seashell", 0xFFF5EEu}, {"sienna", 0xA0522Du},
    {"silver", 0xC0C0C0u}, {"skyblue", 0x87CEEBu}, {"slateblue", 0x6A5ACDu},
    {"slategray", 0x708090u}, {"slategrey", 0x708090u}, {"snow", 0xFFFAFAu},
    {"springgreen", 0x00FF7Fu}, {"steelblue", 0x4682B4u}, {"tan", 0xD2B48Cu},
    {"teal", 0x008080u}, {"thistle", 0xD8BFD8u}, {"tomato", 0xFF6347u},
    {"turquoise", 0x40E0D0u}, {"violet", 0xEE82EEu}, {"wheat", 0xF5DEB3u},
    {"white", 0xFFFFFFu}, {"whitesmoke", 0xF5F5F5u}, {"yellow", 0xFFFF00u},
    {"yellowgreen", 0x9ACD32u}
};

static int hex_nibble(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void skip_ws(const char** p)
{
    while (**p && isspace((unsigned char)**p)) (*p)++;
}

static int parse_num_pct(const char** p, double* val, int* is_pct)
{
    skip_ws(p);
    if (strncmp(*p, "none", 4) == 0 && !isalnum((unsigned char)(*p)[4])) {
        *p += 4;
        *val = 0.0;
        *is_pct = 0;
        return 0;
    }
    char* end = NULL;
    double v = strtod(*p, &end);
    if (end == *p || !isfinite(v)) return -1;
    *p = end;
    if (**p == '%') {
        (*p)++;
        *is_pct = 1;
    } else {
        *is_pct = 0;
    }
    *val = v;
    return 0;
}

static int parse_hue_deg(const char** p, double* deg)
{
    skip_ws(p);
    if (strncmp(*p, "none", 4) == 0 && !isalnum((unsigned char)(*p)[4])) {
        *p += 4;
        *deg = 0.0;
        return 0;
    }
    char* end = NULL;
    double v = strtod(*p, &end);
    if (end == *p || !isfinite(v)) return -1;
    *p = end;
    if (strncmp(*p, "deg", 3) == 0) *p += 3;
    else if (strncmp(*p, "rad", 3) == 0) { *p += 3; v *= (180.0 / M_PI); }
    else if (strncmp(*p, "grad", 4) == 0) { *p += 4; v *= 0.9; }
    else if (strncmp(*p, "turn", 4) == 0) { *p += 4; v *= 360.0; }
    *deg = v;
    return 0;
}

static void sep_opt(const char** p, int* saw_comma)
{
    skip_ws(p);
    if (**p == ',') {
        (*p)++;
        *saw_comma = 1;
    }
}

static int parse_opt_alpha(const char** p, int saw_comma, double* alpha_out)
{
    skip_ws(p);
    if (**p == ')') {
        *alpha_out = 1.0;
        return 0;
    }
    if ((saw_comma && **p == ',') || (!saw_comma && **p == '/')) {
        (*p)++;
        double av = 1.0;
        int ap = 0;
        if (parse_num_pct(p, &av, &ap) != 0) return -1;
        *alpha_out = clamp01(ap ? (av / 100.0) : av);
        skip_ws(p);
        return (**p == ')') ? 0 : -1;
    }
    return -1;
}

static double hsl_chan(double p, double q, double t)
{
    if (t < 0.0) t += 1.0;
    if (t > 1.0) t -= 1.0;
    if (t < 1.0 / 6.0) return p + (q - p) * 6.0 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3.0) return p + (q - p) * (2.0 / 3.0 - t) * 6.0;
    return p;
}

static void lab_d50_to_srgb(double L, double a, double b, canvask_rgba_t* out)
{
    const double eps = 216.0 / 24389.0;
    const double kap = 24389.0 / 27.0;
    double fy = (L + 16.0) / 116.0;
    double fx = a / 500.0 + fy;
    double fz = fy - b / 200.0;
    double xr = (fx * fx * fx > eps) ? (fx * fx * fx) : ((116.0 * fx - 16.0) / kap);
    double yr = (L > kap * eps) ? pow((L + 16.0) / 116.0, 3.0) : (L / kap);
    double zr = (fz * fz * fz > eps) ? (fz * fz * fz) : ((116.0 * fz - 16.0) / kap);
    double X50 = xr * 0.96422, Y50 = yr * 1.0, Z50 = zr * 0.82521;
    double X65 =  0.9555766 * X50 - 0.0230393 * Y50 + 0.0631636 * Z50;
    double Y65 = -0.0282895 * X50 + 1.0099416 * Y50 + 0.0210077 * Z50;
    double Z65 =  0.0122982 * X50 - 0.0204830 * Y50 + 1.3299098 * Z50;
    double rl =  3.2404542 * X65 - 1.5371385 * Y65 - 0.4985314 * Z65;
    double gl = -0.9692660 * X65 + 1.8760108 * Y65 + 0.0415560 * Z65;
    double bl =  0.0556434 * X65 - 0.2040259 * Y65 + 1.0572252 * Z65;
    out->r = lin_to_srgb_u8(rl);
    out->g = lin_to_srgb_u8(gl);
    out->b = lin_to_srgb_u8(bl);
}

static void oklab_to_srgb(double L, double a, double b, canvask_rgba_t* out)
{
    double l_ = L + 0.3963377774 * a + 0.2158037573 * b;
    double m_ = L - 0.1055613458 * a - 0.0638541728 * b;
    double s_ = L - 0.0894841775 * a - 1.2914855480 * b;
    double l = l_ * l_ * l_;
    double m = m_ * m_ * m_;
    double s = s_ * s_ * s_;
    double rl =  4.0767416621 * l - 3.3077115913 * m + 0.2309699292 * s;
    double gl = -1.2684380046 * l + 2.6097574011 * m - 0.3413193965 * s;
    double bl = -0.0041960863 * l - 0.7034186147 * m + 1.7076147010 * s;
    out->r = lin_to_srgb_u8(rl);
    out->g = lin_to_srgb_u8(gl);
    out->b = lin_to_srgb_u8(bl);
}

int canvask_parse_color(const char* s, canvask_rgba_t* out)
{
    if (!s || !out) return CANVASK_ERR_INVAL;
    const char* p = s;
    skip_ws(&p);
    size_t len = strlen(p);
    while (len > 0 && isspace((unsigned char)p[len - 1u])) len--;
    if (len == 0) return CANVASK_ERR_SYNTAX;

    if (p[0] == '#') {
        size_t hlen = len - 1u;
        if (hlen == 3u || hlen == 4u) {
            int d[4] = { 0, 0, 0, 15 };
            for (size_t i = 0; i < hlen; i++) {
                d[i] = hex_nibble(p[1u + i]);
                if (d[i] < 0) return CANVASK_ERR_SYNTAX;
            }
            out->r = (uint8_t)(d[0] * 17);
            out->g = (uint8_t)(d[1] * 17);
            out->b = (uint8_t)(d[2] * 17);
            out->a = (uint8_t)(d[3] * 17);
            return CANVASK_OK;
        }
        if (hlen == 6u || hlen == 8u) {
            uint8_t b[4] = { 0, 0, 0, 255 };
            for (size_t i = 0; i < hlen / 2u; i++) {
                int hi = hex_nibble(p[1u + i * 2u]);
                int lo = hex_nibble(p[2u + i * 2u]);
                if (hi < 0 || lo < 0) return CANVASK_ERR_SYNTAX;
                b[i] = (uint8_t)((hi << 4) | lo);
            }
            out->r = b[0]; out->g = b[1]; out->b = b[2]; out->a = b[3];
            return CANVASK_OK;
        }
        return CANVASK_ERR_SYNTAX;
    }

    char low[64];
    const char* lp = strchr(p, '(');
    if (!lp) {
        if (len >= sizeof(low)) return CANVASK_ERR_SYNTAX;
        for (size_t i = 0; i < len; i++) low[i] = (char)tolower((unsigned char)p[i]);
        low[len] = '\0';
        if (strcmp(low, "transparent") == 0) {
            out->r = 0; out->g = 0; out->b = 0; out->a = 0;
            return CANVASK_OK;
        }
        if (strcmp(low, "currentcolor") == 0) {
            out->r = 0; out->g = 0; out->b = 0; out->a = 255;
            return CANVASK_OK;
        }
        size_t lo = 0, hi = sizeof(CSS_COLORS) / sizeof(CSS_COLORS[0]);
        while (lo < hi) {
            size_t mid = lo + (hi - lo) / 2u;
            int cmp = strcmp(low, CSS_COLORS[mid].name);
            if (cmp == 0) {
                uint32_t rgb = CSS_COLORS[mid].rgb;
                out->r = (uint8_t)((rgb >> 16) & 0xFFu);
                out->g = (uint8_t)((rgb >> 8) & 0xFFu);
                out->b = (uint8_t)(rgb & 0xFFu);
                out->a = 255;
                return CANVASK_OK;
            }
            if (cmp < 0) hi = mid; else lo = mid + 1u;
        }
        return CANVASK_ERR_SYNTAX;
    }

    size_t flen = (size_t)(lp - p);
    if (flen == 0 || flen >= 16u || p[len - 1u] != ')') return CANVASK_ERR_SYNTAX;
    char fn[16];
    for (size_t i = 0; i < flen; i++) fn[i] = (char)tolower((unsigned char)p[i]);
    fn[flen] = '\0';

    const char* q = lp + 1;
    int saw_comma = 0;
    double alpha = 1.0;

    if (strcmp(fn, "rgb") == 0 || strcmp(fn, "rgba") == 0) {
        double v[3]; int pc[3];
        if (parse_num_pct(&q, &v[0], &pc[0]) != 0) return CANVASK_ERR_SYNTAX;
        sep_opt(&q, &saw_comma);
        if (parse_num_pct(&q, &v[1], &pc[1]) != 0) return CANVASK_ERR_SYNTAX;
        sep_opt(&q, &saw_comma);
        if (parse_num_pct(&q, &v[2], &pc[2]) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, saw_comma, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        out->r = clamp_u8(pc[0] ? v[0] * 2.55 : v[0]);
        out->g = clamp_u8(pc[1] ? v[1] * 2.55 : v[1]);
        out->b = clamp_u8(pc[2] ? v[2] * 2.55 : v[2]);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "hsl") == 0 || strcmp(fn, "hsla") == 0) {
        double h = 0.0, sat = 0.0, lig = 0.0;
        int sp = 0, lp2 = 0;
        if (parse_hue_deg(&q, &h) != 0) return CANVASK_ERR_SYNTAX;
        sep_opt(&q, &saw_comma);
        if (parse_num_pct(&q, &sat, &sp) != 0) return CANVASK_ERR_SYNTAX;
        sep_opt(&q, &saw_comma);
        if (parse_num_pct(&q, &lig, &lp2) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, saw_comma, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        h = fmod(h, 360.0);
        if (h < 0.0) h += 360.0;
        double hn = h / 360.0;
        double sn = clamp01(sat / 100.0);
        double ln = clamp01(lig / 100.0);
        double qv = (ln < 0.5) ? (ln * (1.0 + sn)) : (ln + sn - ln * sn);
        double pv = 2.0 * ln - qv;
        out->r = clamp_u8(hsl_chan(pv, qv, hn + 1.0 / 3.0) * 255.0);
        out->g = clamp_u8(hsl_chan(pv, qv, hn) * 255.0);
        out->b = clamp_u8(hsl_chan(pv, qv, hn - 1.0 / 3.0) * 255.0);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "hwb") == 0) {
        double h = 0.0, w = 0.0, bl = 0.0; int wp = 0, bp = 0;
        if (parse_hue_deg(&q, &h) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &w, &wp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &bl, &bp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, 0, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        w = clamp01(w / 100.0);
        bl = clamp01(bl / 100.0);
        if (w + bl >= 1.0) {
            uint8_t g = clamp_u8((w / (w + bl)) * 255.0);
            out->r = g; out->g = g; out->b = g; out->a = clamp_u8(alpha * 255.0);
            return CANVASK_OK;
        }
        h = fmod(h, 360.0);
        if (h < 0.0) h += 360.0;
        double hn = h / 360.0;
        double r = hsl_chan(0.0, 1.0, hn + 1.0 / 3.0) * (1.0 - w - bl) + w;
        double g = hsl_chan(0.0, 1.0, hn) * (1.0 - w - bl) + w;
        double b = hsl_chan(0.0, 1.0, hn - 1.0 / 3.0) * (1.0 - w - bl) + w;
        out->r = clamp_u8(r * 255.0);
        out->g = clamp_u8(g * 255.0);
        out->b = clamp_u8(b * 255.0);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "lab") == 0) {
        double L = 0.0, a = 0.0, b = 0.0; int lp2 = 0, ap = 0, bp = 0;
        if (parse_num_pct(&q, &L, &lp2) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &a, &ap) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &b, &bp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, 0, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        if (ap) a *= 1.25;
        if (bp) b *= 1.25;
        lab_d50_to_srgb(L, a, b, out);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "lch") == 0) {
        double L = 0.0, C = 0.0, H = 0.0; int lp2 = 0, cp = 0;
        if (parse_num_pct(&q, &L, &lp2) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &C, &cp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_hue_deg(&q, &H) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, 0, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        if (cp) C *= 1.5;
        double rad = H * (M_PI / 180.0);
        lab_d50_to_srgb(L, C * cos(rad), C * sin(rad), out);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "oklab") == 0) {
        double L = 0.0, a = 0.0, b = 0.0; int lp2 = 0, ap = 0, bp = 0;
        if (parse_num_pct(&q, &L, &lp2) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &a, &ap) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &b, &bp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, 0, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        if (lp2) L /= 100.0;
        if (ap) a *= 0.004;
        if (bp) b *= 0.004;
        oklab_to_srgb(L, a, b, out);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    if (strcmp(fn, "oklch") == 0) {
        double L = 0.0, C = 0.0, H = 0.0; int lp2 = 0, cp = 0;
        if (parse_num_pct(&q, &L, &lp2) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_num_pct(&q, &C, &cp) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_hue_deg(&q, &H) != 0) return CANVASK_ERR_SYNTAX;
        if (parse_opt_alpha(&q, 0, &alpha) != 0) return CANVASK_ERR_SYNTAX;
        if (lp2) L /= 100.0;
        if (cp) C *= 0.004;
        double rad = H * (M_PI / 180.0);
        oklab_to_srgb(L, C * cos(rad), C * sin(rad), out);
        out->a = clamp_u8(alpha * 255.0);
        return CANVASK_OK;
    }
    return CANVASK_ERR_SYNTAX;
}

void canvask_format_color(canvask_rgba_t c, char* buf, size_t cap)
{
    if (!buf || cap == 0) return;
    if (c.a == 255u) {
        snprintf(buf, cap, "#%02x%02x%02x", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    } else if (c.a == 0u) {
        snprintf(buf, cap, "rgba(%u, %u, %u, 0)", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b);
    } else {
        double a = (double)c.a / 255.0;
        snprintf(buf, cap, "rgba(%u, %u, %u, %.6g)", (unsigned)c.r, (unsigned)c.g, (unsigned)c.b, a);
    }
}

void canvask_font_default(canvask_font_desc_t* f)
{
    memset(f, 0, sizeof(*f));
    f->weight = 400;
    f->size_px = 10.0;
    f->line_height = 12.0;
    snprintf(f->family, sizeof(f->family), "sans-serif");
    snprintf(f->stretch, sizeof(f->stretch), "normal");
}

static int parse_font_size_token(const char* tok, double* px_out)
{
    if (strcmp(tok, "xx-small") == 0) { *px_out = 9.0; return 0; }
    if (strcmp(tok, "x-small") == 0) { *px_out = 10.0; return 0; }
    if (strcmp(tok, "small") == 0) { *px_out = 13.0; return 0; }
    if (strcmp(tok, "medium") == 0) { *px_out = 16.0; return 0; }
    if (strcmp(tok, "large") == 0) { *px_out = 18.0; return 0; }
    if (strcmp(tok, "x-large") == 0) { *px_out = 24.0; return 0; }
    if (strcmp(tok, "xx-large") == 0) { *px_out = 32.0; return 0; }
    char* end = NULL;
    double v = strtod(tok, &end);
    if (end == tok || !isfinite(v) || v < 0.0) return -1;
    if (strcmp(end, "px") == 0) { *px_out = v; return 0; }
    if (strcmp(end, "pt") == 0) { *px_out = v * (96.0 / 72.0); return 0; }
    if (strcmp(end, "pc") == 0) { *px_out = v * 16.0; return 0; }
    if (strcmp(end, "in") == 0) { *px_out = v * 96.0; return 0; }
    if (strcmp(end, "cm") == 0) { *px_out = v * (96.0 / 2.54); return 0; }
    if (strcmp(end, "mm") == 0) { *px_out = v * (96.0 / 25.4); return 0; }
    if (strcmp(end, "em") == 0 || strcmp(end, "rem") == 0) { *px_out = v * 16.0; return 0; }
    if (strcmp(end, "%") == 0) { *px_out = v * 0.16; return 0; }
    if (*end == '\0' && v == 0.0) { *px_out = 0.0; return 0; }
    return -1;
}

int canvask_parse_font(const char* s, canvask_font_desc_t* out)
{
    if (!s || !out) return CANVASK_ERR_INVAL;
    canvask_font_desc_t f;
    canvask_font_default(&f);
    const char* p = s;
    skip_ws(&p);
    if (!*p) return CANVASK_ERR_SYNTAX;

    int got_size = 0;
    while (*p && !got_size) {
        skip_ws(&p);
        const char* start = p;
        while (*p && !isspace((unsigned char)*p) && *p != '/') p++;
        size_t tlen = (size_t)(p - start);
        if (tlen == 0 || tlen >= 64u) return CANVASK_ERR_SYNTAX;
        char tok[64];
        for (size_t i = 0; i < tlen; i++) tok[i] = (char)tolower((unsigned char)start[i]);
        tok[tlen] = '\0';

        double sz = 0.0;
        if (parse_font_size_token(tok, &sz) == 0) {
            f.size_px = sz;
            f.line_height = sz * 1.2;
            got_size = 1;
            skip_ws(&p);
            if (*p == '/') {
                p++;
                skip_ws(&p);
                while (*p && !isspace((unsigned char)*p)) p++;
            }
            break;
        }
        if (strcmp(tok, "italic") == 0) f.italic = 1;
        else if (strcmp(tok, "oblique") == 0) f.oblique = 1;
        else if (strcmp(tok, "small-caps") == 0) f.small_caps = 1;
        else if (strcmp(tok, "bold") == 0 || strcmp(tok, "bolder") == 0) f.weight = 700;
        else if (strcmp(tok, "lighter") == 0) f.weight = 300;
        else if (strcmp(tok, "normal") == 0) {
        }
        else if (isdigit((unsigned char)tok[0])) {
            char* end = NULL;
            long w = strtol(tok, &end, 10);
            if (*end != '\0' || w < 1 || w > 1000) return CANVASK_ERR_SYNTAX;
            f.weight = (int)w;
        } else if (strcmp(tok, "condensed") == 0 || strcmp(tok, "expanded") == 0
                   || strcmp(tok, "ultra-condensed") == 0 || strcmp(tok, "extra-condensed") == 0
                   || strcmp(tok, "semi-condensed") == 0 || strcmp(tok, "semi-expanded") == 0
                   || strcmp(tok, "extra-expanded") == 0 || strcmp(tok, "ultra-expanded") == 0) {
            snprintf(f.stretch, sizeof(f.stretch), "%.31s", tok);
        } else {
            return CANVASK_ERR_SYNTAX;
        }
    }
    if (!got_size) return CANVASK_ERR_SYNTAX;
    skip_ws(&p);
    if (!*p) return CANVASK_ERR_SYNTAX;

    size_t flen = strlen(p);
    while (flen > 0 && isspace((unsigned char)p[flen - 1u])) flen--;
    if (flen == 0) return CANVASK_ERR_SYNTAX;
    if (flen >= sizeof(f.family)) flen = sizeof(f.family) - 1u;
    memcpy(f.family, p, flen);
    f.family[flen] = '\0';
    *out = f;
    return CANVASK_OK;
}

void canvask_format_font(const canvask_font_desc_t* f, char* buf, size_t cap)
{
    if (!f || !buf || cap == 0) return;
    const char* st = f->italic ? "italic " : (f->oblique ? "oblique " : "");
    const char* sc = f->small_caps ? "small-caps " : "";
    char wt[24];
    if (f->weight != 400) snprintf(wt, sizeof(wt), "%d ", f->weight);
    else wt[0] = '\0';
    snprintf(buf, cap, "%s%s%s%.15gpx %s", st, sc, wt, f->size_px, f->family);
}

int canvask_parse_filter(const char* s, canvask_filter_chain_t* out)
{
    if (!s || !out) return CANVASK_ERR_INVAL;
    memset(out, 0, sizeof(*out));
    const char* p = s;
    skip_ws(&p);
    if (*p == '\0' || strcmp(p, "none") == 0) return CANVASK_OK;

    while (*p && out->count < CANVASK_MAX_FILTERS) {
        skip_ws(&p);
        if (!*p) break;
        const char* start = p;
        while (*p && (isalnum((unsigned char)*p) || *p == '-')) p++;
        size_t nlen = (size_t)(p - start);
        skip_ws(&p);
        if (*p != '(' || nlen == 0 || nlen >= 24u) return CANVASK_ERR_SYNTAX;
        p++;
        char fn[24];
        for (size_t i = 0; i < nlen; i++) fn[i] = (char)tolower((unsigned char)start[i]);
        fn[nlen] = '\0';

        canvask_filter_op_t op;
        memset(&op, 0, sizeof(op));
        if (strcmp(fn, "blur") == 0) {
            op.kind = CANVASK_FLT_BLUR;
            char* end = NULL;
            double v = strtod(p, &end);
            if (end == p || v < 0.0) return CANVASK_ERR_SYNTAX;
            p = end;
            if (strncmp(p, "px", 2) == 0) p += 2;
            op.amount = v;
        } else if (strcmp(fn, "hue-rotate") == 0) {
            op.kind = CANVASK_FLT_HUE_ROTATE;
            if (parse_hue_deg(&p, &op.amount) != 0) return CANVASK_ERR_SYNTAX;
        } else if (strcmp(fn, "drop-shadow") == 0) {
            op.kind = CANVASK_FLT_DROP_SHADOW;
            op.color.a = 255;
            char* end = NULL;
            op.dx = strtod(p, &end); if (end == p) return CANVASK_ERR_SYNTAX; p = end;
            if (strncmp(p, "px", 2) == 0) p += 2;
            skip_ws(&p);
            op.dy = strtod(p, &end); if (end == p) return CANVASK_ERR_SYNTAX; p = end;
            if (strncmp(p, "px", 2) == 0) p += 2;
            skip_ws(&p);
            if (*p && *p != ')') {
                double b = strtod(p, &end);
                if (end != p) {
                    op.blur = b > 0.0 ? b : 0.0;
                    p = end;
                    if (strncmp(p, "px", 2) == 0) p += 2;
                    skip_ws(&p);
                }
            }
            if (*p && *p != ')') {
                const char* cs = p;
                int depth = 0;
                while (*p && (depth > 0 || *p != ')')) {
                    if (*p == '(') depth++;
                    else if (*p == ')') depth--;
                    p++;
                }
                char cbuf[128];
                size_t cl = (size_t)(p - cs);
                if (cl >= sizeof(cbuf)) cl = sizeof(cbuf) - 1u;
                memcpy(cbuf, cs, cl);
                cbuf[cl] = '\0';
                if (canvask_parse_color(cbuf, &op.color) != CANVASK_OK) return CANVASK_ERR_SYNTAX;
            }
        } else {
            double v = 1.0; int pct = 0;
            if (parse_num_pct(&p, &v, &pct) != 0 || v < 0.0) return CANVASK_ERR_SYNTAX;
            op.amount = pct ? (v / 100.0) : v;
            if (strcmp(fn, "brightness") == 0) op.kind = CANVASK_FLT_BRIGHTNESS;
            else if (strcmp(fn, "contrast") == 0) op.kind = CANVASK_FLT_CONTRAST;
            else if (strcmp(fn, "grayscale") == 0) op.kind = CANVASK_FLT_GRAYSCALE;
            else if (strcmp(fn, "invert") == 0) op.kind = CANVASK_FLT_INVERT;
            else if (strcmp(fn, "opacity") == 0) op.kind = CANVASK_FLT_OPACITY;
            else if (strcmp(fn, "saturate") == 0) op.kind = CANVASK_FLT_SATURATE;
            else if (strcmp(fn, "sepia") == 0) op.kind = CANVASK_FLT_SEPIA;
            else return CANVASK_ERR_SYNTAX;
        }
        skip_ws(&p);
        if (*p != ')') return CANVASK_ERR_SYNTAX;
        p++;
        out->ops[out->count++] = op;
    }
    return CANVASK_OK;
}

static const char* const COMP_NAMES[26] = {
    "source-over", "source-in", "source-out", "source-atop",
    "destination-over", "destination-in", "destination-out", "destination-atop",
    "lighter", "copy", "xor",
    "multiply", "screen", "overlay", "darken", "lighten",
    "color-dodge", "color-burn", "hard-light", "soft-light",
    "difference", "exclusion", "hue", "saturation", "color", "luminosity"
};

int canvask_parse_comp_op(const char* s, canvask_comp_t* out)
{
    if (!s || !out) return CANVASK_ERR_INVAL;
    for (int i = 0; i < 26; i++) {
        if (strcmp(s, COMP_NAMES[i]) == 0) {
            *out = (canvask_comp_t)i;
            return CANVASK_OK;
        }
    }
    return CANVASK_ERR_SYNTAX;
}

const char* canvask_comp_op_name(canvask_comp_t op)
{
    int idx = (int)op;
    if (idx < 0 || idx >= 26) return "source-over";
    return COMP_NAMES[idx];
}
