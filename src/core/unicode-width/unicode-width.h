#ifndef DYN_UNICODE_WIDTH_UNICODE_WIDTH_H
#define DYN_UNICODE_WIDTH_UNICODE_WIDTH_H

#include <stddef.h>
#include <stdint.h>

#define UW_UNICODE_VERSION "18.0.0"
#define UW_POLL_BYTES ((size_t)1 << 20)
#define UW_W_TAB 0xFFFFFFFEu
#define UW_W_NL 0xFFFFFFFFu

enum {
    UW_G_OTHER,
    UW_G_CR,
    UW_G_LF,
    UW_G_CONTROL,
    UW_G_EXTEND,
    UW_G_ZWJ,
    UW_G_RI,
    UW_G_PREPEND,
    UW_G_SPACING,
    UW_G_L,
    UW_G_V,
    UW_G_T,
    UW_G_LV,
    UW_G_LVT
};
enum { UW_INCB_NONE, UW_INCB_LINKER, UW_INCB_CONSONANT, UW_INCB_EXTEND };
enum { UW_WRAP_HARD = 1, UW_WRAP_TRIM = 2 };

#define UW_P_GCB(p) ((p)&15u)
#define UW_P_INCB(p) (((p) >> 4) & 3u)
#define UW_P_EXTPICT(p) (((p) >> 6) & 1u)
#define UW_P_WIDTH(p) (((p) >> 7) & 3u)
#define UW_P_EMOJI(p) (((p) >> 9) & 1u)
#define UW_P_EMOJI_PRES(p) (((p) >> 10) & 1u)
#define UW_P_EMOJI_MOD_BASE(p) (((p) >> 11) & 1u)
#define UW_P_EMOJI_MOD(p) (((p) >> 12) & 1u)

/* ambiguous: columns of East Asian Ambiguous (1 or 2); tab: tab stop, 0 = zero width; multiline: LF resets the column.
   poll: called every UW_POLL_BYTES bytes, nonzero aborts with -1. */
typedef struct {
    uint32_t ambiguous;
    uint32_t tab;
    int multiline;
    int (*poll)(void* ud);
    void* ud;
} uw_opts;

/* Receives the line s[off, off+len); nonzero aborts uw_wrap with -1. */
typedef int (*uw_emit_fn)(void* ud, size_t off, size_t len);

/* Defaults: ambiguous 1, tab 8, single line, no poll. */
uw_opts uw_opts_default(void);

/* Packed property word of cp (UW_P_*); surrogates and cp > 0x10FFFF read as U+FFFD. */
uint32_t uw_prop(uint32_t cp);

/* Decodes one code point of s[0..n), n >= 1, setting *len >= 1; an invalid maximal subpart is U+FFFD (WHATWG). */
uint32_t uw_decode(const uint8_t* s, size_t n, size_t* len);

/* Columns of one code point: 0, 1 or 2 (ambiguous 1 or 2). */
uint32_t uw_cp_width(uint32_t cp, uint32_t ambiguous);

/* End of the extended grapheme cluster (UAX #29) at pos < n and its columns, or UW_W_TAB / UW_W_NL for a tab or a line feed; returns pos when poll aborted inside a cluster. */
size_t uw_next(const uw_opts* o, const uint8_t* s, size_t n, size_t pos, uint32_t* width);

/* uw_next over n UTF-16 code units (positions in units); a lone surrogate reads as U+FFFD. */
size_t uw_next16(const uw_opts* o, const uint16_t* s, size_t n, size_t pos, uint32_t* width);

/* uw_next over Latin-1 bytes (one code point each, ambiguous 1 or 2): only CR LF is longer than one byte. */
size_t uw_next_latin1(const uint8_t* s, size_t n, size_t pos, uint32_t ambiguous, uint32_t* width);

/* uw_width over n UTF-16 code units; 0, or -1 when poll aborted. */
int uw_width16(const uw_opts* o, const uint16_t* s, size_t n, uint64_t* columns);

/* Columns of Latin-1 bytes; tabs, line breaks and other controls are zero columns. */
uint64_t uw_width_latin1(const uint8_t* s, size_t n, uint32_t ambiguous);

/* Total columns of s (widest line when multiline); 0, or -1 when poll aborted. */
int uw_width(const uw_opts* o, const uint8_t* s, size_t n, uint64_t* columns);

/* Number of grapheme clusters of s; 0, or -1 when poll aborted. */
int uw_count(const uw_opts* o, const uint8_t* s, size_t n, uint64_t* clusters);

/* Bytes [*b0, *b1) of the clusters lying wholly inside columns [c0, c1); 0, or -1 when poll aborted. */
int uw_slice(const uw_opts* o, const uint8_t* s, size_t n, uint64_t c0, uint64_t c1, size_t* b0, size_t* b1);

/* Greedy word wrap at cols >= 1 (UW_WRAP_* flags), one emit per line; 0, or -1 when poll or emit aborted. */
int uw_wrap(const uw_opts* o, const uint8_t* s, size_t n, uint64_t cols, unsigned flags, uw_emit_fn emit, void* ud);

#endif
