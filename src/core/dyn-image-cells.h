#ifndef DYN_IMAGE_CELLS_H
#define DYN_IMAGE_CELLS_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-ansi.h"

/* Encoders return their exact byte count (a size query when out is NULL or cap is short) or one of these negative codes.
   They never write past cap or add a NUL; the buffer holds the sequence only when the result is <= cap. */
#define IC_E_RANGE (-1)
#define IC_E_INVAL (-2)
#define IC_E_NOMEM (-3)
#define IC_E_BIG (-4)
#define IC_E_FORMAT (-5)

#define IC_SIDE_MAX 65535
#define IC_PIXELS_MAX ((size_t)1 << 25)
#define IC_DATA_MAX ((size_t)128 << 20)
#define IC_OUT_MAX ((size_t)512 << 20)
#define IC_PATH_MAX 4096
#define IC_DIM_MAX 65535
#define IC_POS_MAX (1 << 20)
#define IC_CHUNK 4096
#define IC_COLORS_MAX 256
#define IC_PLACEHOLDERS 297
#define IC_NAME_MAX 255
#define IC_CELL_BYTES 64
#define IC_ROW_BYTES 16

#define IC_FMT_RGB 24
#define IC_FMT_RGBA 32
#define IC_FMT_PNG 100
#define IC_FMT_INDEXED 8
#define IC_FMT_INDEXED_ALPHA 16
#define IC_DEFLATED_MAX (IC_DATA_MAX + (IC_DATA_MAX >> 12) + 64)
#define IC_REPLY_MAX 4096
#define IC_REPLY_KEYS 52

#define IC_KA_TRANSMIT 't'
#define IC_KA_DISPLAY 'T'
#define IC_KA_FRAME 'f'

#define IC_KM_DIRECT 'd'
#define IC_KM_FILE 'f'
#define IC_KM_TEMP 't'
#define IC_KM_SHM 's'

#define IC_KP_Z 1u
#define IC_KP_NOMOVE 2u
#define IC_KP_VIRTUAL 4u
#define IC_KP_RELATIVE 8u

#define IC_KS_STOP 1
#define IC_KS_WAIT 2
#define IC_KS_LOOP 3

#define IC_Q_MEDIAN 0
#define IC_Q_FIXED 1

#define IC_D_NONE 0
#define IC_D_ORDERED 1
#define IC_D_FLOYD 2

#define IC_C_HALF 0
#define IC_C_QUAD 1
#define IC_C_BRAILLE 2

#define IC_DIM_AUTO 0
#define IC_DIM_CELLS 1
#define IC_DIM_PX 2
#define IC_DIM_PERCENT 3

/* Allocator hook, realloc-like (NULL: realloc/free; size 0 frees). Failures are IC_E_NOMEM and leave nothing allocated. */
typedef void* (*ic_alloc_fn)(void* ptr, size_t size);

/* Pixels, rows stride bytes apart (0 = tight): channels 3 is RGB, 4 is RGBA with straight alpha; w, h 1..IC_SIDE_MAX, w*h <= IC_PIXELS_MAX. */
typedef struct {
    const uint8_t* px;
    int w, h, channels;
    size_t stride;
} ic_img_t;

/* Kitty placement keys (0 = unset): source rect x y w h, cell offset xoff yoff, cols rows, z with IC_KP_Z, parent id/placement and hoff voff with IC_KP_RELATIVE. */
typedef struct {
    uint32_t id, number, placement;
    int x, y, w, h, xoff, yoff, cols, rows, z;
    uint32_t parent_id, parent_placement;
    int hoff, voff;
    unsigned flags;
    int quiet;
} ic_kplace_t;

/* Kitty a=f frame keys: offset x y, base frame c, edited frame r (1-based, 0 = new), gap in ms z (has_gap), composition X, background Y (has_bg). */
typedef struct {
    int x, y;
    uint32_t base, edit;
    int gap, has_gap, overwrite;
    uint32_t bg;
    int has_bg;
} ic_kframe_t;

/* Kitty a=t, a=T or a=f: payload (direct) or path/name (file, temp, shm); width/height for pixel formats, 0 for PNG; size/offset only with file media.
   inflated != 0 (direct only): data is the zlib stream (o=z) of that many bytes; indexed formats are not valid for frames. */
typedef struct {
    int action, format, medium, width, height;
    size_t size, offset, inflated;
    ic_kplace_t place;
    ic_kframe_t frame;
} ic_ksend_t;

/* Kitty a=a: state IC_KS_*, edited frame, gap in ms, current frame, loop count (0 = unset, 1 infinite, n = n-1 loops). */
typedef struct {
    uint32_t id, number;
    int state;
    uint32_t edit, current, loops;
    int gap, has_gap, quiet;
} ic_kanim_t;

/* Kitty a=c: copy rect w x h from frame src at (sx, sy) to frame dst at (dx, dy). */
typedef struct {
    uint32_t id, number, src, dst;
    int dx, dy, sx, sy, w, h, overwrite, quiet;
} ic_kcompose_t;

/* Kitty a=d: what is one of a A i I n N c C f F p P q Q r R x X y Y z Z (upper case frees image data); only the fields its key uses may be set. */
typedef struct {
    int what;
    uint32_t id, number, placement, x, y;
    int z, has_z, quiet;
} ic_kdelete_t;

/* Kitty a=q: a 1x1 pixel probe (feature = 0, format 0 = RGB, never PNG) or a keys query for action feature (kitty 0.50). */
typedef struct {
    uint32_t id;
    int feature, format;
    ic_kplace_t place;
} ic_kquery_t;

/* Unicode placeholder block for image id (24-bit colour, or the 256 palette when indexed) and optional placement id. */
typedef struct {
    uint32_t id, placement;
    int cols, rows, indexed;
} ic_kph_t;

/* Quantiser: colors 2..256 (0 = 256), method IC_Q_*, dither IC_D_*, alpha below alpha_cut (0 = 128) is transparent, bg composites over bg when has_bg. */
typedef struct {
    int colors, method, dither, alpha_cut, has_bg;
    uint8_t bg[3];
    ic_alloc_fn alloc;
} ic_quant_t;

/* Indexed image: ncol palette entries (8-bit, on the sixel percent lattice), idx w*h bytes, transparent = palette index left unpainted or -1. */
typedef struct {
    int w, h, ncol, transparent;
    uint8_t pal[IC_COLORS_MAX][3];
    uint8_t* idx;
} ic_indexed_t;

/* Cell renderer: mode IC_C_*, at most cols x rows cells (0 = no limit; never enlarged, aspect kept), alpha below alpha_cut (0 = 128) leaves the default colour. */
typedef struct {
    int mode, cols, rows, alpha_cut, has_bg;
    uint8_t bg[3];
    ansi_profile_t profile;
} ic_cells_t;

/* Dimension for iTerm2: kind IC_DIM_*, n cells, pixels or percent. */
typedef struct {
    int kind, n;
} ic_dim_t;

/* iTerm2 OSC 1337 File=: name optional (UTF-8, <= IC_NAME_MAX), stretch ignores the aspect ratio, no_move keeps the cursor, st ends with ESC \ instead of BEL. */
typedef struct {
    const char* name;
    size_t name_len;
    ic_dim_t width, height;
    int stretch, no_move, st;
} ic_iterm_t;

/* One terminal reply: ids 0 when absent; code and msg are offsets into the input; val/val_len hold each control key (a-z 0..25, A-Z 26..51; len 0 = absent). */
typedef struct {
    uint32_t id, number, placement;
    int ok;
    uint16_t code, code_len, msg, msg_len;
    uint16_t val[IC_REPLY_KEYS], val_len[IC_REPLY_KEYS];
} ic_kreply_t;

/* Parses ESC _ G keys ; OK|CODE:message ESC \ (or the body alone): 0, IC_E_BIG above IC_REPLY_MAX, else IC_E_FORMAT. */
int ic_kitty_reply(const uint8_t* p, size_t n, ic_kreply_t* out);

/* Validates a direct transmission of data under o, deflates it into *z (free with free()) and sets o->inflated. */
int ic_kitty_deflate(ic_ksend_t* o, const uint8_t* data, size_t n, uint8_t** z, size_t* zn);

/* PNG signature and IHDR check: sets w and h; IC_E_FORMAT for anything else, IC_E_RANGE above IC_SIDE_MAX or IC_PIXELS_MAX. */
int ic_png_info(const uint8_t* p, size_t n, int* w, int* h);

/* Transmit (and with IC_KA_DISPLAY place) an image or an animation frame, base64 in chunks of IC_CHUNK bytes. */
ptrdiff_t ic_kitty_send(char* out, size_t cap, const ic_ksend_t* o, const uint8_t* data, size_t n);

/* Place a transmitted image (a=p): exactly one of id and number. */
ptrdiff_t ic_kitty_place(char* out, size_t cap, const ic_kplace_t* p);

/* Delete placements or images (a=d). */
ptrdiff_t ic_kitty_delete(char* out, size_t cap, const ic_kdelete_t* d);

/* Animation control (a=a). */
ptrdiff_t ic_kitty_animate(char* out, size_t cap, const ic_kanim_t* a);

/* Frame composition (a=c). */
ptrdiff_t ic_kitty_compose(char* out, size_t cap, const ic_kcompose_t* c);

/* Query (a=q); the terminal answers before a following DA1 reply when it supports the protocol. */
ptrdiff_t ic_kitty_query(char* out, size_t cap, const ic_kquery_t* q);

/* Placeholder text: cols x rows cells of U+10EEEE with row and column diacritics, rows joined by LF, colours set per row; each side 1..IC_PLACEHOLDERS. */
ptrdiff_t ic_kitty_placeholders(char* out, size_t cap, const ic_kph_t* p);

/* Colours: quantise img to at most q->colors; the caller frees with ic_indexed_free. */
int ic_quantize(ic_indexed_t* out, const ic_img_t* img, const ic_quant_t* q);

/* Frees idx. */
void ic_indexed_free(ic_indexed_t* im, ic_alloc_fn alloc);

/* Sixel DCS sequence of an indexed image with raster attributes, RLE and palette; IC_E_BIG above IC_OUT_MAX. */
ptrdiff_t ic_sixel(char* out, size_t cap, const ic_indexed_t* im, ic_alloc_fn alloc);

/* Cell grid size for img under o. */
int ic_cells_dims(const ic_img_t* img, const ic_cells_t* o, int* cols, int* rows);

/* Rows of half-block, quadrant or braille cells joined by LF with SGR from core/ansi at o->profile; at most cols*rows*IC_CELL_BYTES + rows*IC_ROW_BYTES bytes. */
ptrdiff_t ic_cells(char* out, size_t cap, const ic_img_t* img, const ic_cells_t* o, ic_alloc_fn alloc);

/* OSC 1337 File= inline PNG (checked by ic_png_info) with name and sizing keys. */
ptrdiff_t ic_iterm(char* out, size_t cap, const ic_iterm_t* o, const uint8_t* png, size_t n);

#endif
