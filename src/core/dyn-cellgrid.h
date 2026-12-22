#ifndef DYN_CELLGRID_H
#define DYN_CELLGRID_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-ansi.h"
#include "dyn-vtparse.h"

#define CG_E_RANGE (-1)
#define CG_E_NOMEM (-2)
#define CG_E_LINKS (-3)
#define CG_E_SIZE (-4)
#define CG_E_INVAL (-5)
#define CG_E_INTR (-6)

#define CG_SIDE_MAX 65535
#define CG_CELLS_MAX ((size_t)1 << 22)
#define CG_POS_MAX (1 << 20)
#define CG_CLUSTER_MAX 31
#define CG_TEXT_MAX ((size_t)16 << 20)
#define CG_LINKS_MAX 65535
#define CG_LINK_SCHEME_MAX 31

#define CG_R_SYNC 1u
#define CG_R_GRAPHEMES 2u
#define CG_R_REPEAT 4u
#define CG_R_ERASE 8u
#define CG_R_KEEP_PEN 16u
#define CG_R_CTRL 32u
#define CG_R_ALL 63u

#define CG_CUR_KEEP 0
#define CG_CUR_HIDE 1
#define CG_CUR_SHOW 2

#define CG_VT_LEGACY 1u

/* Allocator hook, realloc-like (NULL: realloc/free; size 0 frees). Errors are negative CG_E_* codes; the object is unchanged. */
typedef void* (*cg_alloc_fn)(void* ptr, size_t size);

/* ambiguous: columns of East Asian Ambiguous (1 or 2, 0 = 1); alloc may be NULL. */
typedef struct {
    uint32_t ambiguous;
    cg_alloc_fn alloc;
} cg_cfg_t;

typedef struct {
    int x, y, w, h;
} cg_rect_t;

/* text/len: the cluster's UTF-8 (a blank is " ", a wide continuation ""), width 0, 1 or 2; valid until the grid changes. */
typedef struct {
    const uint8_t* text;
    size_t len;
    uint8_t buf[4];
    int width;
    ansi_style_t style;
    unsigned link;
} cg_view_t;

/* Layers draw bottom to top by z (ties keep array order); src w = h = 0 is the whole grid.
   A blank with default background and no visible attribute is skipped unless opaque. */
typedef struct {
    const struct cg_grid* grid;
    int x, y, z;
    cg_rect_t src;
    int opaque;
} cg_layer_t;

/* flags is a mask of CG_R_*; profile gates colours and underline styles; cursor is CG_CUR_KEEP, HIDE or SHOW at (cx, cy). */
typedef struct {
    unsigned flags;
    ansi_profile_t profile;
    int cursor, cx, cy;
} cg_render_opts_t;

typedef struct cg_grid cg_grid_t;
typedef struct cg_screen cg_screen_t;
typedef struct cg_vt cg_vt_t;

/* New w x h grid of blank cells (0 is allowed): CG_E_RANGE when a side exceeds CG_SIDE_MAX or w*h exceeds CG_CELLS_MAX. */
int cg_grid_new(cg_grid_t** out, const cg_cfg_t* cfg, int w, int h);

/* Frees the grid and everything it owns; g may be NULL. */
void cg_grid_free(cg_grid_t* g);

/* Keeps the top-left overlap, new cells are blank; a wide character cut by the new edge becomes blank. */
int cg_grid_resize(cg_grid_t* g, int w, int h);

/* Deep copy including links; the copy has its own damage state (all rows damaged). */
int cg_grid_copy(cg_grid_t** out, const cg_grid_t* src);

/* Columns and rows. */
int cg_width(const cg_grid_t* g);
int cg_height(const cg_grid_t* g);

/* Every cell becomes a blank in st (NULL = default style); links are kept. */
int cg_clear(cg_grid_t* g, const ansi_style_t* st);

/* Repeats the first cluster of s (n = 0: a blank) over r clipped to the grid; an odd last column stays blank for a wide one.
   Zero-width or control text is CG_E_INVAL. */
int cg_fill(cg_grid_t* g, cg_rect_t r, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link);

/* Writes s from (x, y) inside clip (NULL = grid): controls and zero-width clusters dropped, a wide one cut by the edge blanked.
   Clusters over CG_CLUSTER_MAX bytes keep their longest whole-code-point prefix; *next is the column after the text. */
int cg_put(cg_grid_t* g, int x, int y, const uint8_t* s, size_t n, const ansi_style_t* st, unsigned link, const cg_rect_t* clip, int* next);

/* Interns an OSC 8 link (uri, optional id) checked by ansi_link_open with schemes (NULL = default list): 1..CG_LINKS_MAX or <0. */
int cg_link(cg_grid_t* g, const uint8_t* uri, size_t n, const uint8_t* id, size_t idn, const char* const* schemes);

/* Link id to its strings (valid until the next cg_link); CG_E_RANGE for an unknown id. */
int cg_link_get(const cg_grid_t* g, unsigned id, const char** uri, size_t* n, const char** lid, size_t* idn);

/* The cell at (x, y); CG_E_RANGE outside the grid. */
int cg_get(const cg_grid_t* g, int x, int y, cg_view_t* v);

/* Row y as UTF-8 text with blanks as spaces and continuations skipped; the byte count (a size query when cap is short), never a NUL. */
ptrdiff_t cg_row_text(const cg_grid_t* g, int y, char* out, size_t cap);

/* Draws n layers into dst, clipped to dst; layers may share dst's size or not, grids with other link tables are translated. */
int cg_composite(cg_grid_t* dst, const cg_layer_t* layers, size_t n);

/* 0 when every invariant holds (wide lead + one continuation, no orphan, canonical cells, live clusters and links), else the first broken one. */
int cg_check(const cg_grid_t* g);

/* Cell-by-cell equality by content (clusters, styles, links by uri and id); with pr both sides are first reduced to that profile. */
int cg_equal(const cg_grid_t* a, const cg_grid_t* b, const ansi_profile_t* pr);

/* A terminal-state model of w x h cells that starts blank; front is what the terminal shows after the last committed render. */
int cg_screen_new(cg_screen_t** out, const cg_cfg_t* cfg, int w, int h);

/* Frees the screen; s may be NULL. */
void cg_screen_free(cg_screen_t* s);

/* New size; the next render repaints everything. */
int cg_screen_resize(cg_screen_t* s, int w, int h);

/* Forgets what the terminal shows (after a resize, a suspend or foreign output): the next render clears and repaints. */
void cg_screen_invalidate(cg_screen_t* s);

/* The grid the terminal is believed to show. */
const cg_grid_t* cg_screen_front(const cg_screen_t* s);

/* Bytes that turn the front into back (wrapped in mode 2026 with CG_R_SYNC when non-empty); above cap nothing changes,
   otherwise front, damage, pen and cursor are committed. */
ptrdiff_t cg_render(cg_screen_t* s, cg_grid_t* back, const cg_render_opts_t* o, char* out, size_t cap);

/* Terminal emulator model: events from vtparse write clusters at a cursor with SGR, OSC 8, erase, scroll, insert/delete and autowrap with deferred wrap. */
int cg_vt_new(cg_vt_t** out, const cg_cfg_t* cfg, int w, int h, unsigned flags);

/* Frees the model; v may be NULL. */
void cg_vt_free(cg_vt_t* v);

/* Applies one vtparse event; unknown sequences are ignored. */
void cg_vt_event(cg_vt_t* v, const vtp_event_t* ev);

/* Parses n bytes with an internal vtparse and applies them; 0 or a negative code. */
int cg_vt_feed(cg_vt_t* v, const uint8_t* s, size_t n);

/* poll (NULL: none) runs on the feeding thread about every 4 Mi cells of work; nonzero stops the feed part-way: CG_E_INTR. */
void cg_vt_set_poll(cg_vt_t* v, int (*poll)(void* ud), void* ud);

/* The model's grid. */
const cg_grid_t* cg_vt_grid(const cg_vt_t* v);

/* Cursor column, row and visibility. */
void cg_vt_cursor(const cg_vt_t* v, int* x, int* y, int* visible);

#endif
