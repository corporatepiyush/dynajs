#ifndef DYN_ANSI_H
#define DYN_ANSI_H

#include <stddef.h>
#include <stdint.h>

/* Encoders return their exact byte count (a size query when out is NULL or cap is short) or one of these negative codes.
   They never write past cap or add a NUL; the buffer holds the sequence only when the result is <= cap. */
#define ANSI_E_RANGE (-1)
#define ANSI_E_INVAL (-2)
#define ANSI_E_SCHEME (-3)
#define ANSI_E_BIG (-4)

#define ANSI_COORD_MAX 65535
#define ANSI_URI_MAX 2083
#define ANSI_ID_MAX 250
#define ANSI_TEXT_MAX 4096
#define ANSI_CLIP_MAX (8u << 20)
#define ANSI_IN_MAX (SIZE_MAX / 8)

#define ANSI_DEPTH_NONE 0
#define ANSI_DEPTH_16 4
#define ANSI_DEPTH_256 8
#define ANSI_DEPTH_TRUE 24

#define ANSI_CAP_UL_STYLES 1u
#define ANSI_CAP_UL_COLOR 2u
#define ANSI_CAP_OVERLINE 4u
#define ANSI_CAP_COLON 8u
#define ANSI_CAP_MODERN 7u

#define ANSI_BOLD 0x01u
#define ANSI_DIM 0x02u
#define ANSI_ITALIC 0x04u
#define ANSI_BLINK 0x08u
#define ANSI_INVERSE 0x10u
#define ANSI_HIDDEN 0x20u
#define ANSI_STRIKE 0x40u
#define ANSI_OVERLINE 0x80u
#define ANSI_UL_SHIFT 8
#define ANSI_UL_MASK 0x700u
#define ANSI_UL_NONE 0u
#define ANSI_UL_SINGLE 1u
#define ANSI_UL_DOUBLE 2u
#define ANSI_UL_CURLY 3u
#define ANSI_UL_DOTTED 4u
#define ANSI_UL_DASHED 5u

#define ANSI_UP 'A'
#define ANSI_DOWN 'B'
#define ANSI_FORWARD 'C'
#define ANSI_BACK 'D'

#define ANSI_MODE_WRAP 7
#define ANSI_MODE_CURSOR 25
#define ANSI_MODE_MOUSE_X10 1000
#define ANSI_MODE_MOUSE_DRAG 1002
#define ANSI_MODE_MOUSE_ANY 1003
#define ANSI_MODE_FOCUS 1004
#define ANSI_MODE_MOUSE_SGR 1006
#define ANSI_MODE_ALT_SCREEN 1049
#define ANSI_MODE_PASTE 2004
#define ANSI_MODE_SYNC 2026
#define ANSI_MODE_GRAPHEMES 2027
#define ANSI_MODE_COLOR_SCHEME 2031
#define ANSI_MODE_RESIZE 2048

#define ANSI_SAN_KEEP_NL 1u
#define ANSI_SAN_KEEP_TAB 2u
#define ANSI_SAN_VISIBLE 4u
#define ANSI_SAN_STRIP_SEQ 8u

#define ANSI_MARK_PROMPT 'A'
#define ANSI_MARK_INPUT 'B'
#define ANSI_MARK_OUTPUT 'C'
#define ANSI_MARK_DONE 'D'

/* Colour: kind 0 default, 1 indexed (a = 0..255), 2 RGB (a, b, c = r, g, b). */
typedef struct {
    uint8_t kind, a, b, c;
} ansi_color_t;

/* Terminal capability profile: depth is an ANSI_DEPTH_* value, caps a mask of ANSI_CAP_*. */
typedef struct {
    int depth;
    unsigned caps;
} ansi_profile_t;

/* Text style: attrs is a mask of ANSI_* attribute bits plus the underline style in bits ANSI_UL_SHIFT..ANSI_UL_SHIFT+2. */
typedef struct {
    ansi_color_t fg, bg, ul;
    unsigned attrs;
} ansi_style_t;

/* Nearest colour at depth: RGB to the 256 cube/greys or the xterm 16; ANSI_DEPTH_NONE gives the default colour. */
ansi_color_t ansi_color_down(ansi_color_t c, int depth);

/* ANSI_DEPTH_* from env values (NULL or "" = unset): FORCE_COLOR first (0/false none, 2 256, 3 truecolor, else 16),
   then NO_COLOR, !tty, TERM=dumb (none), COLORTERM truecolor/24bit, TERM *256color*, else 16. */
int ansi_depth_detect(const char* force, const char* no_color, const char* colorterm, const char* term, int tty);

/* ESC[0;...m setting exactly st, colours downsampled to pr.depth, underline styles/colour/overline gated by pr.caps. */
ptrdiff_t ansi_sgr(char* out, size_t cap, const ansi_style_t* st, ansi_profile_t pr);

/* ESC [ 0 m. */
ptrdiff_t ansi_sgr_reset(char* out, size_t cap);

/* CUP: 1-based row and column, each 1..ANSI_COORD_MAX. */
ptrdiff_t ansi_cursor_to(char* out, size_t cap, int row, int col);

/* CUU/CUD/CUF/CUB: dir is ANSI_UP/DOWN/FORWARD/BACK, n 0..ANSI_COORD_MAX; n = 0 emits nothing. */
ptrdiff_t ansi_cursor_move(char* out, size_t cap, int dir, int n);

/* CHA: 1-based column 1..ANSI_COORD_MAX. */
ptrdiff_t ansi_cursor_col(char* out, size_t cap, int col);

/* DECSC (ESC 7) and DECRC (ESC 8). */
ptrdiff_t ansi_cursor_save(char* out, size_t cap);
ptrdiff_t ansi_cursor_restore(char* out, size_t cap);

/* DECSCUSR: shape 0..6 (0 default, 1/2 block, 3/4 underline, 5/6 bar; odd blinks). */
ptrdiff_t ansi_cursor_shape(char* out, size_t cap, int shape);

/* ED: mode 0 below, 1 above, 2 screen, 3 screen and scrollback. */
ptrdiff_t ansi_erase_display(char* out, size_t cap, int mode);

/* EL: mode 0 to end, 1 to start, 2 whole line. */
ptrdiff_t ansi_erase_line(char* out, size_t cap, int mode);

/* ECH: erases n characters, n 1..ANSI_COORD_MAX. */
ptrdiff_t ansi_erase_chars(char* out, size_t cap, int n);

/* SU for n > 0, SD for n < 0, nothing for 0; |n| <= ANSI_COORD_MAX. */
ptrdiff_t ansi_scroll(char* out, size_t cap, int n);

/* DECSTBM: 1 <= top < bottom <= ANSI_COORD_MAX, or top = bottom = 0 to reset the region. */
ptrdiff_t ansi_scroll_region(char* out, size_t cap, int top, int bottom);

/* DECSET/DECRST (priv != 0) or SM/RM for mode 1..9999; ANSI_MODE_* name the common ones. */
ptrdiff_t ansi_mode(char* out, size_t cap, int mode, int on, int priv);

/* DECSTR soft terminal reset: ESC [ ! p. */
ptrdiff_t ansi_soft_reset(char* out, size_t cap);

/* OSC 8 open: uri 1..ANSI_URI_MAX bytes of 0x21..0x7e, scheme in the NULL-ended lowercase list (NULL = http https mailto ftp
   ftps sftp ssh file tel); id empty or [A-Za-z0-9._-] up to ANSI_ID_MAX; a refused scheme is ANSI_E_SCHEME. */
ptrdiff_t ansi_link_open(char* out, size_t cap, const char* uri, size_t n, const char* id, size_t idn, const char* const* schemes);

/* OSC 8 close. */
ptrdiff_t ansi_link_close(char* out, size_t cap);

/* OSC 9: body 1..ANSI_TEXT_MAX bytes of UTF-8 without controls, not "<digits>" or "<digits>;..." (ConEmu commands). */
ptrdiff_t ansi_notify9(char* out, size_t cap, const char* body, size_t n);

/* OSC 777 notify: title 1..ANSI_TEXT_MAX without ';', body 0..ANSI_TEXT_MAX, both UTF-8 without controls. */
ptrdiff_t ansi_notify777(char* out, size_t cap, const char* title, size_t tn, const char* body, size_t bn);

/* OSC 9;4: state 0 hide, 1 normal, 2 error, 3 indeterminate, 4 warning; pct 0..100 (sent as 0 for states 0 and 3). */
ptrdiff_t ansi_progress(char* out, size_t cap, int state, int pct);

/* OSC 133: exit_code 0..255 for ANSI_MARK_DONE else -1; opts up to 256 bytes of [A-Za-z0-9_.=;-]. */
ptrdiff_t ansi_mark(char* out, size_t cap, int kind, int exit_code, const char* opts, size_t on);

/* OSC 7 file://host/path: absolute path, bytes outside [A-Za-z0-9._~/-] percent-encoded; host empty or [A-Za-z0-9._:[]-]. */
ptrdiff_t ansi_cwd(char* out, size_t cap, const char* host, size_t hn, const char* path, size_t pn);

/* OSC 52 write (never a query): sel 1..8 of c p q s 0-7 (empty = c); data up to ANSI_CLIP_MAX bytes as base64. */
ptrdiff_t ansi_clip_write(char* out, size_t cap, const char* sel, size_t sn, const uint8_t* data, size_t n);

/* Output (<= 3n bytes): UTF-8 without C0 (bar kept \n \t), DEL, C1, ESC or UAX 9 Bidi_Control; bad bytes give U+FFFD.
   VISIBLE: U+2400 pictures, U+FFFD for C1/bidi. STRIP_SEQ drops whole escape sequences (unterminated: the rest). */
ptrdiff_t ansi_sanitize(char* out, size_t cap, const uint8_t* in, size_t n, unsigned flags);

#endif
