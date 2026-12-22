#ifndef DYN_PDFK_H
#define DYN_PDFK_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PDFK_OK 0
#define PDFK_ERR_ARG (-1)
#define PDFK_ERR_NOMEM (-2)
#define PDFK_ERR_FORMAT (-3)
#define PDFK_ERR_RANGE (-4)

typedef struct {
    double r;
    double g;
    double b;
} pdfk_rgb_t;

typedef struct {
    char* title;
    char* author;
    char* subject;
    char* keywords;
    char* creator;
    char* producer;
} pdfk_meta_t;

typedef struct {
    char* name;
    char* value;
    uint32_t page_idx;
    int is_checkbox;
    int checked;
    double x, y, w, h;
} pdfk_field_t;

typedef struct {
    char* title;
    uint32_t page_idx;
    double y;
} pdfk_bookmark_t;

typedef struct pdfk_writer pdfk_writer_t;
typedef struct pdfk_reader pdfk_reader_t;

pdfk_writer_t* pdfk_writer_new(int compress);
void pdfk_writer_free(pdfk_writer_t* w);

int pdfk_writer_set_meta(pdfk_writer_t* w, const char* key, const char* val);
int pdfk_writer_add_page(pdfk_writer_t* w, double width, double height);
uint32_t pdfk_writer_page_count(const pdfk_writer_t* w);

int pdfk_writer_embed_jpeg(pdfk_writer_t* w, const uint8_t* jpg, size_t len, uint32_t img_w, uint32_t img_h);
int pdfk_writer_embed_rgba(pdfk_writer_t* w, const uint8_t* rgba, uint32_t img_w, uint32_t img_h);
int pdfk_writer_embed_font(pdfk_writer_t* w, const char* name, const uint8_t* ttf, size_t len);

int pdfk_page_draw_text(pdfk_writer_t* w, uint32_t page_idx, const char* text, size_t text_len,
    double x, double y, const char* font_name, double font_size, pdfk_rgb_t color, double rotate_deg);
int pdfk_page_draw_line(pdfk_writer_t* w, uint32_t page_idx, double x1, double y1, double x2, double y2,
    pdfk_rgb_t stroke, double line_width);
int pdfk_page_draw_rect(pdfk_writer_t* w, uint32_t page_idx, double x, double y, double rw, double rh,
    int has_fill, pdfk_rgb_t fill, int has_stroke, pdfk_rgb_t stroke, double line_width);
int pdfk_page_draw_circle(pdfk_writer_t* w, uint32_t page_idx, double cx, double cy, double r,
    int has_fill, pdfk_rgb_t fill, int has_stroke, pdfk_rgb_t stroke, double line_width);
int pdfk_page_draw_image(pdfk_writer_t* w, uint32_t page_idx, int img_id, double x, double y, double rw, double rh);
int pdfk_page_add_link(pdfk_writer_t* w, uint32_t page_idx, double x, double y, double rw, double rh, const char* url);
int pdfk_page_add_field(pdfk_writer_t* w, uint32_t page_idx, const char* name, int is_checkbox,
    double x, double y, double rw, double rh, const char* value, int checked);
int pdfk_writer_add_bookmark(pdfk_writer_t* w, const char* title, uint32_t page_idx, double y);

int pdfk_writer_save(pdfk_writer_t* w, uint8_t** out_buf, size_t* out_len);

pdfk_reader_t* pdfk_reader_open(const uint8_t* data, size_t len);
void pdfk_reader_free(pdfk_reader_t* r);

uint32_t pdfk_reader_page_count(const pdfk_reader_t* r);
int pdfk_reader_page_size(const pdfk_reader_t* r, uint32_t page_idx, double* out_w, double* out_h);
const pdfk_meta_t* pdfk_reader_meta(const pdfk_reader_t* r);
int pdfk_reader_extract_text(const pdfk_reader_t* r, uint32_t page_idx, char** out_str, size_t* out_len);
size_t pdfk_reader_bookmark_count(const pdfk_reader_t* r);
const pdfk_bookmark_t* pdfk_reader_bookmark(const pdfk_reader_t* r, size_t idx);
size_t pdfk_reader_field_count(const pdfk_reader_t* r);
const pdfk_field_t* pdfk_reader_field(const pdfk_reader_t* r, size_t idx);

int pdfk_merge(const uint8_t* const* docs, const size_t* lens, size_t ndocs, uint8_t** out_buf, size_t* out_len);
int pdfk_extract_pages(const uint8_t* doc, size_t len, const uint32_t* page_indices, size_t npages,
    uint8_t** out_buf, size_t* out_len);

#ifdef __cplusplus
}
#endif

#endif
