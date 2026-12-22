#ifndef CG_INT_H
#define CG_INT_H

#include <stdlib.h>
#include <string.h>

#include "../dyn-cellgrid.h"
#include "../dyn-unicode-width.h"

#define CG_EXT 0x80000000u
#define CG_ATTR_OK (0xffu | ANSI_UL_MASK)
#define CG_ATTR_VISIBLE_BLANK (ANSI_UL_MASK | ANSI_STRIKE | ANSI_OVERLINE | ANSI_INVERSE)

typedef struct {
    uint32_t g;
    ansi_color_t fg, bg, ul;
    uint16_t attrs, link;
    uint8_t width, pad[3];
} cg_cell_t;

static inline int cg_cell_style_eq(const cg_cell_t* a, const cg_cell_t* b)
{
    return !memcmp(&a->fg, &b->fg, sizeof a->fg) && !memcmp(&a->bg, &b->bg, sizeof a->bg) && !memcmp(&a->ul, &b->ul, sizeof a->ul);
}

typedef struct {
    uint8_t len;
    uint8_t b[31];
} cg_ext_t;

typedef struct {
    char* uri;
    char* id;
    uint32_t un, idn;
    uint8_t sn;
    char scheme[CG_LINK_SCHEME_MAX + 1];
} cg_linkrec_t;

struct cg_grid {
    cg_alloc_fn alloc;
    uint32_t amb;
    uint64_t id;
    int w, h;
    size_t n;
    cg_cell_t* c;
    uint16_t *dlo, *dhi, *ry;
    cg_ext_t* ext;
    uint32_t ext_n, ext_cap, ext_free, ext_live;
    cg_linkrec_t* lk;
    uint32_t lk_n, lk_cap;
    uint32_t* lh;
    uint32_t lh_cap, gc_epoch, dgen;
};

static inline cg_cell_t* cg_row(const cg_grid_t* g, int y)
{
    return g->c + (size_t)g->ry[y] * (size_t)g->w;
}

typedef struct {
    const uint8_t* b;
    size_t n;
    int width;
    uint8_t buf[CG_CLUSTER_MAX + 8];
} cg_cluster_t;

typedef struct {
    int x0, y, n;
    cg_cell_t c[4];
    uint8_t len[4];
    uint8_t b[4][31];
} cg_snap_t;

void* cg_mem(cg_alloc_fn a, void* p, size_t n);
int cg_style_ok(const ansi_style_t* st);
ansi_style_t cg_quant(const ansi_style_t* st, const ansi_profile_t* pr);
ansi_color_t cg_color_norm(ansi_color_t c);
size_t cg_utf8_put(uint8_t* o, uint32_t cp);
int cg_cluster_next(const cg_grid_t* g, const uint8_t* s, size_t n, size_t* pos, cg_cluster_t* out);
const uint8_t* cg_cell_text(const cg_grid_t* g, const cg_cell_t* c, uint8_t tmp[4], size_t* n);
int cg_cell_same(const cg_grid_t* a, const cg_cell_t* x, const cg_grid_t* b, const cg_cell_t* y);
int cg_write_cluster(cg_grid_t* g, int x, int y, const uint8_t* b, size_t n, int width, const ansi_style_t* st, unsigned link);
void cg_mark(cg_grid_t* g, int y, int x0, int x1);
void cg_cell_style(const cg_cell_t* c, ansi_style_t* st);
int cg_link_xlate(cg_grid_t* dst, const cg_grid_t* src, unsigned id, const char* const* schemes);
const cg_linkrec_t* cg_link_rec(const cg_grid_t* g, unsigned id);
int cg_cell_blank_plain(const cg_cell_t* c);
int cg_row_copy(cg_grid_t* dst, int y, const cg_grid_t* src);
void cg_scroll_rows(cg_grid_t* g, int top, int bottom, int n, const ansi_style_t* st);
void cg_shift_row(cg_grid_t* g, int y, int x, int n, const ansi_style_t* st);
void cg_blank_cell(cg_grid_t* g, cg_cell_t* c);
void cg_damage_clear(cg_grid_t* g);
void cg_grid_reset_blank(cg_grid_t* g);
void cg_snap_save(const cg_grid_t* g, int x, int y, cg_snap_t* s);
int cg_snap_restore(cg_grid_t* g, const cg_snap_t* s);

#endif
