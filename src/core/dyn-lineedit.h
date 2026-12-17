#ifndef DYN_LINEEDIT_H
#define DYN_LINEEDIT_H

#include <stddef.h>
#include <stdint.h>

#define LE_E_NOMEM (-1)
#define LE_E_ARG (-2)
#define LE_E_INTR (-3)
#define LE_E_HOOK (-4)

#define LE_EV_CHANGED 1u
#define LE_EV_ACCEPT 2u
#define LE_EV_CANCEL 4u
#define LE_EV_EOF 8u
#define LE_EV_BELL 16u
#define LE_EV_CLEAR 32u
#define LE_EV_UNBOUND 64u

#define LE_VI 1u
#define LE_MULTILINE 2u
#define LE_ENTER_NEWLINE 4u
#define LE_WORD_WRAP 8u
#define LE_PASSWORD 16u
#define LE_MENU 32u
#define LE_HIST_IGNORE_SPACE 64u

#define LE_DEDUPE_NONE 0u
#define LE_DEDUPE_CONSECUTIVE 1u
#define LE_DEDUPE_ALL 2u

#define LE_MAX_BYTES_LIMIT ((size_t)1 << 26)
#define LE_MAX_BYTES_DEFAULT ((size_t)1 << 20)
#define LE_HIST_LIMIT ((size_t)1 << 21)
#define LE_KEY_NAME_MAX 32
#define LE_CAND_MAX 4096
#define LE_CAND_BYTES_MAX ((size_t)1 << 20)
#define LE_POLL_BYTES ((size_t)1 << 20)

typedef struct le le_t;
typedef struct le_comp le_comp_t;

/* Hook for TAB: before and after are the text around the cursor (valid only during the call). Report the bytes before the cursor to replace
   with le_comp_replace and each candidate with le_comp_add; return nonzero to abort the key (le_key then returns LE_E_HOOK, state unchanged). */
typedef int (*le_complete_fn)(void* ud, const uint8_t* before, size_t nbefore, const uint8_t* after, size_t nafter, le_comp_t* c);

/* Case mapping hook: writes up to 3 code points of cp converted (mode 0 upper, 1 lower) to out and returns their count, 0 to keep cp. */
typedef size_t (*le_case_fn)(void* ud, uint32_t cp, int mode, uint32_t out[3]);

/* Zero fields select defaults: max_bytes 1 MiB (<= LE_MAX_BYTES_LIMIT), max_paste = max_bytes, undo_bytes 1 MiB, kill_max 60 entries, kill_bytes 1 MiB,
   hist_max 1000 entries, hist_bytes 16 MiB, tab_width 8, ambiguous 1. mask is the PASSWORD echo text ("" shows nothing); alloc is realloc-like (NULL: realloc/free; size 0 frees). */
typedef struct {
    uint32_t flags, dedupe, tab_width, ambiguous, kill_max;
    size_t max_bytes, max_paste, undo_bytes, kill_bytes, hist_max, hist_bytes;
    const char* mask;
    size_t mask_len;
    le_complete_fn complete;
    void* complete_ud;
    le_case_fn casefn;
    void* case_ud;
    int (*poll)(void* ud);
    void* poll_ud;
    void* (*alloc)(void* ptr, size_t size);
} le_cfg_t;

typedef struct {
    size_t boff, blen, doff, dlen, width;
} le_row_t;

/* Valid until the next call on the editor: display text of all rows (tabs expanded, PASSWORD masked) and the rows partitioning it. */
typedef struct {
    const uint8_t* text;
    size_t text_len;
    const le_row_t* rows;
    size_t nrows, cursor_row, cursor_col;
    size_t ncand, cand_index;
    int search, search_back, search_failing;
    const uint8_t* query;
    size_t query_len, vi_normal;
} le_view_t;

/* Creates an editor; cfg may be NULL. Returns NULL on allocation failure or an out-of-range limit. */
le_t* le_new(const le_cfg_t* cfg);

/* Wipes and frees the editor; e may be NULL. */
void le_free(le_t* e);

/* Empties the line, undo and search state (buffer bytes wiped); history and kill ring stay. */
void le_clear(le_t* e);

/* Applies one key name such as "C-a", "M-f", "left", "S-tab" or a single grapheme; returns LE_EV_* bits, LE_E_ARG for a malformed name or LE_E_NOMEM/INTR/HOOK. */
int le_key(le_t* e, const char* name, size_t n);

/* Inserts typed text at the cursor after sanitising (bad UTF-8 to U+FFFD, controls to a space, CR/CRLF to LF, LF to a space unless MULTILINE); cut at a cluster to fit the limits (BELL). */
int le_insert(le_t* e, const uint8_t* s, size_t n);

/* Like le_insert but one undo step and cut at max_paste. */
int le_paste(le_t* e, const uint8_t* s, size_t n);

/* Replaces the line with sanitised text (cut at max_bytes), cursor at the byte offset rounded up to a cluster; undo is reset. */
int le_set(le_t* e, const uint8_t* s, size_t n, size_t cursor);

/* Line text as two parts around the cursor; the pointers are valid until the next call. */
void le_parts(const le_t* e, const uint8_t** a, size_t* na, const uint8_t** b, size_t* nb);

/* Cursor byte offset (always a cluster boundary). */
size_t le_cursor(const le_t* e);

/* Nonzero while a call is running (including inside the completion hook), when every other call fails with LE_E_ARG. */
int le_busy(const le_t* e);

/* Zeroes n bytes in a way the compiler cannot drop. */
void le_wipe(void* p, size_t n);

/* Moves the cursor to the byte offset rounded up to a cluster boundary. */
int le_set_cursor(le_t* e, size_t pos);

/* Binds a key name to a command name of the emacs and vi insert maps; an empty command unbinds. LE_E_ARG for an unknown command or name. */
int le_bind(le_t* e, const char* key, size_t nkey, const char* cmd, size_t ncmd);

/* Appends a line to history under the dedupe and ignore rules: 0 added, 1 skipped, LE_E_ARG too long, LE_E_NOMEM; never in PASSWORD mode. */
int le_hist_add(le_t* e, const uint8_t* s, size_t n);

/* Number of entries and entry i (0 oldest); NULL when out of range. */
size_t le_hist_count(const le_t* e);
const uint8_t* le_hist_get(const le_t* e, size_t i, size_t* n);

/* Drops all history and ends any recall or search. */
void le_hist_clear(le_t* e);

/* Adds the line to history under the history rules (never in PASSWORD mode) and clears the editor; 0, or LE_E_NOMEM with the line kept. */
int le_accept(le_t* e);

/* Lays the line out in cols >= 1 columns (first row after prompt_w columns); fills the view and returns 0, LE_E_ARG, LE_E_NOMEM or LE_E_INTR. */
int le_render(le_t* e, size_t cols, size_t prompt_w, le_view_t* v);

/* Candidate i of the shown completion list; NULL when out of range. */
const uint8_t* le_cand(const le_t* e, size_t i, size_t* n);

/* Completion hook helpers: candidate bytes are sanitised, at most LE_CAND_MAX candidates; replace is the number of bytes before the cursor to overwrite. */
int le_comp_add(le_comp_t* c, const uint8_t* s, size_t n);
void le_comp_replace(le_comp_t* c, size_t nbytes);

/* Sanitises text as le_insert does into out (cap bytes); returns the length needed (>cap: out incomplete). */
size_t le_sanitize(const uint8_t* s, size_t n, int multiline, uint8_t* out, size_t cap);

/* Kill ring: entry count and entry i (0 oldest); NULL when out of range. */
size_t le_kill_count(const le_t* e);
const uint8_t* le_kill_get(const le_t* e, size_t i, size_t* n);

/* Number of undo and redo steps available. */
size_t le_undo_count(const le_t* e, size_t* redo);

#endif
