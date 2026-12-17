#ifndef DYN_TERMKEYS_H
#define DYN_TERMKEYS_H

#include <stddef.h>
#include <stdint.h>

#define TK_E_RANGE (-1)
#define TK_E_UNREP (-2)
#define TK_E_INVAL (-3)

#define TK_MOD_SHIFT 1u
#define TK_MOD_ALT 2u
#define TK_MOD_CTRL 4u
#define TK_MOD_SUPER 8u
#define TK_MOD_HYPER 16u
#define TK_MOD_META 32u
#define TK_MOD_CAPS 64u
#define TK_MOD_NUM 128u

#define TK_PARAMS_MAX 16
#define TK_TEXT_MAX 32
#define TK_RAW_MAX 64
#define TK_LIMIT_MIN 16u
#define TK_LIMIT_MAX (1u << 28)
#define TK_STR_DEFAULT (64u << 10)
#define TK_PASTE_DEFAULT (1u << 20)
#define TK_PASTE_RAW 1u

#define TK_KEY_BASE 0x110000u

#define TK_KEY_ESCAPE 27u
#define TK_KEY_ENTER 13u
#define TK_KEY_TAB 9u
#define TK_KEY_BACKSPACE 127u

#define TK_F_TRUNC 1u
#define TK_F_UNTERM 2u
#define TK_F_BAD 4u
#define TK_F_KITTY 8u

#define TK_EXPECT_CPR 1u

#define TK_KITTY_DISAMBIGUATE 1u
#define TK_KITTY_EVENTS 2u
#define TK_KITTY_ALTERNATES 4u
#define TK_KITTY_ALL_KEYS 8u
#define TK_KITTY_TEXT 16u

/* Functional keys without a Unicode code point: key = TK_KEY_BASE + index in this order (names in tk_key_name). */
enum {
    TK_K_INSERT = TK_KEY_BASE,
    TK_K_DELETE,
    TK_K_LEFT,
    TK_K_RIGHT,
    TK_K_UP,
    TK_K_DOWN,
    TK_K_PAGE_UP,
    TK_K_PAGE_DOWN,
    TK_K_HOME,
    TK_K_END,
    TK_K_F1,
    TK_K_F2,
    TK_K_F3,
    TK_K_F4,
    TK_K_F5,
    TK_K_F6,
    TK_K_F7,
    TK_K_F8,
    TK_K_F9,
    TK_K_F10,
    TK_K_F11,
    TK_K_F12,
    TK_K_F13,
    TK_K_F14,
    TK_K_F15,
    TK_K_F16,
    TK_K_F17,
    TK_K_F18,
    TK_K_F19,
    TK_K_F20,
    TK_K_F21,
    TK_K_F22,
    TK_K_F23,
    TK_K_F24,
    TK_K_F25,
    TK_K_F26,
    TK_K_F27,
    TK_K_F28,
    TK_K_F29,
    TK_K_F30,
    TK_K_F31,
    TK_K_F32,
    TK_K_F33,
    TK_K_F34,
    TK_K_F35,
    TK_K_CAPS_LOCK,
    TK_K_SCROLL_LOCK,
    TK_K_NUM_LOCK,
    TK_K_PRINT_SCREEN,
    TK_K_PAUSE,
    TK_K_MENU,
    TK_K_KP_0,
    TK_K_KP_1,
    TK_K_KP_2,
    TK_K_KP_3,
    TK_K_KP_4,
    TK_K_KP_5,
    TK_K_KP_6,
    TK_K_KP_7,
    TK_K_KP_8,
    TK_K_KP_9,
    TK_K_KP_DECIMAL,
    TK_K_KP_DIVIDE,
    TK_K_KP_MULTIPLY,
    TK_K_KP_SUBTRACT,
    TK_K_KP_ADD,
    TK_K_KP_ENTER,
    TK_K_KP_EQUAL,
    TK_K_KP_SEPARATOR,
    TK_K_KP_LEFT,
    TK_K_KP_RIGHT,
    TK_K_KP_UP,
    TK_K_KP_DOWN,
    TK_K_KP_PAGE_UP,
    TK_K_KP_PAGE_DOWN,
    TK_K_KP_HOME,
    TK_K_KP_END,
    TK_K_KP_INSERT,
    TK_K_KP_DELETE,
    TK_K_KP_BEGIN,
    TK_K_MEDIA_PLAY,
    TK_K_MEDIA_PAUSE,
    TK_K_MEDIA_PLAY_PAUSE,
    TK_K_MEDIA_REVERSE,
    TK_K_MEDIA_STOP,
    TK_K_MEDIA_FAST_FORWARD,
    TK_K_MEDIA_REWIND,
    TK_K_MEDIA_TRACK_NEXT,
    TK_K_MEDIA_TRACK_PREVIOUS,
    TK_K_MEDIA_RECORD,
    TK_K_LOWER_VOLUME,
    TK_K_RAISE_VOLUME,
    TK_K_MUTE_VOLUME,
    TK_K_LEFT_SHIFT,
    TK_K_LEFT_CONTROL,
    TK_K_LEFT_ALT,
    TK_K_LEFT_SUPER,
    TK_K_LEFT_HYPER,
    TK_K_LEFT_META,
    TK_K_RIGHT_SHIFT,
    TK_K_RIGHT_CONTROL,
    TK_K_RIGHT_ALT,
    TK_K_RIGHT_SUPER,
    TK_K_RIGHT_HYPER,
    TK_K_RIGHT_META,
    TK_K_ISO_LEVEL3_SHIFT,
    TK_K_ISO_LEVEL5_SHIFT,
    TK_K_COUNT_END
};

#define TK_KEY_COUNT (TK_K_COUNT_END - TK_KEY_BASE)

typedef enum { TK_KEY = 1, TK_MOUSE, TK_PASTE, TK_FOCUS, TK_RESIZE, TK_REPLY, TK_CLIP, TK_UNKNOWN, TK_OVERFLOW } tk_kind_t;

enum { TK_PRESS = 1, TK_REPEAT = 2, TK_RELEASE = 3 };

enum { TK_MOUSE_PRESS = 1, TK_MOUSE_RELEASE, TK_MOUSE_MOVE, TK_MOUSE_DRAG, TK_MOUSE_WHEEL };

enum { TK_FOCUS_OUT = 0, TK_FOCUS_IN = 1 };

enum {
    TK_R_DA1 = 1,
    TK_R_DA2,
    TK_R_DECRPM,
    TK_R_KITTY_FLAGS,
    TK_R_CPR,
    TK_R_DECXCPR,
    TK_R_TEXT_SIZE,
    TK_R_PIXEL_SIZE,
    TK_R_COLOR_SCHEME,
    TK_R_COLOR,
    TK_R_XTGETTCAP,
    TK_R_XTVERSION
};

enum { TK_CLIP_READ = 1, TK_CLIP_WRITE, TK_CLIP_WDATA, TK_CLIP_WALIAS, TK_CLIP_OTHER };

enum { TK_CLIP_ST_NONE = 0, TK_CLIP_ST_OK, TK_CLIP_ST_DATA, TK_CLIP_ST_DONE, TK_CLIP_ST_ENOSYS, TK_CLIP_ST_EPERM, TK_CLIP_ST_EBUSY, TK_CLIP_ST_EIO, TK_CLIP_ST_EINVAL, TK_CLIP_ST_EFBIG, TK_CLIP_ST_OTHER };

/* kind selects the fields in use (see dyna:term keys d.ts); mouse a,b are 0-based column,row; resize a..d = rows, cols, xpix, ypix. */
typedef struct {
    uint8_t kind, action, what, button;
    uint16_t mods;
    uint8_t flags;
    uint8_t np;
    uint32_t key, shifted, base;
    int32_t a, b, c, d;
    int32_t p[TK_PARAMS_MAX];
    const uint8_t* data;
    size_t len;
    const uint8_t* aux;
    size_t auxlen;
    const uint8_t* aux2;
    size_t aux2len;
    size_t dropped;
} tk_event_t;

/* Event sink called synchronously from tk_feed/tk_flush/tk_finish; data and aux live only during the callback. */
typedef void (*tk_cb_t)(void* ud, const tk_event_t* ev);

/* Zero limits select the defaults; flags is TK_PASTE_RAW (keep paste bytes unsanitised) or 0; alloc is realloc-like (NULL: realloc/free). */
typedef struct {
    uint32_t max_str, max_paste, flags;
    void* (*alloc)(void* ptr, size_t size);
} tk_cfg_t;

typedef struct tk tk_t;

/* Creates a decoder; cfg may be NULL. Returns NULL on allocation failure or a limit outside TK_LIMIT_MIN..TK_LIMIT_MAX. */
tk_t* tk_new(const tk_cfg_t* cfg);

/* Frees the decoder and its buffers; t may be NULL. */
void tk_free(tk_t* t);

/* Drops all partial state (sequence, UTF-8, paste) without events. */
void tk_reset(tk_t* t);

/* Decodes n bytes in order; returns 0, or -1 if a buffer could not grow (that string or paste is truncated). */
int tk_feed(tk_t* t, const uint8_t* s, size_t n, tk_cb_t cb, void* ud);

/* Input went idle: a pending ESC is the Escape key, ESC O and ESC [ are Alt+O and Alt+[, an Alt prefix applies; other partial state waits. */
void tk_flush(tk_t* t, tk_cb_t cb, void* ud);

/* Nonzero while tk_flush would emit a key (a lone ESC, ESC O or ESC [ waiting for the next byte). */
int tk_pending(const tk_t* t);

/* Ends the stream: tk_flush, a dangling UTF-8 prefix is U+FFFD, an open paste is delivered with TK_F_UNTERM, partial sequences are dropped. */
void tk_finish(tk_t* t, tk_cb_t cb, void* ud);

/* Mask of TK_EXPECT_*: CSI r;c R is a cursor report only while TK_EXPECT_CPR is set, else F3 with modifiers. */
void tk_expect(tk_t* t, unsigned mask);

/* Name of a key code ("a", "enter", "up", "kp_enter"): text keys give their UTF-8, unknown codes NULL; buf holds 8 bytes. */
const char* tk_key_name(uint32_t key, char* buf);

/* Key code of a name from tk_key_name (single code point or functional name), 0 if unknown. */
uint32_t tk_key_from_name(const char* name, size_t n);

/* Encoder settings: kitty is a mask of TK_KITTY_* (0 = legacy), mok 0..2 modifyOtherKeys, app_cursor/app_keypad the DECCKM/DECKPAM modes. */
typedef struct {
    unsigned kitty, mok;
    int app_cursor, app_keypad;
} tk_enc_t;

/* Encoders return the exact byte count (size query when out is NULL or cap is short) or TK_E_*; TK_E_UNREP: this terminal mode cannot express the event. */
ptrdiff_t tk_encode_key(uint8_t* out, size_t cap, const tk_event_t* ev, const tk_enc_t* enc);

/* SGR 1006 mouse report (CSI < b;x;y M or m) for a MOUSE event; a, b are 0-based and below 65535. */
ptrdiff_t tk_encode_mouse(uint8_t* out, size_t cap, const tk_event_t* ev);

/* CSI I or CSI O; in-band resize CSI 48;rows;cols;ypix;xpix t. */
ptrdiff_t tk_encode_focus(uint8_t* out, size_t cap, int in);
ptrdiff_t tk_encode_resize(uint8_t* out, size_t cap, int rows, int cols, int xpix, int ypix);

/* CSI 200 ~ data CSI 201 ~; ESC, other C0 bytes except HT LF CR, and DEL in data become spaces so the paste cannot end itself. */
ptrdiff_t tk_encode_paste(uint8_t* out, size_t cap, const uint8_t* data, size_t n);

#endif
