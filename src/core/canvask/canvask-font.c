#include "../dyn-canvask.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static uint16_t rd_u16be(const uint8_t* p) { return (uint16_t)(((uint16_t)p[0] << 8) | p[1]); }
static int16_t  rd_i16be(const uint8_t* p) { return (int16_t)rd_u16be(p); }
static uint32_t rd_u32be(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

typedef struct {
    char family[64];
    int weight;
    int italic;
    uint8_t* data;
    size_t len;
    uint16_t units_per_em;
    int16_t ascender;
    int16_t descender;
    uint16_t num_glyphs;
    uint16_t num_hmetrics;
    int16_t loca_fmt;
    uint32_t cmap_off, cmap_len;
    uint32_t hmtx_off, hmtx_len;
    uint32_t loca_off, loca_len;
    uint32_t glyf_off, glyf_len;
    uint32_t kern_off, kern_len;
} SfntFont;

struct canvask_font_reg {
    SfntFont* fonts;
    size_t count;
    size_t cap;
    int sys_probed;
};

static int sfnt_find_table(const uint8_t* d, size_t len, uint32_t base_off,
                           const char tag[4], uint32_t* out_off, uint32_t* out_len)
{
    if (base_off + 12u > len) return 0;
    uint16_t nt = rd_u16be(d + base_off + 4u);
    if (base_off + 12u + (size_t)nt * 16u > len) return 0;
    for (uint16_t i = 0; i < nt; i++) {
        const uint8_t* rec = d + base_off + 12u + (size_t)i * 16u;
        if (memcmp(rec, tag, 4) == 0) {
            uint32_t off = rd_u32be(rec + 8u);
            uint32_t tlen = rd_u32be(rec + 12u);
            if ((uint64_t)off + tlen <= len) {
                *out_off = off;
                *out_len = tlen;
                return 1;
            }
        }
    }
    return 0;
}

static int sfnt_init(SfntFont* f, const char* family, const uint8_t* data, size_t len, int weight, int italic)
{
    if (!data || len < 16u) return CANVASK_ERR_INVAL;
    uint32_t base_off = 0;
    if (memcmp(data, "ttcf", 4) == 0 && len >= 16u) {
        uint32_t nfonts = rd_u32be(data + 8u);
        if (nfonts == 0u || 12u + 4u > len) return CANVASK_ERR_INVAL;
        base_off = rd_u32be(data + 12u);
        if (base_off + 12u > len) return CANVASK_ERR_INVAL;
    }
    uint32_t head_o = 0, head_l = 0, hhea_o = 0, hhea_l = 0, maxp_o = 0, maxp_l = 0;
    if (!sfnt_find_table(data, len, base_off, "head", &head_o, &head_l) || head_l < 54u) return CANVASK_ERR_INVAL;
    if (!sfnt_find_table(data, len, base_off, "hhea", &hhea_o, &hhea_l) || hhea_l < 36u) return CANVASK_ERR_INVAL;
    if (!sfnt_find_table(data, len, base_off, "maxp", &maxp_o, &maxp_l) || maxp_l < 6u)  return CANVASK_ERR_INVAL;
    uint32_t cmap_o = 0, cmap_l = 0, hmtx_o = 0, hmtx_l = 0;
    if (!sfnt_find_table(data, len, base_off, "cmap", &cmap_o, &cmap_l)) return CANVASK_ERR_INVAL;
    if (!sfnt_find_table(data, len, base_off, "hmtx", &hmtx_o, &hmtx_l)) return CANVASK_ERR_INVAL;

    uint8_t* copy = (uint8_t*)malloc(len);
    if (!copy) return CANVASK_ERR_NOMEM;
    memcpy(copy, data, len);

    memset(f, 0, sizeof(*f));
    snprintf(f->family, sizeof(f->family), "%s", family ? family : "sans-serif");
    f->weight = weight > 0 ? weight : 400;
    f->italic = italic ? 1 : 0;
    f->data = copy;
    f->len = len;
    f->units_per_em = rd_u16be(copy + head_o + 18u);
    if (f->units_per_em == 0u) f->units_per_em = 1000u;
    f->loca_fmt = rd_i16be(copy + head_o + 50u);
    f->ascender = rd_i16be(copy + hhea_o + 4u);
    f->descender = rd_i16be(copy + hhea_o + 6u);
    f->num_hmetrics = rd_u16be(copy + hhea_o + 34u);
    f->num_glyphs = rd_u16be(copy + maxp_o + 4u);
    f->cmap_off = cmap_o; f->cmap_len = cmap_l;
    f->hmtx_off = hmtx_o; f->hmtx_len = hmtx_l;
    sfnt_find_table(copy, len, base_off, "loca", &f->loca_off, &f->loca_len);
    sfnt_find_table(copy, len, base_off, "glyf", &f->glyf_off, &f->glyf_len);
    sfnt_find_table(copy, len, base_off, "kern", &f->kern_off, &f->kern_len);
    return CANVASK_OK;
}

static uint16_t sfnt_glyph_id(const SfntFont* f, uint32_t cp)
{
    if (!f || f->cmap_len < 4u) return 0;
    const uint8_t* cm = f->data + f->cmap_off;
    uint16_t nsub = rd_u16be(cm + 2u);
    if (4u + (size_t)nsub * 8u > f->cmap_len) return 0;
    uint32_t sub4 = 0, sub12 = 0;
    for (uint16_t i = 0; i < nsub; i++) {
        uint16_t pid = rd_u16be(cm + 4u + (size_t)i * 8u);
        uint32_t off = rd_u32be(cm + 4u + (size_t)i * 8u + 4u);
        if (off + 4u > f->cmap_len) continue;
        uint16_t fmt = rd_u16be(cm + off);
        if (fmt == 12u && (pid == 0u || pid == 3u)) sub12 = off;
        else if (fmt == 4u && (pid == 0u || pid == 3u) && !sub4) sub4 = off;
    }
    if (sub12 && sub12 + 16u <= f->cmap_len) {
        uint32_t ng = rd_u32be(cm + sub12 + 12u);
        if (sub12 + 16u + (uint64_t)ng * 12u <= f->cmap_len) {
            uint32_t lo = 0, hi = ng;
            while (lo < hi) {
                uint32_t mid = lo + (hi - lo) / 2u;
                const uint8_t* g = cm + sub12 + 16u + (size_t)mid * 12u;
                uint32_t sc = rd_u32be(g), ec = rd_u32be(g + 4u);
                if (cp < sc) hi = mid;
                else if (cp > ec) lo = mid + 1u;
                else return (uint16_t)(rd_u32be(g + 8u) + (cp - sc));
            }
        }
    }
    if (sub4 && sub4 + 14u <= f->cmap_len && cp <= 0xFFFFu) {
        uint16_t seg_x2 = rd_u16be(cm + sub4 + 6u);
        uint16_t nseg = seg_x2 / 2u;
        uint32_t end_off = sub4 + 14u;
        uint32_t start_off = end_off + seg_x2 + 2u;
        uint32_t delta_off = start_off + seg_x2;
        uint32_t range_off = delta_off + seg_x2;
        if (range_off + seg_x2 > f->cmap_len) return 0;
        for (uint16_t i = 0; i < nseg; i++) {
            uint16_t ec = rd_u16be(cm + end_off + (size_t)i * 2u);
            if (cp > ec) continue;
            uint16_t sc = rd_u16be(cm + start_off + (size_t)i * 2u);
            if (cp < sc) return 0;
            int16_t delta = rd_i16be(cm + delta_off + (size_t)i * 2u);
            uint16_t ro = rd_u16be(cm + range_off + (size_t)i * 2u);
            if (ro == 0u) return (uint16_t)((cp + (uint32_t)(uint16_t)delta) & 0xFFFFu);
            size_t idx_off = (size_t)range_off + (size_t)i * 2u + ro + (size_t)(cp - sc) * 2u;
            if (idx_off + 2u > f->cmap_len) return 0;
            uint16_t gid = rd_u16be(cm + idx_off);
            return gid ? (uint16_t)((gid + (uint32_t)(uint16_t)delta) & 0xFFFFu) : 0u;
        }
    }
    return 0;
}

static int sfnt_advance(const SfntFont* f, uint16_t gid)
{
    if (!f || f->num_hmetrics == 0u) return (int)(f ? f->units_per_em / 2u : 500u);
    uint16_t idx = (gid < f->num_hmetrics) ? gid : (uint16_t)(f->num_hmetrics - 1u);
    if ((size_t)idx * 4u + 2u > f->hmtx_len) return (int)(f->units_per_em / 2u);
    return (int)rd_u16be(f->data + f->hmtx_off + (size_t)idx * 4u);
}

static int sfnt_kern(const SfntFont* f, uint16_t g1, uint16_t g2)
{
    if (!f || f->kern_len < 18u) return 0;
    const uint8_t* k = f->data + f->kern_off;
    uint16_t ntables = rd_u16be(k + 2u);
    if (ntables == 0u) return 0;
    uint16_t cov = rd_u16be(k + 8u);
    if ((cov >> 8) != 0u) return 0;
    uint16_t npairs = rd_u16be(k + 10u);
    if (18u + (size_t)npairs * 6u > f->kern_len) return 0;
    uint32_t key = ((uint32_t)g1 << 16) | g2;
    uint32_t lo = 0, hi = npairs;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2u;
        const uint8_t* p = k + 18u + (size_t)mid * 6u;
        uint32_t cur = rd_u32be(p);
        if (cur == key) return (int)rd_i16be(p + 4u);
        if (cur < key) lo = mid + 1u; else hi = mid;
    }
    return 0;
}

static void sfnt_emit_glyph(const SfntFont* f, uint16_t gid, canvask_path_t* out,
                            double ox, double oy, double sx, double sy, int depth)
{
    if (!f || !f->glyf_len || !f->loca_len || gid >= f->num_glyphs || depth > 8) return;
    uint32_t g0 = 0, g1 = 0;
    if (f->loca_fmt == 0) {
        if ((size_t)(gid + 1u) * 2u + 2u > f->loca_len) return;
        g0 = (uint32_t)rd_u16be(f->data + f->loca_off + (size_t)gid * 2u) * 2u;
        g1 = (uint32_t)rd_u16be(f->data + f->loca_off + (size_t)(gid + 1u) * 2u) * 2u;
    } else {
        if ((size_t)(gid + 1u) * 4u + 4u > f->loca_len) return;
        g0 = rd_u32be(f->data + f->loca_off + (size_t)gid * 4u);
        g1 = rd_u32be(f->data + f->loca_off + (size_t)(gid + 1u) * 4u);
    }
    if (g1 <= g0 || g1 > f->glyf_len || g1 - g0 < 10u) return;
    const uint8_t* g = f->data + f->glyf_off + g0;
    size_t glen = g1 - g0;
    int16_t ncont = rd_i16be(g);
    if (ncont < 0) {
        size_t pos = 10u;
        for (;;) {
            if (pos + 4u > glen) break;
            uint16_t flags = rd_u16be(g + pos);
            uint16_t cgid = rd_u16be(g + pos + 2u);
            pos += 4u;
            int dx = 0, dy = 0;
            if (flags & 1u) {
                if (pos + 4u > glen) break;
                dx = rd_i16be(g + pos); dy = rd_i16be(g + pos + 2u); pos += 4u;
            } else {
                if (pos + 2u > glen) break;
                dx = (int8_t)g[pos]; dy = (int8_t)g[pos + 1u]; pos += 2u;
            }
            if (flags & 8u) pos += 2u;
            else if (flags & 64u) pos += 4u;
            else if (flags & 128u) pos += 8u;
            sfnt_emit_glyph(f, cgid, out, ox + dx * sx, oy - dy * sy, sx, sy, depth + 1);
            if (!(flags & 32u)) break;
        }
        return;
    }
    if (ncont == 0 || 10u + (size_t)ncont * 2u + 2u > glen) return;
    uint16_t last_pt = rd_u16be(g + 10u + (size_t)(ncont - 1) * 2u);
    size_t npts = (size_t)last_pt + 1u;
    if (npts > 8192u) return;
    uint16_t ins_len = rd_u16be(g + 10u + (size_t)ncont * 2u);
    size_t pos = 10u + (size_t)ncont * 2u + 2u + ins_len;
    if (pos >= glen) return;

    uint8_t* flags = (uint8_t*)malloc(npts);
    int16_t* xs = (int16_t*)malloc(npts * sizeof(int16_t));
    int16_t* ys = (int16_t*)malloc(npts * sizeof(int16_t));
    if (!flags || !xs || !ys) { free(flags); free(xs); free(ys); return; }

    size_t fi = 0;
    while (fi < npts && pos < glen) {
        uint8_t fl = g[pos++];
        flags[fi++] = fl;
        if (fl & 8u) {
            if (pos >= glen) break;
            uint8_t rep = g[pos++];
            while (rep-- > 0 && fi < npts) flags[fi++] = fl;
        }
    }
    if (fi < npts) { free(flags); free(xs); free(ys); return; }

    int16_t cur = 0;
    for (size_t i = 0; i < npts; i++) {
        uint8_t fl = flags[i];
        if (fl & 2u) {
            if (pos >= glen) { free(flags); free(xs); free(ys); return; }
            int16_t d = g[pos++];
            cur = (int16_t)(cur + ((fl & 16u) ? d : -d));
        } else if (!(fl & 16u)) {
            if (pos + 2u > glen) { free(flags); free(xs); free(ys); return; }
            cur = (int16_t)(cur + rd_i16be(g + pos));
            pos += 2u;
        }
        xs[i] = cur;
    }
    cur = 0;
    for (size_t i = 0; i < npts; i++) {
        uint8_t fl = flags[i];
        if (fl & 4u) {
            if (pos >= glen) { free(flags); free(xs); free(ys); return; }
            int16_t d = g[pos++];
            cur = (int16_t)(cur + ((fl & 32u) ? d : -d));
        } else if (!(fl & 32u)) {
            if (pos + 2u > glen) { free(flags); free(xs); free(ys); return; }
            cur = (int16_t)(cur + rd_i16be(g + pos));
            pos += 2u;
        }
        ys[i] = cur;
    }

    size_t cstart = 0;
    for (int16_t c = 0; c < ncont; c++) {
        size_t cend = rd_u16be(g + 10u + (size_t)c * 2u);
        if (cend >= npts || cend < cstart) break;
        size_t clen = cend - cstart + 1u;
        if (clen >= 2u) {
            double x_first = 0, y_first = 0;
            size_t idx0 = cstart;
            if (flags[cstart] & 1u) {
                x_first = ox + xs[cstart] * sx;
                y_first = oy - ys[cstart] * sy;
                idx0 = cstart + 1u;
            } else if (flags[cend] & 1u) {
                x_first = ox + xs[cend] * sx;
                y_first = oy - ys[cend] * sy;
            } else {
                x_first = ox + ((xs[cstart] + xs[cend]) * 0.5) * sx;
                y_first = oy - ((ys[cstart] + ys[cend]) * 0.5) * sy;
            }
            canvask_path_move_to(out, x_first, y_first);
            int has_off = 0;
            double cpx = 0, cpy = 0;
            for (size_t k = 0; k < clen; k++) {
                size_t idx = cstart + ((idx0 - cstart + k) % clen);
                double px = ox + xs[idx] * sx, py = oy - ys[idx] * sy;
                if (flags[idx] & 1u) {
                    if (has_off) { canvask_path_quad_to(out, cpx, cpy, px, py); has_off = 0; }
                    else canvask_path_line_to(out, px, py);
                } else {
                    if (has_off) canvask_path_quad_to(out, cpx, cpy, (cpx + px) * 0.5, (cpy + py) * 0.5);
                    cpx = px; cpy = py; has_off = 1;
                }
            }
            if (has_off) canvask_path_quad_to(out, cpx, cpy, x_first, y_first);
            canvask_path_close(out);
        }
        cstart = cend + 1u;
    }
    free(flags); free(xs); free(ys);
}

static void probe_system_fonts(canvask_font_reg_t* reg)
{
    if (reg->sys_probed) return;
    reg->sys_probed = 1;
    static const struct { const char* fam; const char* path; } sys_cands[] = {
        { "sans-serif", "/System/Library/Fonts/Supplemental/Arial.ttf" },
        { "sans-serif", "/System/Library/Fonts/Helvetica.ttc" },
        { "sans-serif", "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf" },
        { "sans-serif", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf" },
        { "serif",      "/System/Library/Fonts/Supplemental/Times New Roman.ttf" },
        { "serif",      "/System/Library/Fonts/Supplemental/Georgia.ttf" },
        { "serif",      "/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf" },
        { "monospace",  "/System/Library/Fonts/Supplemental/Courier New.ttf" },
        { "monospace",  "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf" },
        { NULL, NULL }
    };
    for (int i = 0; sys_cands[i].fam; i++) {
        if (!canvask_font_reg_has(reg, sys_cands[i].fam))
            canvask_font_reg_add_file(reg, sys_cands[i].fam, sys_cands[i].path, 400, 0);
    }
}

canvask_font_reg_t* canvask_font_reg_new(void)
{
    return (canvask_font_reg_t*)calloc(1, sizeof(canvask_font_reg_t));
}

void canvask_font_reg_free(canvask_font_reg_t* reg)
{
    if (!reg) return;
    for (size_t i = 0; i < reg->count; i++)
        free(reg->fonts[i].data);
    free(reg->fonts);
    free(reg);
}

int canvask_font_reg_add(canvask_font_reg_t* reg, const char* family,
                         const uint8_t* sfnt_data, size_t len, int weight, int italic)
{
    if (!reg || !sfnt_data || len < 16u) return CANVASK_ERR_INVAL;
    SfntFont tmp;
    int rc = sfnt_init(&tmp, family, sfnt_data, len, weight, italic);
    if (rc != CANVASK_OK) return rc;
    if (reg->count >= reg->cap) {
        if (reg->cap > SIZE_MAX / 2u) { free(tmp.data); return CANVASK_ERR_NOMEM; }
        size_t nc = (reg->cap == 0u) ? 8u : (reg->cap * 2u);
        if (nc > SIZE_MAX / sizeof(SfntFont)) { free(tmp.data); return CANVASK_ERR_NOMEM; }
        size_t bytes = nc * sizeof(SfntFont);
        SfntFont* p = (SfntFont*)realloc(reg->fonts, bytes);
        if (!p) { free(tmp.data); return CANVASK_ERR_NOMEM; }
        reg->fonts = p;
        reg->cap = nc;
    }
    reg->fonts[reg->count++] = tmp;
    return CANVASK_OK;
}

int canvask_font_reg_add_file(canvask_font_reg_t* reg, const char* family,
                              const char* path, int weight, int italic)
{
    if (!reg || !path) return CANVASK_ERR_INVAL;
    FILE* fp = fopen(path, "rb");
    if (!fp) return CANVASK_ERR_NOTFOUND;
    if (fseek(fp, 0, SEEK_END) != 0) { fclose(fp); return CANVASK_ERR_NOTFOUND; }
    long sz = ftell(fp);
    if (sz <= 16 || sz > 64 * 1024 * 1024) { fclose(fp); return CANVASK_ERR_LIMIT; }
    rewind(fp);
    uint8_t* buf = (uint8_t*)malloc((size_t)sz);
    if (!buf) { fclose(fp); return CANVASK_ERR_NOMEM; }
    size_t got = fread(buf, 1, (size_t)sz, fp);
    fclose(fp);
    int rc = canvask_font_reg_add(reg, family, buf, got, weight, italic);
    free(buf);
    return rc;
}

static int ci_eq(const char* a, const char* b)
{
    while (*a && *b) {
        if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return 0;
        a++; b++;
    }
    return (*a == '\0' && *b == '\0');
}

int canvask_font_reg_has(const canvask_font_reg_t* reg, const char* family)
{
    if (!reg || !family) return 0;
    for (size_t i = 0; i < reg->count; i++) {
        if (ci_eq(reg->fonts[i].family, family)) return 1;
    }
    return 0;
}

static const SfntFont* pick_font(canvask_font_reg_t* reg, const canvask_font_desc_t* desc)
{
    if (!reg) return NULL;
    probe_system_fonts(reg);
    if (reg->count == 0u) return NULL;
    char fam[64];
    const char* p = desc->family;
    while (*p && (isspace((unsigned char)*p) || *p == '"' || *p == '\'')) p++;
    size_t k = 0;
    while (*p && *p != ',' && *p != '"' && *p != '\'' && k + 1u < sizeof(fam))
        fam[k++] = *p++;
    while (k > 0 && isspace((unsigned char)fam[k - 1u])) k--;
    fam[k] = '\0';
    for (size_t i = 0; i < reg->count; i++) {
        if (ci_eq(reg->fonts[i].family, fam)) return &reg->fonts[i];
    }
    return &reg->fonts[0];
}

static uint32_t next_utf8(const char* s, size_t len, size_t* pos)
{
    unsigned char c = (unsigned char)s[(*pos)++];
    if (c < 0x80u) return c;
    if ((c & 0xE0u) == 0xC0u && *pos < len)
        return ((uint32_t)(c & 0x1Fu) << 6) | ((unsigned char)s[(*pos)++] & 0x3Fu);
    if ((c & 0xF0u) == 0xE0u && *pos + 1u < len) {
        uint32_t cp = ((uint32_t)(c & 0x0Fu) << 12)
            | (((uint32_t)((unsigned char)s[*pos] & 0x3Fu)) << 6)
            | ((unsigned char)s[*pos + 1u] & 0x3Fu);
        *pos += 2u;
        return cp;
    }
    if ((c & 0xF8u) == 0xF0u && *pos + 2u < len) {
        uint32_t cp = ((uint32_t)(c & 0x07u) << 18)
            | (((uint32_t)((unsigned char)s[*pos] & 0x3Fu)) << 12)
            | (((uint32_t)((unsigned char)s[*pos + 1u] & 0x3Fu)) << 6)
            | ((unsigned char)s[*pos + 2u] & 0x3Fu);
        *pos += 3u;
        return cp;
    }
    return 0xFFFDu;
}

static double baseline_offset_y(const canvask_state_t* st, double asc, double desc)
{
    switch (st->text_baseline) {
    case CANVASK_BASE_TOP:         return asc;
    case CANVASK_BASE_HANGING:     return asc * 0.8;
    case CANVASK_BASE_MIDDLE:      return (asc - desc) * 0.5;
    case CANVASK_BASE_ALPHABETIC:  return 0.0;
    case CANVASK_BASE_IDEOGRAPHIC: return -desc * 0.5;
    case CANVASK_BASE_BOTTOM:      return -desc;
    }
    return 0.0;
}

static double align_offset_x(const canvask_state_t* st, double width)
{
    int rtl = (st->direction == CANVASK_DIR_RTL);
    switch (st->text_align) {
    case CANVASK_ALIGN_LEFT:   return 0.0;
    case CANVASK_ALIGN_RIGHT:  return -width;
    case CANVASK_ALIGN_CENTER: return -width * 0.5;
    case CANVASK_ALIGN_START:  return rtl ? -width : 0.0;
    case CANVASK_ALIGN_END:    return rtl ? 0.0 : -width;
    }
    return 0.0;
}

void canvask_measure_text(const canvask_surface_t* s, const char* utf8, size_t len,
                          canvask_text_metrics_t* out)
{
    memset(out, 0, sizeof(*out));
    if (!s || !utf8) return;
    double px = s->state.font.size_px;
    if (px <= 0.0) return;
    const SfntFont* f = pick_font(s->fonts, &s->state.font);
    double asc = px * 0.8, desc = px * 0.2;
    double total = 0.0;
    if (f) {
        double sc = px / (double)f->units_per_em;
        asc = (double)f->ascender * sc;
        desc = (double)(-f->descender) * sc;
        size_t pos = 0;
        uint16_t prev = 0;
        while (pos < len) {
            uint32_t cp = next_utf8(utf8, len, &pos);
            uint16_t gid = sfnt_glyph_id(f, cp);
            if (prev) total += (double)sfnt_kern(f, prev, gid) * sc;
            total += (double)sfnt_advance(f, gid) * sc + s->state.letter_spacing;
            if (cp == ' ') total += s->state.word_spacing;
            prev = gid;
        }
    } else {
        size_t pos = 0;
        while (pos < len) {
            uint32_t cp = next_utf8(utf8, len, &pos);
            total += px * 0.6 + s->state.letter_spacing;
            if (cp == ' ') total += s->state.word_spacing;
        }
    }
    out->width = total;
    out->font_bb_ascent = asc;
    out->font_bb_descent = desc;
    out->em_height_ascent = asc;
    out->em_height_descent = desc;
    out->actual_bb_ascent = asc * 0.9;
    out->actual_bb_descent = desc * 0.5;
    double ax = align_offset_x(&s->state, total);
    out->actual_bb_left = -ax;
    out->actual_bb_right = total + ax;
    out->alphabetic_baseline = 0.0;
    out->hanging_baseline = asc * 0.8;
    out->ideographic_baseline = -desc * 0.5;
}

static void build_text_path(const canvask_surface_t* s, const char* utf8, size_t len,
                            double x, double y, double max_width, canvask_path_t* out)
{
    canvask_path_init(out);
    double px = s->state.font.size_px;
    if (px <= 0.0 || len == 0u) return;
    canvask_text_metrics_t tm;
    canvask_measure_text(s, utf8, len, &tm);
    double scale_x = 1.0;
    if (max_width > 0.0 && tm.width > max_width && tm.width > 0.0)
        scale_x = max_width / tm.width;
    double draw_w = tm.width * scale_x;
    double pen_x = x + align_offset_x(&s->state, draw_w);
    double pen_y = y + baseline_offset_y(&s->state, tm.font_bb_ascent, tm.font_bb_descent);

    const SfntFont* f = pick_font(s->fonts, &s->state.font);
    if (f) {
        double sc = px / (double)f->units_per_em;
        size_t pos = 0;
        uint16_t prev = 0;
        while (pos < len) {
            uint32_t cp = next_utf8(utf8, len, &pos);
            uint16_t gid = sfnt_glyph_id(f, cp);
            if (prev) pen_x += (double)sfnt_kern(f, prev, gid) * sc * scale_x;
            sfnt_emit_glyph(f, gid, out, pen_x, pen_y, sc * scale_x, sc, 0);
            pen_x += ((double)sfnt_advance(f, gid) * sc + s->state.letter_spacing) * scale_x;
            if (cp == ' ') pen_x += s->state.word_spacing * scale_x;
            prev = gid;
        }
        return;
    }

    size_t pos = 0;
    double cw = px * 0.6 * scale_x;
    double ch = px * 0.7;
    while (pos < len) {
        uint32_t cp = next_utf8(utf8, len, &pos);
        if (cp > 32u) {
            canvask_path_rect(out, pen_x + cw * 0.1, pen_y - ch, cw * 0.8, ch);
        }
        pen_x += cw + s->state.letter_spacing * scale_x;
        if (cp == ' ') pen_x += s->state.word_spacing * scale_x;
    }
}

int canvask_fill_text(canvask_surface_t* s, const char* utf8, size_t len,
                      double x, double y, double max_width, const canvask_paint_t* paint)
{
    if (!s || !utf8 || !paint) return CANVASK_ERR_INVAL;
    if (!isfinite(x) || !isfinite(y)) return CANVASK_OK;
    if (max_width == 0.0) return CANVASK_OK;
    canvask_path_t p;
    build_text_path(s, utf8, len, x, y, max_width, &p);
    int rc = canvask_fill_path(s, &p, paint, CANVASK_FILL_NONZERO);
    canvask_path_free(&p);
    return rc;
}

int canvask_stroke_text(canvask_surface_t* s, const char* utf8, size_t len,
                        double x, double y, double max_width, const canvask_paint_t* paint)
{
    if (!s || !utf8 || !paint) return CANVASK_ERR_INVAL;
    if (!isfinite(x) || !isfinite(y)) return CANVASK_OK;
    if (max_width == 0.0) return CANVASK_OK;
    canvask_path_t p;
    build_text_path(s, utf8, len, x, y, max_width, &p);
    int rc = canvask_stroke_path(s, &p, paint);
    canvask_path_free(&p);
    return rc;
}
