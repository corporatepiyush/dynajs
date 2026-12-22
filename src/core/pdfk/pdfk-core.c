#include "../dyn-pdfk.h"
#include "../dyn-compress.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define PDFK_PI 3.14159265358979323846
#define PDFK_MAX_PAGES 65536u
#define PDFK_MAX_OBJS 262144u

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
    int err;
} pdf_buf_t;

static void buf_init(pdf_buf_t* b)
{
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
    b->err = 0;
}

static void buf_free(pdf_buf_t* b)
{
    free(b->data);
    b->data = NULL;
    b->len = 0u;
    b->cap = 0u;
}

static int buf_reserve(pdf_buf_t* b, size_t extra)
{
    if (b->err)
        return -1;
    if (extra > SIZE_MAX - b->len) {
        b->err = 1;
        return -1;
    }
    size_t need = b->len + extra;
    if (need <= b->cap)
        return 0;
    size_t ncap = b->cap ? b->cap : 256u;
    while (ncap < need) {
        if (ncap > SIZE_MAX / 2u) {
            ncap = need;
            break;
        }
        ncap *= 2u;
    }
    uint8_t* p = (uint8_t*)realloc(b->data, ncap);
    if (!p) {
        b->err = 1;
        return -1;
    }
    b->data = p;
    b->cap = ncap;
    return 0;
}

static void buf_write(pdf_buf_t* b, const void* src, size_t n)
{
    if (n == 0u || buf_reserve(b, n) < 0)
        return;
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void buf_puts(pdf_buf_t* b, const char* s)
{
    if (!s)
        return;
    buf_write(b, s, strlen(s));
}

static void buf_putc(pdf_buf_t* b, char c)
{
    if (buf_reserve(b, 1u) < 0)
        return;
    b->data[b->len++] = (uint8_t)c;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((format(printf, 2, 3)))
#endif
static void buf_putf(pdf_buf_t* b, const char* fmt, ...)
{
    char tmp[256];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(tmp, sizeof(tmp), fmt, ap);
    va_end(ap);
    if (n <= 0)
        return;
    if ((size_t)n < sizeof(tmp)) {
        buf_write(b, tmp, (size_t)n);
        return;
    }
    size_t need = (size_t)n + 1u;
    char* big = (char*)malloc(need);
    if (!big) {
        b->err = 1;
        return;
    }
    va_start(ap, fmt);
    (void)vsnprintf(big, need, fmt, ap);
    va_end(ap);
    buf_write(b, big, (size_t)n);
    free(big);
}

static void buf_pdf_str(pdf_buf_t* b, const char* s, size_t n)
{
    buf_putc(b, '(');
    for (size_t i = 0u; i < n; i++) {
        uint8_t c = (uint8_t)s[i];
        if (c == '(' || c == ')' || c == '\\') {
            buf_putc(b, '\\');
            buf_putc(b, (char)c);
        } else if (c == '\n') {
            buf_puts(b, "\\n");
        } else if (c == '\r') {
            buf_puts(b, "\\r");
        } else if (c == '\t') {
            buf_puts(b, "\\t");
        } else if (c < 0x20u || c > 0x7Eu) {
            buf_putf(b, "\\%03o", (unsigned)c);
        } else {
            buf_putc(b, (char)c);
        }
    }
    buf_putc(b, ')');
}

static char* pdf_strdup_n(const char* s, size_t n)
{
    char* p = (char*)malloc(n + 1u);
    if (!p)
        return NULL;
    if (n > 0u)
        memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char* pdf_strdup(const char* s)
{
    return s ? pdf_strdup_n(s, strlen(s)) : NULL;
}

static double clamp01(double v)
{
    if (!(v >= 0.0))
        return 0.0;
    return v > 1.0 ? 1.0 : v;
}

typedef struct {
    double x, y, w, h;
    char* url;
} pdf_link_t;

typedef struct {
    double width;
    double height;
    pdf_buf_t content;
    pdf_link_t* links;
    size_t nlinks;
    size_t cap_links;
} pdf_page_t;

typedef struct {
    int is_jpeg;
    uint32_t w;
    uint32_t h;
    uint8_t* data;
    size_t len;
    uint8_t* alpha;
    size_t alpha_len;
} pdf_img_t;

typedef struct {
    char* name;
    char* base_name;
    uint8_t* ttf;
    size_t ttf_len;
    int is_std;
} pdf_font_t;

struct pdfk_writer {
    int compress;
    pdfk_meta_t meta;
    pdf_page_t* pages;
    size_t npages;
    size_t cap_pages;
    pdf_img_t* imgs;
    size_t nimgs;
    size_t cap_imgs;
    pdf_font_t* fonts;
    size_t nfonts;
    size_t cap_fonts;
    pdfk_bookmark_t* bms;
    size_t nbms;
    size_t cap_bms;
    pdfk_field_t* fields;
    size_t nfields;
    size_t cap_fields;
};

static int writer_find_or_add_std_font(pdfk_writer_t* w, const char* name)
{
    const char* use = (name && name[0]) ? name : "Helvetica";
    for (size_t i = 0u; i < w->nfonts; i++) {
        if (strcmp(w->fonts[i].name, use) == 0)
            return (int)i;
    }
    if (w->nfonts == w->cap_fonts) {
        size_t nc = w->cap_fonts ? w->cap_fonts * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdf_font_t))
            return -1;
        pdf_font_t* nf = (pdf_font_t*)realloc(w->fonts, nc * sizeof(pdf_font_t));
        if (!nf)
            return -1;
        w->fonts = nf;
        w->cap_fonts = nc;
    }
    pdf_font_t* f = &w->fonts[w->nfonts];
    memset(f, 0, sizeof(*f));
    f->name = pdf_strdup(use);
    f->base_name = pdf_strdup(use);
    f->is_std = 1;
    if (!f->name || !f->base_name) {
        free(f->name);
        free(f->base_name);
        return -1;
    }
    return (int)(w->nfonts++);
}

pdfk_writer_t* pdfk_writer_new(int compress)
{
    pdfk_writer_t* w = (pdfk_writer_t*)calloc(1u, sizeof(*w));
    if (!w)
        return NULL;
    w->compress = compress ? 1 : 0;
    w->meta.producer = pdf_strdup("DynaJS PDF");
    (void)writer_find_or_add_std_font(w, "Helvetica");
    return w;
}

static void meta_free(pdfk_meta_t* m)
{
    free(m->title);
    free(m->author);
    free(m->subject);
    free(m->keywords);
    free(m->creator);
    free(m->producer);
    memset(m, 0, sizeof(*m));
}

void pdfk_writer_free(pdfk_writer_t* w)
{
    if (!w)
        return;
    meta_free(&w->meta);
    for (size_t i = 0u; i < w->npages; i++) {
        buf_free(&w->pages[i].content);
        for (size_t k = 0u; k < w->pages[i].nlinks; k++)
            free(w->pages[i].links[k].url);
        free(w->pages[i].links);
    }
    free(w->pages);
    for (size_t i = 0u; i < w->nimgs; i++) {
        free(w->imgs[i].data);
        free(w->imgs[i].alpha);
    }
    free(w->imgs);
    for (size_t i = 0u; i < w->nfonts; i++) {
        free(w->fonts[i].name);
        free(w->fonts[i].base_name);
        free(w->fonts[i].ttf);
    }
    free(w->fonts);
    for (size_t i = 0u; i < w->nbms; i++)
        free(w->bms[i].title);
    free(w->bms);
    for (size_t i = 0u; i < w->nfields; i++) {
        free(w->fields[i].name);
        free(w->fields[i].value);
    }
    free(w->fields);
    free(w);
}

int pdfk_writer_set_meta(pdfk_writer_t* w, const char* key, const char* val)
{
    if (!w || !key || !val)
        return PDFK_ERR_ARG;
    char** dst = NULL;
    if (strcmp(key, "title") == 0) dst = &w->meta.title;
    else if (strcmp(key, "author") == 0) dst = &w->meta.author;
    else if (strcmp(key, "subject") == 0) dst = &w->meta.subject;
    else if (strcmp(key, "keywords") == 0) dst = &w->meta.keywords;
    else if (strcmp(key, "creator") == 0) dst = &w->meta.creator;
    else if (strcmp(key, "producer") == 0) dst = &w->meta.producer;
    else return PDFK_ERR_ARG;
    char* cp = pdf_strdup(val);
    if (!cp)
        return PDFK_ERR_NOMEM;
    free(*dst);
    *dst = cp;
    return PDFK_OK;
}

int pdfk_writer_add_page(pdfk_writer_t* w, double width, double height)
{
    if (!w || !(width > 0.0) || !(height > 0.0) || w->npages >= PDFK_MAX_PAGES)
        return PDFK_ERR_ARG;
    if (w->npages == w->cap_pages) {
        size_t nc = w->cap_pages ? w->cap_pages * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdf_page_t))
            return PDFK_ERR_NOMEM;
        pdf_page_t* np = (pdf_page_t*)realloc(w->pages, nc * sizeof(pdf_page_t));
        if (!np)
            return PDFK_ERR_NOMEM;
        w->pages = np;
        w->cap_pages = nc;
    }
    pdf_page_t* pg = &w->pages[w->npages];
    memset(pg, 0, sizeof(*pg));
    pg->width = width;
    pg->height = height;
    buf_init(&pg->content);
    return (int)(w->npages++);
}

uint32_t pdfk_writer_page_count(const pdfk_writer_t* w)
{
    return w ? (uint32_t)w->npages : 0u;
}

int pdfk_writer_embed_jpeg(pdfk_writer_t* w, const uint8_t* jpg, size_t len, uint32_t img_w, uint32_t img_h)
{
    if (!w || !jpg || len == 0u || img_w == 0u || img_h == 0u)
        return PDFK_ERR_ARG;
    if (w->nimgs == w->cap_imgs) {
        size_t nc = w->cap_imgs ? w->cap_imgs * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdf_img_t))
            return PDFK_ERR_NOMEM;
        pdf_img_t* ni = (pdf_img_t*)realloc(w->imgs, nc * sizeof(pdf_img_t));
        if (!ni)
            return PDFK_ERR_NOMEM;
        w->imgs = ni;
        w->cap_imgs = nc;
    }
    uint8_t* cp = (uint8_t*)malloc(len);
    if (!cp)
        return PDFK_ERR_NOMEM;
    memcpy(cp, jpg, len);
    pdf_img_t* im = &w->imgs[w->nimgs];
    memset(im, 0, sizeof(*im));
    im->is_jpeg = 1;
    im->w = img_w;
    im->h = img_h;
    im->data = cp;
    im->len = len;
    return (int)(w->nimgs++);
}

int pdfk_writer_embed_rgba(pdfk_writer_t* w, const uint8_t* rgba, uint32_t img_w, uint32_t img_h)
{
    if (!w || !rgba || img_w == 0u || img_h == 0u)
        return PDFK_ERR_ARG;
    if (img_w > 65536u || img_h > 65536u)
        return PDFK_ERR_RANGE;
    size_t npix = (size_t)img_w * (size_t)img_h;
    if (npix > SIZE_MAX / 3u)
        return PDFK_ERR_RANGE;
    size_t rgb_len = npix * 3u;
    uint8_t* rgb = (uint8_t*)malloc(rgb_len);
    uint8_t* alpha = (uint8_t*)malloc(npix);
    if (!rgb || !alpha) {
        free(rgb);
        free(alpha);
        return PDFK_ERR_NOMEM;
    }
    int has_alpha = 0;
    for (size_t i = 0u; i < npix; i++) {
        const uint8_t* s = rgba + i * 4u;
        rgb[i * 3u] = s[0];
        rgb[i * 3u + 1u] = s[1];
        rgb[i * 3u + 2u] = s[2];
        alpha[i] = s[3];
        if (s[3] != 255u)
            has_alpha = 1;
    }
    if (!has_alpha) {
        free(alpha);
        alpha = NULL;
    }
    if (w->nimgs == w->cap_imgs) {
        size_t nc = w->cap_imgs ? w->cap_imgs * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdf_img_t)) {
            free(rgb);
            free(alpha);
            return PDFK_ERR_NOMEM;
        }
        pdf_img_t* ni = (pdf_img_t*)realloc(w->imgs, nc * sizeof(pdf_img_t));
        if (!ni) {
            free(rgb);
            free(alpha);
            return PDFK_ERR_NOMEM;
        }
        w->imgs = ni;
        w->cap_imgs = nc;
    }
    pdf_img_t* im = &w->imgs[w->nimgs];
    memset(im, 0, sizeof(*im));
    im->is_jpeg = 0;
    im->w = img_w;
    im->h = img_h;
    im->data = rgb;
    im->len = rgb_len;
    im->alpha = alpha;
    im->alpha_len = alpha ? npix : 0u;
    return (int)(w->nimgs++);
}

int pdfk_writer_embed_font(pdfk_writer_t* w, const char* name, const uint8_t* ttf, size_t len)
{
    if (!w || !name || !name[0] || !ttf || len < 12u)
        return PDFK_ERR_ARG;
    if (w->nfonts == w->cap_fonts) {
        size_t nc = w->cap_fonts ? w->cap_fonts * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdf_font_t))
            return PDFK_ERR_NOMEM;
        pdf_font_t* nf = (pdf_font_t*)realloc(w->fonts, nc * sizeof(pdf_font_t));
        if (!nf)
            return PDFK_ERR_NOMEM;
        w->fonts = nf;
        w->cap_fonts = nc;
    }
    uint8_t* cp = (uint8_t*)malloc(len);
    char* nm = pdf_strdup(name);
    char* bn = pdf_strdup(name);
    if (!cp || !nm || !bn) {
        free(cp);
        free(nm);
        free(bn);
        return PDFK_ERR_NOMEM;
    }
    memcpy(cp, ttf, len);
    pdf_font_t* f = &w->fonts[w->nfonts];
    memset(f, 0, sizeof(*f));
    f->name = nm;
    f->base_name = bn;
    f->ttf = cp;
    f->ttf_len = len;
    f->is_std = 0;
    return (int)(w->nfonts++);
}

int pdfk_page_draw_text(pdfk_writer_t* w, uint32_t page_idx, const char* text, size_t text_len,
    double x, double y, const char* font_name, double font_size, pdfk_rgb_t color, double rotate_deg)
{
    if (!w || page_idx >= w->npages || !text || !(font_size > 0.0))
        return PDFK_ERR_ARG;
    int fi = writer_find_or_add_std_font(w, font_name);
    if (fi < 0)
        return PDFK_ERR_NOMEM;
    pdf_buf_t* b = &w->pages[page_idx].content;
    buf_putf(b, "q %.4f %.4f %.4f rg BT /F%d %.4f Tf ",
        clamp01(color.r), clamp01(color.g), clamp01(color.b), fi + 1, font_size);
    if (rotate_deg != 0.0) {
        double rad = rotate_deg * (PDFK_PI / 180.0);
        double cs = cos(rad);
        double sn = sin(rad);
        buf_putf(b, "%.5f %.5f %.5f %.5f %.4f %.4f Tm ", cs, sn, -sn, cs, x, y);
    } else {
        buf_putf(b, "1 0 0 1 %.4f %.4f Tm ", x, y);
    }
    buf_pdf_str(b, text, text_len);
    buf_puts(b, " Tj ET Q\n");
    return b->err ? PDFK_ERR_NOMEM : PDFK_OK;
}

int pdfk_page_draw_line(pdfk_writer_t* w, uint32_t page_idx, double x1, double y1, double x2, double y2,
    pdfk_rgb_t stroke, double line_width)
{
    if (!w || page_idx >= w->npages || !(line_width >= 0.0))
        return PDFK_ERR_ARG;
    pdf_buf_t* b = &w->pages[page_idx].content;
    buf_putf(b, "q %.4f %.4f %.4f RG %.4f w %.4f %.4f m %.4f %.4f l S Q\n",
        clamp01(stroke.r), clamp01(stroke.g), clamp01(stroke.b), line_width, x1, y1, x2, y2);
    return b->err ? PDFK_ERR_NOMEM : PDFK_OK;
}

int pdfk_page_draw_rect(pdfk_writer_t* w, uint32_t page_idx, double x, double y, double rw, double rh,
    int has_fill, pdfk_rgb_t fill, int has_stroke, pdfk_rgb_t stroke, double line_width)
{
    if (!w || page_idx >= w->npages)
        return PDFK_ERR_ARG;
    if (!has_fill && !has_stroke)
        return PDFK_OK;
    pdf_buf_t* b = &w->pages[page_idx].content;
    buf_puts(b, "q ");
    if (has_fill)
        buf_putf(b, "%.4f %.4f %.4f rg ", clamp01(fill.r), clamp01(fill.g), clamp01(fill.b));
    if (has_stroke)
        buf_putf(b, "%.4f %.4f %.4f RG %.4f w ", clamp01(stroke.r), clamp01(stroke.g), clamp01(stroke.b), line_width);
    const char* op = (has_fill && has_stroke) ? "B" : (has_fill ? "f" : "S");
    buf_putf(b, "%.4f %.4f %.4f %.4f re %s Q\n", x, y, rw, rh, op);
    return b->err ? PDFK_ERR_NOMEM : PDFK_OK;
}

int pdfk_page_draw_circle(pdfk_writer_t* w, uint32_t page_idx, double cx, double cy, double r,
    int has_fill, pdfk_rgb_t fill, int has_stroke, pdfk_rgb_t stroke, double line_width)
{
    if (!w || page_idx >= w->npages || !(r > 0.0))
        return PDFK_ERR_ARG;
    if (!has_fill && !has_stroke)
        return PDFK_OK;
    double k = r * 0.5522847498307936;
    pdf_buf_t* b = &w->pages[page_idx].content;
    buf_puts(b, "q ");
    if (has_fill)
        buf_putf(b, "%.4f %.4f %.4f rg ", clamp01(fill.r), clamp01(fill.g), clamp01(fill.b));
    if (has_stroke)
        buf_putf(b, "%.4f %.4f %.4f RG %.4f w ", clamp01(stroke.r), clamp01(stroke.g), clamp01(stroke.b), line_width);
    const char* op = (has_fill && has_stroke) ? "B" : (has_fill ? "f" : "S");
    buf_putf(b, "%.4f %.4f m ", cx + r, cy);
    buf_putf(b, "%.4f %.4f %.4f %.4f %.4f %.4f c ", cx + r, cy + k, cx + k, cy + r, cx, cy + r);
    buf_putf(b, "%.4f %.4f %.4f %.4f %.4f %.4f c ", cx - k, cy + r, cx - r, cy + k, cx - r, cy);
    buf_putf(b, "%.4f %.4f %.4f %.4f %.4f %.4f c ", cx - r, cy - k, cx - k, cy - r, cx, cy - r);
    buf_putf(b, "%.4f %.4f %.4f %.4f %.4f %.4f c %s Q\n", cx + k, cy - r, cx + r, cy - k, cx + r, cy, op);
    return b->err ? PDFK_ERR_NOMEM : PDFK_OK;
}

int pdfk_page_draw_image(pdfk_writer_t* w, uint32_t page_idx, int img_id, double x, double y, double rw, double rh)
{
    if (!w || page_idx >= w->npages || img_id < 0 || (size_t)img_id >= w->nimgs)
        return PDFK_ERR_ARG;
    pdf_buf_t* b = &w->pages[page_idx].content;
    buf_putf(b, "q %.4f 0 0 %.4f %.4f %.4f cm /Im%d Do Q\n", rw, rh, x, y, img_id + 1);
    return b->err ? PDFK_ERR_NOMEM : PDFK_OK;
}

int pdfk_page_add_link(pdfk_writer_t* w, uint32_t page_idx, double x, double y, double rw, double rh, const char* url)
{
    if (!w || page_idx >= w->npages || !url || !url[0])
        return PDFK_ERR_ARG;
    pdf_page_t* pg = &w->pages[page_idx];
    if (pg->nlinks == pg->cap_links) {
        size_t nc = pg->cap_links ? pg->cap_links * 2u : 4u;
        if (nc > SIZE_MAX / sizeof(pdf_link_t))
            return PDFK_ERR_NOMEM;
        pdf_link_t* nl = (pdf_link_t*)realloc(pg->links, nc * sizeof(pdf_link_t));
        if (!nl)
            return PDFK_ERR_NOMEM;
        pg->links = nl;
        pg->cap_links = nc;
    }
    char* u = pdf_strdup(url);
    if (!u)
        return PDFK_ERR_NOMEM;
    pg->links[pg->nlinks++] = (pdf_link_t){ x, y, rw, rh, u };
    return PDFK_OK;
}

int pdfk_page_add_field(pdfk_writer_t* w, uint32_t page_idx, const char* name, int is_checkbox,
    double x, double y, double rw, double rh, const char* value, int checked)
{
    if (!w || page_idx >= w->npages || !name || !name[0])
        return PDFK_ERR_ARG;
    if (w->nfields == w->cap_fields) {
        size_t nc = w->cap_fields ? w->cap_fields * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdfk_field_t))
            return PDFK_ERR_NOMEM;
        pdfk_field_t* nf = (pdfk_field_t*)realloc(w->fields, nc * sizeof(pdfk_field_t));
        if (!nf)
            return PDFK_ERR_NOMEM;
        w->fields = nf;
        w->cap_fields = nc;
    }
    char* nm = pdf_strdup(name);
    char* val = pdf_strdup(value ? value : "");
    if (!nm || !val) {
        free(nm);
        free(val);
        return PDFK_ERR_NOMEM;
    }
    w->fields[w->nfields++] = (pdfk_field_t){ nm, val, page_idx, is_checkbox ? 1 : 0, checked ? 1 : 0, x, y, rw, rh };
    return PDFK_OK;
}

int pdfk_writer_add_bookmark(pdfk_writer_t* w, const char* title, uint32_t page_idx, double y)
{
    if (!w || !title || !title[0] || page_idx >= w->npages)
        return PDFK_ERR_ARG;
    if (w->nbms == w->cap_bms) {
        size_t nc = w->cap_bms ? w->cap_bms * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(pdfk_bookmark_t))
            return PDFK_ERR_NOMEM;
        pdfk_bookmark_t* nb = (pdfk_bookmark_t*)realloc(w->bms, nc * sizeof(pdfk_bookmark_t));
        if (!nb)
            return PDFK_ERR_NOMEM;
        w->bms = nb;
        w->cap_bms = nc;
    }
    char* t = pdf_strdup(title);
    if (!t)
        return PDFK_ERR_NOMEM;
    w->bms[w->nbms++] = (pdfk_bookmark_t){ t, page_idx, y };
    return PDFK_OK;
}

typedef struct {
    size_t* offs;
    size_t n;
    size_t cap;
} pdf_xref_t;

static int xref_add(pdf_xref_t* x, size_t off)
{
    if (x->n == x->cap) {
        size_t nc = x->cap ? x->cap * 2u : 32u;
        if (nc > SIZE_MAX / sizeof(size_t))
            return -1;
        size_t* p = (size_t*)realloc(x->offs, nc * sizeof(size_t));
        if (!p)
            return -1;
        x->offs = p;
        x->cap = nc;
    }
    x->offs[x->n++] = off;
    return 0;
}

static uint32_t begin_obj(pdf_buf_t* out, pdf_xref_t* xr, uint32_t id)
{
    while (xr->n < (size_t)id)
        (void)xref_add(xr, 0u);
    xr->offs[id - 1u] = out->len;
    buf_putf(out, "%u 0 obj\n", id);
    return id;
}

static void end_obj(pdf_buf_t* out)
{
    buf_puts(out, "\nendobj\n");
}

int pdfk_writer_save(pdfk_writer_t* w, uint8_t** out_buf, size_t* out_len)
{
    if (!w || !out_buf || !out_len)
        return PDFK_ERR_ARG;
    pdf_buf_t out;
    buf_init(&out);
    pdf_xref_t xr = { NULL, 0u, 0u };
    dyn_comp_ctx_t zctx;
    int zinit = (dyn_comp_ctx_init(&zctx) == 0);

    static const uint8_t hdr[] = { '%', 'P', 'D', 'F', '-', '1', '.', '7', '\n', '%', 0xE2, 0xE3, 0xCF, 0xD3, '\n' };
    buf_write(&out, hdr, sizeof(hdr));

    uint32_t next_id = 1u;
    uint32_t catalog_id = next_id++;
    uint32_t pages_id = next_id++;
    uint32_t info_id = next_id++;
    uint32_t outlines_id = w->nbms > 0u ? next_id++ : 0u;
    uint32_t bm_base_id = w->nbms > 0u ? next_id : 0u;
    next_id += (uint32_t)w->nbms;

    uint32_t* font_ids = w->nfonts ? (uint32_t*)calloc(w->nfonts, sizeof(uint32_t)) : NULL;
    uint32_t* font_desc_ids = w->nfonts ? (uint32_t*)calloc(w->nfonts, sizeof(uint32_t)) : NULL;
    uint32_t* font_file_ids = w->nfonts ? (uint32_t*)calloc(w->nfonts, sizeof(uint32_t)) : NULL;
    for (size_t i = 0u; i < w->nfonts; i++) {
        font_ids[i] = next_id++;
        if (!w->fonts[i].is_std) {
            font_desc_ids[i] = next_id++;
            font_file_ids[i] = next_id++;
        }
    }

    uint32_t* img_ids = w->nimgs ? (uint32_t*)calloc(w->nimgs, sizeof(uint32_t)) : NULL;
    uint32_t* smask_ids = w->nimgs ? (uint32_t*)calloc(w->nimgs, sizeof(uint32_t)) : NULL;
    for (size_t i = 0u; i < w->nimgs; i++) {
        img_ids[i] = next_id++;
        if (w->imgs[i].alpha)
            smask_ids[i] = next_id++;
    }

    uint32_t* page_ids = w->npages ? (uint32_t*)calloc(w->npages, sizeof(uint32_t)) : NULL;
    uint32_t* content_ids = w->npages ? (uint32_t*)calloc(w->npages, sizeof(uint32_t)) : NULL;
    uint32_t* link_base_ids = w->npages ? (uint32_t*)calloc(w->npages, sizeof(uint32_t)) : NULL;
    for (size_t i = 0u; i < w->npages; i++) {
        page_ids[i] = next_id++;
        content_ids[i] = next_id++;
        link_base_ids[i] = next_id;
        next_id += (uint32_t)w->pages[i].nlinks;
    }

    uint32_t field_base_id = w->nfields > 0u ? next_id : 0u;
    next_id += (uint32_t)w->nfields;

    begin_obj(&out, &xr, catalog_id);
    buf_putf(&out, "<< /Type /Catalog /Pages %u 0 R", pages_id);
    if (outlines_id)
        buf_putf(&out, " /Outlines %u 0 R", outlines_id);
    if (w->nfields > 0u) {
        buf_puts(&out, " /AcroForm << /Fields [");
        for (size_t i = 0u; i < w->nfields; i++)
            buf_putf(&out, " %u 0 R", field_base_id + (uint32_t)i);
        buf_puts(&out, " ] >>");
    }
    buf_puts(&out, " >>");
    end_obj(&out);

    begin_obj(&out, &xr, pages_id);
    buf_puts(&out, "<< /Type /Pages /Kids [");
    for (size_t i = 0u; i < w->npages; i++)
        buf_putf(&out, " %u 0 R", page_ids[i]);
    buf_putf(&out, " ] /Count %zu >>", w->npages);
    end_obj(&out);

    begin_obj(&out, &xr, info_id);
    buf_puts(&out, "<<");
    if (w->meta.title) { buf_puts(&out, " /Title "); buf_pdf_str(&out, w->meta.title, strlen(w->meta.title)); }
    if (w->meta.author) { buf_puts(&out, " /Author "); buf_pdf_str(&out, w->meta.author, strlen(w->meta.author)); }
    if (w->meta.subject) { buf_puts(&out, " /Subject "); buf_pdf_str(&out, w->meta.subject, strlen(w->meta.subject)); }
    if (w->meta.keywords) { buf_puts(&out, " /Keywords "); buf_pdf_str(&out, w->meta.keywords, strlen(w->meta.keywords)); }
    if (w->meta.creator) { buf_puts(&out, " /Creator "); buf_pdf_str(&out, w->meta.creator, strlen(w->meta.creator)); }
    if (w->meta.producer) { buf_puts(&out, " /Producer "); buf_pdf_str(&out, w->meta.producer, strlen(w->meta.producer)); }
    buf_puts(&out, " >>");
    end_obj(&out);

    if (outlines_id) {
        begin_obj(&out, &xr, outlines_id);
        buf_putf(&out, "<< /Type /Outlines /First %u 0 R /Last %u 0 R /Count %zu >>",
            bm_base_id, bm_base_id + (uint32_t)(w->nbms - 1u), w->nbms);
        end_obj(&out);
        for (size_t i = 0u; i < w->nbms; i++) {
            uint32_t oid = bm_base_id + (uint32_t)i;
            begin_obj(&out, &xr, oid);
            buf_puts(&out, "<< /Title ");
            buf_pdf_str(&out, w->bms[i].title, strlen(w->bms[i].title));
            buf_putf(&out, " /Parent %u 0 R", outlines_id);
            if (i > 0u)
                buf_putf(&out, " /Prev %u 0 R", oid - 1u);
            if (i + 1u < w->nbms)
                buf_putf(&out, " /Next %u 0 R", oid + 1u);
            buf_putf(&out, " /Dest [ %u 0 R /XYZ 0 %.4f null ] >>",
                page_ids[w->bms[i].page_idx], w->bms[i].y);
            end_obj(&out);
        }
    }

    for (size_t i = 0u; i < w->nfonts; i++) {
        pdf_font_t* f = &w->fonts[i];
        begin_obj(&out, &xr, font_ids[i]);
        if (f->is_std) {
            buf_putf(&out, "<< /Type /Font /Subtype /Type1 /BaseFont /%s /Encoding /WinAnsiEncoding >>", f->base_name);
            end_obj(&out);
        } else {
            buf_putf(&out, "<< /Type /Font /Subtype /TrueType /BaseFont /%s /FirstChar 32 /LastChar 126 /FontDescriptor %u 0 R /Encoding /WinAnsiEncoding >>",
                f->base_name, font_desc_ids[i]);
            end_obj(&out);
            begin_obj(&out, &xr, font_desc_ids[i]);
            buf_putf(&out, "<< /Type /FontDescriptor /FontName /%s /Flags 32 /FontBBox [0 -200 1000 900] /ItalicAngle 0 /Ascent 800 /Descent -200 /CapHeight 700 /StemV 80 /FontFile2 %u 0 R >>",
                f->base_name, font_file_ids[i]);
            end_obj(&out);
            begin_obj(&out, &xr, font_file_ids[i]);
            uint8_t* zbuf = NULL;
            size_t zlen = 0u;
            if (w->compress && zinit && dyn_zlib_deflate(f->ttf, f->ttf_len, 6, &zctx, &zbuf, &zlen) == 0 && zbuf) {
                buf_putf(&out, "<< /Length %zu /Length1 %zu /Filter /FlateDecode >>\nstream\n", zlen, f->ttf_len);
                buf_write(&out, zbuf, zlen);
                free(zbuf);
            } else {
                buf_putf(&out, "<< /Length %zu /Length1 %zu >>\nstream\n", f->ttf_len, f->ttf_len);
                buf_write(&out, f->ttf, f->ttf_len);
            }
            buf_puts(&out, "\nendstream");
            end_obj(&out);
        }
    }

    for (size_t i = 0u; i < w->nimgs; i++) {
        pdf_img_t* im = &w->imgs[i];
        begin_obj(&out, &xr, img_ids[i]);
        if (im->is_jpeg) {
            buf_putf(&out, "<< /Type /XObject /Subtype /Image /Width %u /Height %u /ColorSpace /DeviceRGB /BitsPerComponent 8 /Filter /DCTDecode /Length %zu >>\nstream\n",
                im->w, im->h, im->len);
            buf_write(&out, im->data, im->len);
        } else {
            uint8_t* zbuf = NULL;
            size_t zlen = 0u;
            int use_z = (w->compress && zinit && dyn_zlib_deflate(im->data, im->len, 6, &zctx, &zbuf, &zlen) == 0 && zbuf);
            buf_putf(&out, "<< /Type /XObject /Subtype /Image /Width %u /Height %u /ColorSpace /DeviceRGB /BitsPerComponent 8",
                im->w, im->h);
            if (smask_ids[i])
                buf_putf(&out, " /SMask %u 0 R", smask_ids[i]);
            if (use_z) {
                buf_putf(&out, " /Filter /FlateDecode /Length %zu >>\nstream\n", zlen);
                buf_write(&out, zbuf, zlen);
                free(zbuf);
            } else {
                buf_putf(&out, " /Length %zu >>\nstream\n", im->len);
                buf_write(&out, im->data, im->len);
            }
        }
        buf_puts(&out, "\nendstream");
        end_obj(&out);

        if (smask_ids[i]) {
            begin_obj(&out, &xr, smask_ids[i]);
            uint8_t* zbuf = NULL;
            size_t zlen = 0u;
            int use_z = (w->compress && zinit && dyn_zlib_deflate(im->alpha, im->alpha_len, 6, &zctx, &zbuf, &zlen) == 0 && zbuf);
            buf_putf(&out, "<< /Type /XObject /Subtype /Image /Width %u /Height %u /ColorSpace /DeviceGray /BitsPerComponent 8",
                im->w, im->h);
            if (use_z) {
                buf_putf(&out, " /Filter /FlateDecode /Length %zu >>\nstream\n", zlen);
                buf_write(&out, zbuf, zlen);
                free(zbuf);
            } else {
                buf_putf(&out, " /Length %zu >>\nstream\n", im->alpha_len);
                buf_write(&out, im->alpha, im->alpha_len);
            }
            buf_puts(&out, "\nendstream");
            end_obj(&out);
        }
    }

    for (size_t i = 0u; i < w->npages; i++) {
        pdf_page_t* pg = &w->pages[i];
        begin_obj(&out, &xr, page_ids[i]);
        buf_putf(&out, "<< /Type /Page /Parent %u 0 R /MediaBox [0 0 %.4f %.4f] /Contents %u 0 R /Resources <<",
            pages_id, pg->width, pg->height, content_ids[i]);
        if (w->nfonts > 0u) {
            buf_puts(&out, " /Font <<");
            for (size_t fi = 0u; fi < w->nfonts; fi++)
                buf_putf(&out, " /F%zu %u 0 R", fi + 1u, font_ids[fi]);
            buf_puts(&out, " >>");
        }
        if (w->nimgs > 0u) {
            buf_puts(&out, " /XObject <<");
            for (size_t ii = 0u; ii < w->nimgs; ii++)
                buf_putf(&out, " /Im%zu %u 0 R", ii + 1u, img_ids[ii]);
            buf_puts(&out, " >>");
        }
        buf_puts(&out, " >>");
        int has_annots = pg->nlinks > 0u;
        if (!has_annots) {
            for (size_t fi = 0u; fi < w->nfields; fi++) {
                if (w->fields[fi].page_idx == (uint32_t)i) {
                    has_annots = 1;
                    break;
                }
            }
        }
        if (has_annots) {
            buf_puts(&out, " /Annots [");
            for (size_t li = 0u; li < pg->nlinks; li++)
                buf_putf(&out, " %u 0 R", link_base_ids[i] + (uint32_t)li);
            for (size_t fi = 0u; fi < w->nfields; fi++) {
                if (w->fields[fi].page_idx == (uint32_t)i)
                    buf_putf(&out, " %u 0 R", field_base_id + (uint32_t)fi);
            }
            buf_puts(&out, " ]");
        }
        buf_puts(&out, " >>");
        end_obj(&out);

        begin_obj(&out, &xr, content_ids[i]);
        uint8_t* zbuf = NULL;
        size_t zlen = 0u;
        if (w->compress && zinit && pg->content.len > 0u
            && dyn_zlib_deflate(pg->content.data, pg->content.len, 6, &zctx, &zbuf, &zlen) == 0 && zbuf) {
            buf_putf(&out, "<< /Length %zu /Filter /FlateDecode >>\nstream\n", zlen);
            buf_write(&out, zbuf, zlen);
            free(zbuf);
        } else {
            buf_putf(&out, "<< /Length %zu >>\nstream\n", pg->content.len);
            if (pg->content.len > 0u)
                buf_write(&out, pg->content.data, pg->content.len);
        }
        buf_puts(&out, "\nendstream");
        end_obj(&out);

        for (size_t li = 0u; li < pg->nlinks; li++) {
            pdf_link_t* lk = &pg->links[li];
            begin_obj(&out, &xr, link_base_ids[i] + (uint32_t)li);
            buf_putf(&out, "<< /Type /Annot /Subtype /Link /Rect [%.4f %.4f %.4f %.4f] /Border [0 0 0] /A << /S /URI /URI ",
                lk->x, lk->y, lk->x + lk->w, lk->y + lk->h);
            buf_pdf_str(&out, lk->url, strlen(lk->url));
            buf_puts(&out, " >> >>");
            end_obj(&out);
        }
    }

    for (size_t fi = 0u; fi < w->nfields; fi++) {
        pdfk_field_t* fld = &w->fields[fi];
        begin_obj(&out, &xr, field_base_id + (uint32_t)fi);
        buf_putf(&out, "<< /Type /Annot /Subtype /Widget /FT %s /T ", fld->is_checkbox ? "/Btn" : "/Tx");
        buf_pdf_str(&out, fld->name, strlen(fld->name));
        buf_putf(&out, " /Rect [%.4f %.4f %.4f %.4f] /P %u 0 R",
            fld->x, fld->y, fld->x + fld->w, fld->y + fld->h, page_ids[fld->page_idx]);
        if (fld->is_checkbox) {
            buf_putf(&out, " /V %s /AS %s", fld->checked ? "/Yes" : "/Off", fld->checked ? "/Yes" : "/Off");
        } else if (fld->value) {
            buf_puts(&out, " /V ");
            buf_pdf_str(&out, fld->value, strlen(fld->value));
        }
        buf_puts(&out, " >>");
        end_obj(&out);
    }

    size_t xref_pos = out.len;
    buf_putf(&out, "xref\n0 %zu\n0000000000 65535 f \n", xr.n + 1u);
    for (size_t i = 0u; i < xr.n; i++)
        buf_putf(&out, "%010zu 00000 n \n", xr.offs[i]);
    buf_putf(&out, "trailer\n<< /Size %zu /Root %u 0 R /Info %u 0 R >>\nstartxref\n%zu\n%%%%EOF\n",
        xr.n + 1u, catalog_id, info_id, xref_pos);

    if (zinit)
        dyn_comp_ctx_free(&zctx);
    free(xr.offs);
    free(font_ids);
    free(font_desc_ids);
    free(font_file_ids);
    free(img_ids);
    free(smask_ids);
    free(page_ids);
    free(content_ids);
    free(link_base_ids);

    if (out.err) {
        buf_free(&out);
        return PDFK_ERR_NOMEM;
    }
    *out_buf = out.data;
    *out_len = out.len;
    return PDFK_OK;
}

typedef struct {
    uint32_t id;
    size_t start;
    size_t end;
} pdf_obj_loc_t;

typedef struct {
    uint32_t obj_id;
    double width;
    double height;
    uint32_t* content_ids;
    size_t ncontents;
} pdf_rpage_t;

struct pdfk_reader {
    uint8_t* data;
    size_t len;
    pdf_obj_loc_t* objs;
    size_t nobjs;
    size_t cap_objs;
    uint32_t root_id;
    uint32_t info_id;
    pdfk_meta_t meta;
    pdf_rpage_t* pages;
    size_t npages;
    size_t cap_pages;
    pdfk_bookmark_t* bms;
    size_t nbms;
    pdfk_field_t* fields;
    size_t nfields;
};

static const pdf_obj_loc_t* reader_find_obj(const pdfk_reader_t* r, uint32_t id)
{
    for (size_t i = 0u; i < r->nobjs; i++) {
        if (r->objs[i].id == id)
            return &r->objs[i];
    }
    return NULL;
}

static int reader_add_obj(pdfk_reader_t* r, uint32_t id, size_t start, size_t end)
{
    for (size_t i = 0u; i < r->nobjs; i++) {
        if (r->objs[i].id == id) {
            r->objs[i].start = start;
            r->objs[i].end = end;
            return 0;
        }
    }
    if (r->nobjs == r->cap_objs) {
        size_t nc = r->cap_objs ? r->cap_objs * 2u : 64u;
        if (nc > SIZE_MAX / sizeof(pdf_obj_loc_t))
            return -1;
        pdf_obj_loc_t* np = (pdf_obj_loc_t*)realloc(r->objs, nc * sizeof(pdf_obj_loc_t));
        if (!np)
            return -1;
        r->objs = np;
        r->cap_objs = nc;
    }
    r->objs[r->nobjs++] = (pdf_obj_loc_t){ id, start, end };
    return 0;
}

static int is_pdf_ws(uint8_t c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\0';
}

static int is_pdf_delim(uint8_t c)
{
    return c == '(' || c == ')' || c == '<' || c == '>' || c == '[' || c == ']' || c == '{' || c == '}' || c == '/' || c == '%';
}

static size_t skip_ws(const uint8_t* p, size_t n, size_t pos)
{
    while (pos < n) {
        if (is_pdf_ws(p[pos])) {
            pos++;
        } else if (p[pos] == '%') {
            while (pos < n && p[pos] != '\n' && p[pos] != '\r')
                pos++;
        } else {
            break;
        }
    }
    return pos;
}

static size_t find_bytes(const uint8_t* hay, size_t hlen, size_t start, const char* needle, size_t nlen)
{
    if (nlen == 0u || start + nlen > hlen)
        return SIZE_MAX;
    for (size_t i = start; i + nlen <= hlen; i++) {
        if (hay[i] == (uint8_t)needle[0] && memcmp(hay + i, needle, nlen) == 0)
            return i;
    }
    return SIZE_MAX;
}

static int parse_u32_at(const uint8_t* p, size_t n, size_t* pos_io, uint32_t* out)
{
    size_t i = skip_ws(p, n, *pos_io);
    if (i >= n || !isdigit(p[i]))
        return -1;
    uint64_t v = 0u;
    while (i < n && isdigit(p[i])) {
        v = v * 10u + (uint64_t)(p[i] - '0');
        if (v > UINT32_MAX)
            return -1;
        i++;
    }
    *pos_io = i;
    *out = (uint32_t)v;
    return 0;
}

static int parse_double_at(const uint8_t* p, size_t n, size_t* pos_io, double* out)
{
    size_t i = skip_ws(p, n, *pos_io);
    if (i >= n)
        return -1;
    char tmp[64];
    size_t k = 0u;
    if (p[i] == '-' || p[i] == '+')
        tmp[k++] = (char)p[i++];
    int any = 0;
    while (i < n && (isdigit(p[i]) || p[i] == '.') && k + 1u < sizeof(tmp)) {
        if (isdigit(p[i]))
            any = 1;
        tmp[k++] = (char)p[i++];
    }
    if (!any)
        return -1;
    tmp[k] = '\0';
    *out = strtod(tmp, NULL);
    *pos_io = i;
    return 0;
}

static char* parse_pdf_string(const uint8_t* p, size_t n, size_t* pos_io, size_t* out_len)
{
    size_t i = skip_ws(p, n, *pos_io);
    if (i >= n)
        return NULL;
    pdf_buf_t b;
    buf_init(&b);
    if (p[i] == '(') {
        i++;
        int depth = 1;
        while (i < n && depth > 0) {
            uint8_t c = p[i++];
            if (c == '\\' && i < n) {
                uint8_t e = p[i++];
                if (e == 'n') buf_putc(&b, '\n');
                else if (e == 'r') buf_putc(&b, '\r');
                else if (e == 't') buf_putc(&b, '\t');
                else if (e == 'b') buf_putc(&b, '\b');
                else if (e == 'f') buf_putc(&b, '\f');
                else if (e >= '0' && e <= '7') {
                    unsigned v = (unsigned)(e - '0');
                    for (int k = 0; k < 2 && i < n && p[i] >= '0' && p[i] <= '7'; k++)
                        v = (v << 3) | (unsigned)(p[i++] - '0');
                    buf_putc(&b, (char)(v & 0xFFu));
                } else if (e == '\r' || e == '\n') {
                    if (e == '\r' && i < n && p[i] == '\n')
                        i++;
                } else {
                    buf_putc(&b, (char)e);
                }
            } else if (c == '(') {
                depth++;
                buf_putc(&b, '(');
            } else if (c == ')') {
                depth--;
                if (depth > 0)
                    buf_putc(&b, ')');
            } else {
                buf_putc(&b, (char)c);
            }
        }
    } else if (p[i] == '<' && i + 1u < n && p[i + 1u] != '<') {
        i++;
        int hi = -1;
        while (i < n && p[i] != '>') {
            uint8_t c = p[i++];
            int d = -1;
            if (c >= '0' && c <= '9') d = c - '0';
            else if (c >= 'a' && c <= 'f') d = 10 + (c - 'a');
            else if (c >= 'A' && c <= 'F') d = 10 + (c - 'A');
            if (d >= 0) {
                if (hi < 0) hi = d;
                else { buf_putc(&b, (char)((hi << 4) | d)); hi = -1; }
            }
        }
        if (hi >= 0)
            buf_putc(&b, (char)(hi << 4));
        if (i < n && p[i] == '>')
            i++;
    } else {
        return NULL;
    }
    *pos_io = i;
    size_t len = b.len;
    buf_putc(&b, '\0');
    if (b.err) {
        buf_free(&b);
        return NULL;
    }
    if (out_len)
        *out_len = len;
    return (char*)b.data;
}

static size_t dict_find_key(const uint8_t* p, size_t start, size_t end, const char* key)
{
    size_t klen = strlen(key);
    size_t i = start;
    while (i + klen + 1u <= end) {
        if (p[i] == '/' && memcmp(p + i + 1u, key, klen) == 0) {
            size_t after = i + 1u + klen;
            if (after >= end || is_pdf_ws(p[after]) || is_pdf_delim(p[after]))
                return after;
        }
        i++;
    }
    return SIZE_MAX;
}

static int dict_get_ref(const uint8_t* p, size_t start, size_t end, const char* key, uint32_t* out_id)
{
    size_t pos = dict_find_key(p, start, end, key);
    if (pos == SIZE_MAX)
        return -1;
    uint32_t id = 0u, gen = 0u;
    if (parse_u32_at(p, end, &pos, &id) < 0)
        return -1;
    if (parse_u32_at(p, end, &pos, &gen) < 0)
        return -1;
    pos = skip_ws(p, end, pos);
    if (pos >= end || p[pos] != 'R')
        return -1;
    *out_id = id;
    return 0;
}

static void reader_scan_objects(pdfk_reader_t* r)
{
    const uint8_t* p = r->data;
    size_t n = r->len;
    size_t i = 0u;
    while (i < n) {
        if (isdigit(p[i]) && (i == 0u || p[i - 1u] == '\n' || p[i - 1u] == '\r' || p[i - 1u] == ' ')) {
            size_t cur = i;
            uint32_t id = 0u, gen = 0u;
            if (parse_u32_at(p, n, &cur, &id) == 0 && parse_u32_at(p, n, &cur, &gen) == 0) {
                cur = skip_ws(p, n, cur);
                if (cur + 3u <= n && memcmp(p + cur, "obj", 3u) == 0
                    && (cur + 3u == n || is_pdf_ws(p[cur + 3u]) || is_pdf_delim(p[cur + 3u]))) {
                    size_t body_start = cur + 3u;
                    size_t eo = find_bytes(p, n, body_start, "endobj", 6u);
                    if (eo != SIZE_MAX) {
                        (void)reader_add_obj(r, id, body_start, eo);
                        i = eo + 6u;
                        continue;
                    }
                }
            }
        }
        i++;
    }
    size_t tr = find_bytes(p, n, 0u, "trailer", 7u);
    while (tr != SIZE_MAX) {
        size_t next_tr = find_bytes(p, n, tr + 7u, "trailer", 7u);
        size_t end_tr = (next_tr != SIZE_MAX) ? next_tr : n;
        (void)dict_get_ref(p, tr, end_tr, "Root", &r->root_id);
        (void)dict_get_ref(p, tr, end_tr, "Info", &r->info_id);
        tr = next_tr;
    }
    if (r->root_id == 0u) {
        for (size_t k = 0u; k < r->nobjs; k++) {
            size_t tp = dict_find_key(p, r->objs[k].start, r->objs[k].end, "Type");
            if (tp != SIZE_MAX) {
                tp = skip_ws(p, r->objs[k].end, tp);
                if (tp + 8u <= r->objs[k].end && memcmp(p + tp, "/Catalog", 8u) == 0) {
                    r->root_id = r->objs[k].id;
                    break;
                }
            }
        }
    }
}

static void reader_collect_pages(pdfk_reader_t* r, uint32_t node_id, double inh_w, double inh_h, int depth)
{
    if (depth > 32 || r->npages >= PDFK_MAX_PAGES)
        return;
    const pdf_obj_loc_t* obj = reader_find_obj(r, node_id);
    if (!obj)
        return;
    const uint8_t* p = r->data;
    double pw = inh_w, ph = inh_h;
    size_t mb = dict_find_key(p, obj->start, obj->end, "MediaBox");
    if (mb != SIZE_MAX) {
        mb = skip_ws(p, obj->end, mb);
        if (mb < obj->end && p[mb] == '[') {
            mb++;
            double x0 = 0, y0 = 0, x1 = 612, y1 = 792;
            if (parse_double_at(p, obj->end, &mb, &x0) == 0
                && parse_double_at(p, obj->end, &mb, &y0) == 0
                && parse_double_at(p, obj->end, &mb, &x1) == 0
                && parse_double_at(p, obj->end, &mb, &y1) == 0) {
                pw = fabs(x1 - x0);
                ph = fabs(y1 - y0);
            }
        }
    }
    size_t kids = dict_find_key(p, obj->start, obj->end, "Kids");
    if (kids != SIZE_MAX) {
        kids = skip_ws(p, obj->end, kids);
        if (kids < obj->end && p[kids] == '[') {
            kids++;
            while (kids < obj->end) {
                kids = skip_ws(p, obj->end, kids);
                if (kids >= obj->end || p[kids] == ']')
                    break;
                uint32_t kid = 0u, gen = 0u;
                if (parse_u32_at(p, obj->end, &kids, &kid) < 0 || parse_u32_at(p, obj->end, &kids, &gen) < 0)
                    break;
                kids = skip_ws(p, obj->end, kids);
                if (kids < obj->end && p[kids] == 'R') {
                    kids++;
                    reader_collect_pages(r, kid, pw, ph, depth + 1);
                }
            }
        }
        return;
    }
    if (r->npages == r->cap_pages) {
        size_t nc = r->cap_pages ? r->cap_pages * 2u : 16u;
        if (nc > SIZE_MAX / sizeof(pdf_rpage_t))
            return;
        pdf_rpage_t* np = (pdf_rpage_t*)realloc(r->pages, nc * sizeof(pdf_rpage_t));
        if (!np)
            return;
        r->pages = np;
        r->cap_pages = nc;
    }
    pdf_rpage_t* rp = &r->pages[r->npages++];
    memset(rp, 0, sizeof(*rp));
    rp->obj_id = node_id;
    rp->width = pw;
    rp->height = ph;

    size_t cpos = dict_find_key(p, obj->start, obj->end, "Contents");
    if (cpos != SIZE_MAX) {
        cpos = skip_ws(p, obj->end, cpos);
        if (cpos < obj->end && p[cpos] == '[') {
            cpos++;
            size_t cap = 4u;
            rp->content_ids = (uint32_t*)malloc(cap * sizeof(uint32_t));
            while (rp->content_ids && cpos < obj->end) {
                cpos = skip_ws(p, obj->end, cpos);
                if (cpos >= obj->end || p[cpos] == ']')
                    break;
                uint32_t cid = 0u, gen = 0u;
                if (parse_u32_at(p, obj->end, &cpos, &cid) < 0 || parse_u32_at(p, obj->end, &cpos, &gen) < 0)
                    break;
                cpos = skip_ws(p, obj->end, cpos);
                if (cpos < obj->end && p[cpos] == 'R') {
                    cpos++;
                    if (rp->ncontents == cap) {
                        cap *= 2u;
                        uint32_t* nc = (uint32_t*)realloc(rp->content_ids, cap * sizeof(uint32_t));
                        if (!nc) break;
                        rp->content_ids = nc;
                    }
                    rp->content_ids[rp->ncontents++] = cid;
                }
            }
        } else {
            uint32_t cid = 0u, gen = 0u;
            if (parse_u32_at(p, obj->end, &cpos, &cid) == 0 && parse_u32_at(p, obj->end, &cpos, &gen) == 0) {
                cpos = skip_ws(p, obj->end, cpos);
                if (cpos < obj->end && p[cpos] == 'R') {
                    rp->content_ids = (uint32_t*)malloc(sizeof(uint32_t));
                    if (rp->content_ids) {
                        rp->content_ids[0] = cid;
                        rp->ncontents = 1u;
                    }
                }
            }
        }
    }
}

static void reader_parse_meta(pdfk_reader_t* r)
{
    if (!r->info_id)
        return;
    const pdf_obj_loc_t* obj = reader_find_obj(r, r->info_id);
    if (!obj)
        return;
    static const char* const keys[6] = { "Title", "Author", "Subject", "Keywords", "Creator", "Producer" };
    char** dsts[6] = { &r->meta.title, &r->meta.author, &r->meta.subject, &r->meta.keywords, &r->meta.creator, &r->meta.producer };
    for (int i = 0; i < 6; i++) {
        size_t pos = dict_find_key(r->data, obj->start, obj->end, keys[i]);
        if (pos != SIZE_MAX)
            *dsts[i] = parse_pdf_string(r->data, obj->end, &pos, NULL);
    }
}

static void reader_parse_outlines(pdfk_reader_t* r, uint32_t cat_id)
{
    const pdf_obj_loc_t* cat = reader_find_obj(r, cat_id);
    if (!cat)
        return;
    uint32_t oid = 0u;
    if (dict_get_ref(r->data, cat->start, cat->end, "Outlines", &oid) < 0)
        return;
    const pdf_obj_loc_t* ol = reader_find_obj(r, oid);
    if (!ol)
        return;
    uint32_t cur = 0u;
    if (dict_get_ref(r->data, ol->start, ol->end, "First", &cur) < 0)
        return;
    size_t cap = 0u;
    int guard = 0;
    while (cur && guard++ < 4096) {
        const pdf_obj_loc_t* it = reader_find_obj(r, cur);
        if (!it)
            break;
        size_t tpos = dict_find_key(r->data, it->start, it->end, "Title");
        char* title = (tpos != SIZE_MAX) ? parse_pdf_string(r->data, it->end, &tpos, NULL) : NULL;
        uint32_t pg_idx = 0u;
        size_t dpos = dict_find_key(r->data, it->start, it->end, "Dest");
        if (dpos != SIZE_MAX) {
            dpos = skip_ws(r->data, it->end, dpos);
            if (dpos < it->end && r->data[dpos] == '[') {
                dpos++;
                uint32_t pid = 0u, gen = 0u;
                if (parse_u32_at(r->data, it->end, &dpos, &pid) == 0 && parse_u32_at(r->data, it->end, &dpos, &gen) == 0) {
                    for (size_t k = 0u; k < r->npages; k++) {
                        if (r->pages[k].obj_id == pid) {
                            pg_idx = (uint32_t)k;
                            break;
                        }
                    }
                }
            }
        }
        if (title) {
            if (r->nbms == cap) {
                size_t nc = cap ? cap * 2u : 8u;
                pdfk_bookmark_t* nb = (pdfk_bookmark_t*)realloc(r->bms, nc * sizeof(pdfk_bookmark_t));
                if (!nb) { free(title); break; }
                r->bms = nb;
                cap = nc;
            }
            r->bms[r->nbms++] = (pdfk_bookmark_t){ title, pg_idx, 0.0 };
        }
        uint32_t nxt = 0u;
        if (dict_get_ref(r->data, it->start, it->end, "Next", &nxt) < 0 || nxt == cur)
            break;
        cur = nxt;
    }
}

static void reader_parse_fields(pdfk_reader_t* r, uint32_t cat_id)
{
    const pdf_obj_loc_t* cat = reader_find_obj(r, cat_id);
    if (!cat)
        return;
    size_t fp = dict_find_key(r->data, cat->start, cat->end, "Fields");
    if (fp == SIZE_MAX)
        return;
    fp = skip_ws(r->data, cat->end, fp);
    if (fp >= cat->end || r->data[fp] != '[')
        return;
    fp++;
    size_t cap = 0u;
    while (fp < cat->end) {
        fp = skip_ws(r->data, cat->end, fp);
        if (fp >= cat->end || r->data[fp] == ']')
            break;
        uint32_t fid = 0u, gen = 0u;
        if (parse_u32_at(r->data, cat->end, &fp, &fid) < 0 || parse_u32_at(r->data, cat->end, &fp, &gen) < 0)
            break;
        fp = skip_ws(r->data, cat->end, fp);
        if (fp >= cat->end || r->data[fp] != 'R')
            break;
        fp++;
        const pdf_obj_loc_t* fo = reader_find_obj(r, fid);
        if (!fo)
            continue;
        size_t tpos = dict_find_key(r->data, fo->start, fo->end, "T");
        char* name = (tpos != SIZE_MAX) ? parse_pdf_string(r->data, fo->end, &tpos, NULL) : NULL;
        if (!name)
            continue;
        int is_cb = 0, checked = 0;
        size_t ft = dict_find_key(r->data, fo->start, fo->end, "FT");
        if (ft != SIZE_MAX) {
            ft = skip_ws(r->data, fo->end, ft);
            if (ft + 4u <= fo->end && memcmp(r->data + ft, "/Btn", 4u) == 0)
                is_cb = 1;
        }
        char* val = NULL;
        size_t vp = dict_find_key(r->data, fo->start, fo->end, "V");
        if (vp != SIZE_MAX) {
            vp = skip_ws(r->data, fo->end, vp);
            if (is_cb) {
                if (vp + 4u <= fo->end && memcmp(r->data + vp, "/Yes", 4u) == 0)
                    checked = 1;
                val = pdf_strdup(checked ? "Yes" : "Off");
            } else {
                val = parse_pdf_string(r->data, fo->end, &vp, NULL);
            }
        }
        if (r->nfields == cap) {
            size_t nc = cap ? cap * 2u : 8u;
            pdfk_field_t* nf = (pdfk_field_t*)realloc(r->fields, nc * sizeof(pdfk_field_t));
            if (!nf) { free(name); free(val); break; }
            r->fields = nf;
            cap = nc;
        }
        r->fields[r->nfields++] = (pdfk_field_t){ name, val ? val : pdf_strdup(""), 0u, is_cb, checked, 0, 0, 0, 0 };
    }
}

pdfk_reader_t* pdfk_reader_open(const uint8_t* data, size_t len)
{
    if (!data || len < 8u || find_bytes(data, len < 1024u ? len : 1024u, 0u, "%PDF-", 5u) == SIZE_MAX)
        return NULL;
    pdfk_reader_t* r = (pdfk_reader_t*)calloc(1u, sizeof(*r));
    if (!r)
        return NULL;
    r->data = (uint8_t*)malloc(len);
    if (!r->data) {
        free(r);
        return NULL;
    }
    memcpy(r->data, data, len);
    r->len = len;
    reader_scan_objects(r);
    reader_parse_meta(r);
    if (r->root_id) {
        const pdf_obj_loc_t* cat = reader_find_obj(r, r->root_id);
        uint32_t pages_id = 0u;
        if (cat && dict_get_ref(r->data, cat->start, cat->end, "Pages", &pages_id) == 0)
            reader_collect_pages(r, pages_id, 612.0, 792.0, 0);
        reader_parse_outlines(r, r->root_id);
        reader_parse_fields(r, r->root_id);
    }
    return r;
}

void pdfk_reader_free(pdfk_reader_t* r)
{
    if (!r)
        return;
    free(r->data);
    free(r->objs);
    meta_free(&r->meta);
    for (size_t i = 0u; i < r->npages; i++)
        free(r->pages[i].content_ids);
    free(r->pages);
    for (size_t i = 0u; i < r->nbms; i++)
        free(r->bms[i].title);
    free(r->bms);
    for (size_t i = 0u; i < r->nfields; i++) {
        free(r->fields[i].name);
        free(r->fields[i].value);
    }
    free(r->fields);
    free(r);
}

uint32_t pdfk_reader_page_count(const pdfk_reader_t* r)
{
    return r ? (uint32_t)r->npages : 0u;
}

int pdfk_reader_page_size(const pdfk_reader_t* r, uint32_t page_idx, double* out_w, double* out_h)
{
    if (!r || page_idx >= r->npages)
        return PDFK_ERR_RANGE;
    if (out_w) *out_w = r->pages[page_idx].width;
    if (out_h) *out_h = r->pages[page_idx].height;
    return PDFK_OK;
}

const pdfk_meta_t* pdfk_reader_meta(const pdfk_reader_t* r)
{
    return r ? &r->meta : NULL;
}

size_t pdfk_reader_bookmark_count(const pdfk_reader_t* r) { return r ? r->nbms : 0u; }
const pdfk_bookmark_t* pdfk_reader_bookmark(const pdfk_reader_t* r, size_t idx)
{
    return (r && idx < r->nbms) ? &r->bms[idx] : NULL;
}

size_t pdfk_reader_field_count(const pdfk_reader_t* r) { return r ? r->nfields : 0u; }
const pdfk_field_t* pdfk_reader_field(const pdfk_reader_t* r, size_t idx)
{
    return (r && idx < r->nfields) ? &r->fields[idx] : NULL;
}

static int reader_decode_stream(const pdfk_reader_t* r, uint32_t obj_id, uint8_t** out_buf, size_t* out_len)
{
    const pdf_obj_loc_t* obj = reader_find_obj(r, obj_id);
    if (!obj)
        return -1;
    size_t st = find_bytes(r->data, obj->end, obj->start, "stream", 6u);
    if (st == SIZE_MAX)
        return -1;
    size_t sdata = st + 6u;
    if (sdata < obj->end && r->data[sdata] == '\r')
        sdata++;
    if (sdata < obj->end && r->data[sdata] == '\n')
        sdata++;
    size_t es = find_bytes(r->data, obj->end, sdata, "endstream", 9u);
    if (es == SIZE_MAX)
        return -1;
    while (es > sdata && (r->data[es - 1u] == '\n' || r->data[es - 1u] == '\r'))
        es--;
    size_t slen = es - sdata;
    int is_flate = (dict_find_key(r->data, obj->start, st, "FlateDecode") != SIZE_MAX);
    if (is_flate) {
        dyn_outbuf_t ob = { NULL, 0u, 0u, 64u << 20, 0 };
        if (dyn_zlib_inflate(r->data + sdata, slen, &ob) != 0) {
            free(ob.buf);
            return -1;
        }
        *out_buf = ob.buf;
        *out_len = ob.len;
        return 0;
    }
    uint8_t* cp = (uint8_t*)malloc(slen + 1u);
    if (!cp)
        return -1;
    if (slen > 0u)
        memcpy(cp, r->data + sdata, slen);
    cp[slen] = '\0';
    *out_buf = cp;
    *out_len = slen;
    return 0;
}

static void extract_text_from_stream(const uint8_t* s, size_t n, pdf_buf_t* out)
{
    size_t i = 0u;
    int in_bt = 0;
    while (i < n) {
        i = skip_ws(s, n, i);
        if (i >= n)
            break;
        if (s[i] == '(' || (s[i] == '<' && i + 1u < n && s[i + 1u] != '<')) {
            size_t slen = 0u;
            char* str = parse_pdf_string(s, n, &i, &slen);
            if (str) {
                if (in_bt && slen > 0u) {
                    if (out->len > 0u && out->data[out->len - 1u] != '\n' && out->data[out->len - 1u] != ' ')
                        buf_putc(out, ' ');
                    buf_write(out, str, slen);
                }
                free(str);
            }
        } else if (s[i] == '[') {
            i++;
            while (i < n && s[i] != ']') {
                i = skip_ws(s, n, i);
                if (i >= n || s[i] == ']')
                    break;
                if (s[i] == '(' || (s[i] == '<' && i + 1u < n && s[i + 1u] != '<')) {
                    size_t slen = 0u;
                    char* str = parse_pdf_string(s, n, &i, &slen);
                    if (str) {
                        if (in_bt && slen > 0u)
                            buf_write(out, str, slen);
                        free(str);
                    }
                } else {
                    while (i < n && !is_pdf_ws(s[i]) && !is_pdf_delim(s[i]))
                        i++;
                }
            }
            if (i < n && s[i] == ']')
                i++;
        } else {
            size_t tok_s = i;
            if (is_pdf_delim(s[i])) {
                i++;
            } else {
                while (i < n && !is_pdf_ws(s[i]) && !is_pdf_delim(s[i]))
                    i++;
            }
            size_t tlen = i - tok_s;
            if (tlen == 2u && memcmp(s + tok_s, "BT", 2u) == 0)
                in_bt = 1;
            else if (tlen == 2u && memcmp(s + tok_s, "ET", 2u) == 0) {
                in_bt = 0;
                if (out->len > 0u && out->data[out->len - 1u] != '\n')
                    buf_putc(out, '\n');
            }
        }
    }
}

int pdfk_reader_extract_text(const pdfk_reader_t* r, uint32_t page_idx, char** out_str, size_t* out_len)
{
    if (!r || page_idx >= r->npages || !out_str || !out_len)
        return PDFK_ERR_ARG;
    pdf_buf_t out;
    buf_init(&out);
    const pdf_rpage_t* rp = &r->pages[page_idx];
    for (size_t i = 0u; i < rp->ncontents; i++) {
        uint8_t* stream = NULL;
        size_t slen = 0u;
        if (reader_decode_stream(r, rp->content_ids[i], &stream, &slen) == 0 && stream) {
            extract_text_from_stream(stream, slen, &out);
            free(stream);
        }
    }
    while (out.len > 0u && (out.data[out.len - 1u] == '\n' || out.data[out.len - 1u] == ' '))
        out.len--;
    size_t flen = out.len;
    buf_putc(&out, '\0');
    if (out.err) {
        buf_free(&out);
        return PDFK_ERR_NOMEM;
    }
    *out_str = (char*)out.data;
    *out_len = flen;
    return PDFK_OK;
}

static int copy_page_content(pdfk_writer_t* w, const pdfk_reader_t* r, uint32_t page_idx)
{
    if (page_idx >= r->npages)
        return PDFK_ERR_RANGE;
    const pdf_rpage_t* rp = &r->pages[page_idx];
    int pi = pdfk_writer_add_page(w, rp->width, rp->height);
    if (pi < 0)
        return pi;
    for (size_t i = 0u; i < rp->ncontents; i++) {
        uint8_t* stream = NULL;
        size_t slen = 0u;
        if (reader_decode_stream(r, rp->content_ids[i], &stream, &slen) == 0 && stream) {
            buf_write(&w->pages[pi].content, stream, slen);
            buf_putc(&w->pages[pi].content, '\n');
            free(stream);
        }
    }
    return PDFK_OK;
}

int pdfk_merge(const uint8_t* const* docs, const size_t* lens, size_t ndocs, uint8_t** out_buf, size_t* out_len)
{
    if (!docs || !lens || ndocs == 0u || !out_buf || !out_len)
        return PDFK_ERR_ARG;
    pdfk_writer_t* w = pdfk_writer_new(1);
    if (!w)
        return PDFK_ERR_NOMEM;
    for (size_t d = 0u; d < ndocs; d++) {
        pdfk_reader_t* r = pdfk_reader_open(docs[d], lens[d]);
        if (!r) {
            pdfk_writer_free(w);
            return PDFK_ERR_FORMAT;
        }
        uint32_t np = pdfk_reader_page_count(r);
        for (uint32_t p = 0u; p < np; p++) {
            int rc = copy_page_content(w, r, p);
            if (rc != PDFK_OK) {
                pdfk_reader_free(r);
                pdfk_writer_free(w);
                return rc;
            }
        }
        pdfk_reader_free(r);
    }
    int rc = pdfk_writer_save(w, out_buf, out_len);
    pdfk_writer_free(w);
    return rc;
}

int pdfk_extract_pages(const uint8_t* doc, size_t len, const uint32_t* page_indices, size_t npages,
    uint8_t** out_buf, size_t* out_len)
{
    if (!doc || len == 0u || !page_indices || npages == 0u || !out_buf || !out_len)
        return PDFK_ERR_ARG;
    pdfk_reader_t* r = pdfk_reader_open(doc, len);
    if (!r)
        return PDFK_ERR_FORMAT;
    pdfk_writer_t* w = pdfk_writer_new(1);
    if (!w) {
        pdfk_reader_free(r);
        return PDFK_ERR_NOMEM;
    }
    for (size_t i = 0u; i < npages; i++) {
        int rc = copy_page_content(w, r, page_indices[i]);
        if (rc != PDFK_OK) {
            pdfk_reader_free(r);
            pdfk_writer_free(w);
            return rc;
        }
    }
    pdfk_reader_free(r);
    int rc = pdfk_writer_save(w, out_buf, out_len);
    pdfk_writer_free(w);
    return rc;
}
