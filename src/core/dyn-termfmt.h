#ifndef DYN_TERMFMT_H
#define DYN_TERMFMT_H

#include <stddef.h>
#include <stdint.h>

#include "dyn-ansi.h"
#include "dyn-sb.h"

#define TF_E_NOMEM (-1)
#define TF_E_BIG (-2)
#define TF_E_INVAL (-3)
#define TF_E_INTR (-4)

/* fn (NULL: none) runs on the calling thread about every 256 Ki units of work; nonzero stops the call: TF_E_INTR. */
typedef struct {
    int (*fn)(void* ud);
    void* ud;
} tf_poll_t;

#define TF_OUT_MAX ((size_t)256 << 20)
#define TF_TEXT_MAX ((size_t)256 << 20)
#define TF_COLS_MAX 4096u
#define TF_CELLS_MAX ((size_t)1 << 24)
#define TF_WIDTH_MAX 65535
#define TF_BAR_MAX 1000

#define TF_LEFT 0
#define TF_RIGHT 1
#define TF_CENTER 2

#define TF_B_SIMPLE 0
#define TF_B_NONE 1
#define TF_B_ASCII 2
#define TF_B_UNICODE 3
#define TF_B_ROUNDED 4
#define TF_B_HEAVY 5
#define TF_B_DOUBLE 6

/* A cell is text[off, off+n) of the table's arena with an index into styles, or -1. */
typedef struct {
    size_t off;
    uint32_t n;
    int32_t style;
} tf_cell_t;

/* width 0 = from the content, max 0 = no cap; min and max are display columns, style indexes styles or -1. */
typedef struct {
    uint32_t width, min, max;
    int32_t style;
    uint8_t align;
} tf_col_t;

/* cells is nrows*ncols row-major, head is ncols or NULL; width 0 = no budget; first numbers the a11y rows. */
typedef struct {
    const char* text;
    const tf_cell_t* head;
    const tf_cell_t* cells;
    const tf_col_t* cols;
    const ansi_style_t* styles;
    size_t nrows, ncols;
    uint64_t first;
    ansi_profile_t profile;
    int32_t head_style;
    uint32_t width;
    uint8_t border, row_sep, wrap, a11y;
    tf_poll_t poll;
} tf_table_t;

/* Appends the table to out: 0, TF_E_NOMEM or TF_E_BIG (past TF_OUT_MAX). Text is sanitized, so cells cannot inject sequences.
   Over budget the widest columns shrink first (ties: the higher index), never below max(1, min, widest grapheme). */
int tf_table(const tf_table_t* t, dyn_sb_t* out);

/* Water-fill of column widths w (floors f <= w) into avail columns; leaves w when it already fits. */
void tf_fit(uint32_t* w, const uint32_t* f, size_t n, uint64_t avail);

/* Appends s as one printable line: controls and sequences removed, newlines and tabs as single spaces. */
int tf_line_clean(dyn_sb_t* out, const char* s, size_t n);

#define TF_JUSTIFY 3

/* width is the total line width; indent applies to each paragraph's first line, hang to the rest. */
typedef struct {
    uint32_t width, indent, hang;
    uint8_t align, optimal, hard;
    tf_poll_t poll;
} tf_wrap_t;

/* Receives one line without a newline; nonzero (a TF_E_* code) stops the wrap. */
typedef int (*tf_line_fn)(void* ud, const char* line, size_t n);

/* Sanitizes s and emits its lines: greedy (core/unicode-width) or minimal-raggedness (optimal); hard splits long words.
   align is TF_LEFT..TF_JUSTIFY (never justified: a last line). TF_E_BIG past TF_OPT_WORDS or TF_OPT_WORK. */
int tf_wrap(const char* s, size_t n, const tf_wrap_t* o, tf_line_fn emit, void* ud);

/* A framed block; width 0 fits the content, else it is the total width. pad is the horizontal padding. */
typedef struct {
    const char* title;
    size_t tn;
    uint32_t width, pad;
    uint8_t border, align, a11y;
    tf_poll_t poll;
} tf_boxed_t;

/* border is TF_B_ASCII..TF_B_DOUBLE; a11y writes "title:" and the wrapped lines. TF_E_INVAL when width leaves no room. */
int tf_box(const char* s, size_t n, const tf_boxed_t* o, dyn_sb_t* out);

#define TF_G_UNICODE 0
#define TF_G_ROUNDED 1
#define TF_G_ASCII 2
#define TF_DEPTH_MAX 256
#define TF_OPT_WORDS ((size_t)1 << 22)
#define TF_OPT_WORK ((uint64_t)1 << 28)
#define TF_NODES_MAX ((size_t)1 << 20)

typedef struct {
    size_t off;
    uint32_t n;
    int32_t style;
    uint16_t depth;
} tf_node_t;

/* nodes are in preorder: the first has depth 0 and each next at most one deeper. */
typedef struct {
    const char* text;
    const tf_node_t* nodes;
    size_t n;
    const ansi_style_t* styles;
    ansi_profile_t profile;
    uint32_t width;
    uint8_t guide, wrap, a11y;
    dyn_sb_t* out;
    tf_poll_t poll;
} tf_tree_t;

/* Appends the tree to t->out; a11y writes numbered items indented two columns per level. */
int tf_tree(const tf_tree_t* t);

/* width 1..TF_WIDTH_MAX; links writes OSC 8 when styled; ascii avoids box drawing; a11y writes plain text only. */
typedef struct {
    uint32_t width;
    ansi_profile_t profile;
    uint8_t links, ascii, a11y;
    tf_poll_t poll;
} tf_md_t;

/* Appends the core/markdown dialect of s (at most MD_MAX_INPUT bytes) as terminal text: 0 or a TF_E_* code.
   Controls and sequences from the input or its entities are dropped; OSC 8 carries only ansi_link_open's schemes. */
int tf_markdown(const char* s, size_t n, const tf_md_t* o, dyn_sb_t* out);

#define TF_MODE_TEXT 0
#define TF_MODE_NATIVE 1
#define TF_MODE_A11Y 2

#define TF_INTERVAL_MS 5000u

/* Progress state; fill total (> 0), mode, interval (ms), cells and unicode, then tf_progress_init. */
typedef struct {
    double total, value;
    uint64_t t0, last_emit;
    uint32_t interval, cells;
    uint8_t mode, unicode, done, started, lost;
    int last_pct;
    dyn_sb_t label, last, scratch;
} tf_progress_t;

/* label is cleaned; now is a monotonic millisecond clock. */
int tf_progress_init(tf_progress_t* p, const char* label, size_t n, uint64_t now);
void tf_progress_free(tf_progress_t* p);

/* Appends what to write for value 0..total (nothing when unchanged or rate-limited); TF_E_INVAL once done. */
int tf_progress_update(tf_progress_t* p, double value, uint64_t now, dyn_sb_t* out);

/* Ends the bar (native: OSC 9;4 state 0; text: newline); idempotent. */
int tf_progress_done(tf_progress_t* p, uint64_t now, dyn_sb_t* out);

/* The last output was not delivered: the next update or done writes it again. */
void tf_progress_lost(tf_progress_t* p);

#define TF_SPIN_NEW 0
#define TF_SPIN_ON 1
#define TF_SPIN_OFF 2

typedef struct {
    uint64_t t0, last_emit;
    uint64_t prev_emit;
    uint32_t interval, frame;
    uint8_t mode, state, prev;
    dyn_sb_t text;
} tf_spin_t;

int tf_spin_init(tf_spin_t* s, const char* text, size_t n);
void tf_spin_free(tf_spin_t* s);

/* TF_E_INVAL unless the state allows it (start when new, tick and stop when running). */
int tf_spin_start(tf_spin_t* s, uint64_t now, dyn_sb_t* out);
int tf_spin_tick(tf_spin_t* s, uint64_t now, dyn_sb_t* out);

/* text may be NULL: the line is cleared, or nothing more is written in a11y mode. */
int tf_spin_stop(tf_spin_t* s, const char* text, size_t n, dyn_sb_t* out);

/* The last start, tick or stop output was not delivered: state and a11y rate limit go back to before that call. */
void tf_spin_lost(tf_spin_t* s);

typedef struct {
    uint64_t last_emit;
    uint32_t interval, width;
    uint8_t mode, done, written, lost;
    dyn_sb_t pending, last, scratch;
} tf_status_t;

void tf_status_free(tf_status_t* s);

/* Replaces the status line; unchanged text appends nothing. width truncates (0 = off). */
int tf_status_set(tf_status_t* s, const char* text, size_t n, uint64_t now, dyn_sb_t* out);

/* Writes the final line (text, else the last one) and ends it; idempotent. */
int tf_status_done(tf_status_t* s, const char* text, size_t n, dyn_sb_t* out);

/* The last output was not delivered: not done, and the next set or done writes the line again. */
void tf_status_lost(tf_status_t* s);

#endif
