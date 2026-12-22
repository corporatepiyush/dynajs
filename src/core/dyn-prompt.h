#ifndef DYN_PROMPT_H
#define DYN_PROMPT_H

#include <stddef.h>
#include <stdint.h>

#define PR_E_NOMEM (-1)
#define PR_E_ARG (-2)
#define PR_E_INTR (-3)
#define PR_E_BIG (-4)
#define PR_E_EMPTY (-5)
#define PR_E_MIN (-6)
#define PR_E_MAX (-7)
#define PR_E_SYNTAX (-8)

#define PR_FZ_QMAX 256
#define PR_FZ_SMAX 1024
#define PR_FZ_BASE 16
#define PR_FZ_CONSEC 8
#define PR_LIST_MAX_ITEMS ((size_t)1 << 22)
#define PR_LIST_MAX_BYTES ((size_t)1 << 28)
#define PR_LIST_MAX_LABEL ((size_t)1 << 16)
#define PR_QUERY_MAX 1024
#define PR_POLL_ITEMS 1024
#define PR_CHOICES_MAX 4096
#define PR_NUMBER_MAX 64

#define PR_EV_CHANGED 1u
#define PR_EV_BELL 2u

#define PR_L_MULTI 1u
#define PR_L_WRAP 2u

#define PR_R_HIGHLIGHT 1u
#define PR_R_COLOR 2u

enum { PR_C_UP, PR_C_DOWN, PR_C_PAGE_UP, PR_C_PAGE_DOWN, PR_C_HOME, PR_C_END, PR_C_TOGGLE, PR_C_ALL, PR_C_NONE, PR_C_COUNT };

#define PR_N_INTEGER 1u

/* alloc is realloc-like (size 0 frees; NULL means realloc/free); poll is called about every PR_POLL_ITEMS items and a nonzero result aborts with PR_E_INTR. */
typedef struct {
    void* (*alloc)(void* ptr, size_t size);
    int (*poll)(void* ud);
    void* ud;
} pr_cfg_t;

typedef struct pr_fz pr_fz_t;

/* Compiles a fuzzy query (UTF-8, at most PR_FZ_QMAX code points; smart case: any uppercase letter makes it case-sensitive); 0, PR_E_NOMEM or PR_E_BIG. */
int pr_fz_new(pr_fz_t** out, const pr_cfg_t* cfg, const uint8_t* q, size_t n);

/* Frees the query; fz may be NULL. */
void pr_fz_free(pr_fz_t* fz);

/* Fuzzy-scores s against the query over its first PR_FZ_SMAX code points: 1 and the best score, 0 for no match, PR_E_NOMEM; ncp (may be NULL) is the code point count of s. */
int pr_fz_score(pr_fz_t* fz, const uint8_t* s, size_t n, int32_t* score, uint32_t* ncp);

/* Like pr_fz_score and also the matched code point indexes of the best alignment (one per query code point, cap >= that count); ties pick adjacency, then the later gap start. */
int pr_fz_match(pr_fz_t* fz, const uint8_t* s, size_t n, int32_t* score, uint32_t* pos, size_t cap, size_t* npos);

/* Sort key of a match (ascending order: better score first, then fewer code points); equal keys keep item order. */
uint32_t pr_fz_key(int32_t score, uint32_t ncp);

/* Number of code points in the query. */
size_t pr_fz_len(const pr_fz_t* fz);

/* Zero fields select defaults: no flags, min_sel 0, max_sel unlimited, ambiguous 1. */
typedef struct {
    uint32_t flags, min_sel, max_sel, ambiguous;
    pr_cfg_t env;
} pr_list_cfg_t;

typedef struct {
    const uint8_t* text;
    size_t len, nlines, first, total, nsel;
    long cursor_line;
} pr_list_view_t;

typedef struct pr_list pr_list_t;

/* Creates an empty list; NULL on allocation failure. */
pr_list_t* pr_list_new(const pr_list_cfg_t* cfg);

/* Frees the list; l may be NULL. */
void pr_list_free(pr_list_t* l);

/* Appends an item (label at most PR_LIST_MAX_LABEL bytes; controls and bad UTF-8 become a space or U+FFFD).
   PR_E_NOMEM or PR_E_BIG (item or byte limit) leaves the list unchanged. */
int pr_list_add(pr_list_t* l, const uint8_t* label, size_t nl, const uint8_t* hint, size_t nh, int disabled);

/* Pre-sizes storage for items and label bytes so adding does not regrow (best effort, no pages touched); 0, PR_E_BIG or PR_E_NOMEM, the list stays valid. */
int pr_list_reserve(pr_list_t* l, size_t items, size_t bytes);

/* Number of items. */
size_t pr_list_count(const pr_list_t* l);

/* Filters by a fuzzy query (empty: all in order; else by score, shorter, index), cursor on the first enabled match.
   Returns the match count, or PR_E_BIG, PR_E_NOMEM, PR_E_INTR with the list unchanged. */
long pr_list_set_query(pr_list_t* l, const uint8_t* q, size_t n);

/* Items in the current view. */
size_t pr_list_matches(const pr_list_t* l);

/* Applies PR_C_* to the cursor or selection; returns PR_EV_* bits (BELL when it did nothing, e.g. at an edge without wrap or past max_sel). */
unsigned pr_list_cmd(pr_list_t* l, int cmd);

/* Marks item idx selected or not (multi only, enabled items, at most max_sel); 0, PR_E_ARG or PR_E_MAX. */
int pr_list_select(pr_list_t* l, size_t idx, int on);

/* Puts the cursor on item idx when it is enabled and in the view; 0 or PR_E_ARG. */
int pr_list_goto(pr_list_t* l, size_t idx);

/* Original index under the cursor, or -1 when the view has no enabled item. */
long pr_list_current(const pr_list_t* l);

/* Selected count (hidden items included). */
size_t pr_list_nsel(const pr_list_t* l);

/* 0 when the list can be accepted, else PR_E_EMPTY (single: nothing under the cursor) or PR_E_MIN (multi: fewer than min_sel selected). */
int pr_list_accept(const pr_list_t* l);

/* Writes the result indexes (single: the cursor item; multi: selected items ascending) and returns their count, which may exceed cap. */
size_t pr_list_result(const pr_list_t* l, uint32_t* out, size_t cap);

/* Draws up to rows lines ('\n' apart, cursor in view, labels cut to cols columns with an ellipsis); valid until the next call.
   0, PR_E_ARG or PR_E_NOMEM. */
int pr_list_render(pr_list_t* l, size_t cols, size_t rows, unsigned flags, pr_list_view_t* v);

/* Label and hint of item idx as stored; NULL when out of range. */
const uint8_t* pr_list_item(const pr_list_t* l, size_t idx, size_t* nl, const uint8_t** hint, size_t* nh);

/* "y"/"yes" gives 1, "n"/"no" 0 (case-insensitive, surrounding blanks ignored), a blank line 2, anything else -1. */
int pr_parse_yesno(const uint8_t* s, size_t n);

/* Parses "3", "1,3", "2 4", "5-7" (1-based, count items) into ascending distinct zero-based indexes, at most cap; single: one number.
   Returns the count, PR_E_SYNTAX, PR_E_ARG (outside 1..count) or PR_E_BIG (more than cap). */
long pr_parse_choices(const uint8_t* s, size_t n, size_t count, int single, uint32_t* out, size_t cap);

/* Strict decimal (blanks around, sign, digits, fraction, exponent), finite, at most PR_NUMBER_MAX bytes.
   PR_N_INTEGER refuses fraction, exponent and values beyond 2^53. 0 or PR_E_SYNTAX. */
int pr_parse_number(const uint8_t* s, size_t n, unsigned flags, double* out);

/* Accessibility mode: override 1 or 0 wins (source 1), else DYNA_A11Y (0, false, off, no: off; else on; source 2),
   else TERM=dumb (source 3), else off (source 0). */
int pr_a11y_resolve(int override_, const char* env_a11y, const char* env_term, int* source);

/* Color wanted: no when NO_COLOR is set and non-empty or TERM is "dumb". */
int pr_color_resolve(const char* env_no_color, const char* env_term);

/* Simple case fold of one code point (ASCII, Latin-1, Greek and Cyrillic capitals). */
uint32_t pr_fold(uint32_t cp);

#endif
