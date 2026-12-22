#ifndef TERMKEYS_INT_H
#define TERMKEYS_INT_H

#include "../dyn-termkeys.h"

#include <string.h>

#define TK_NPARAMS 32
#define TK_PARAM_SAT 0x7fffffff
#define TK_FFFD 0xfffdu

enum { TS_GROUND, TS_ESC, TS_SS3, TS_CSI, TS_X10, TS_LINUX, TS_STR, TS_STR_ESC, TS_PASTE };

enum { TSK_OSC = 1, TSK_DCS, TSK_APC, TSK_PM, TSK_SOS };

typedef struct {
    uint32_t cp;
    uint8_t need, lo, hi;
} tk_u8_t;

struct tk {
    void* (*alloc)(void* ptr, size_t size);
    tk_cb_t cb;
    void* ud;
    uint32_t max_str, max_paste, flags;
    uint8_t state, strkind, alt, expect, drop, bad, priv, ninter, any, xn, pm, nomem, ptrunc;
    uint8_t inter[2], xb[3];
    uint8_t nparams;
    int32_t cur;
    uint32_t colon;
    int32_t params[TK_NPARAMS];
    uint8_t raw[TK_RAW_MAX];
    size_t rawn;
    tk_u8_t u, pu;
    uint8_t* sbuf;
    size_t slen, scap;
    uint8_t* pbuf;
    size_t plen, pcap, pdrop;
    tk_event_t ev;
    uint8_t text[TK_TEXT_MAX];
    uint8_t mime[256], pw[256], tcap[272];
};

typedef struct {
    const char* name;
    uint16_t pua;
    uint8_t lk, lv;
} tk_kdef_t;

enum { LK_NONE = 0, LK_TILDE, LK_LETTER, LK_SS3, LK_F3 };

extern const tk_kdef_t tk_kdefs[TK_KEY_COUNT];

int tk_u8_step(tk_u8_t* s, uint8_t c, uint32_t out[2]);
size_t tk_u8_put(uint8_t* o, uint32_t cp);
int tk_valid_scalar(uint32_t cp);
uint32_t tk_key_from_pua(uint32_t code);
uint32_t tk_key_from_tilde(int n);
uint32_t tk_key_from_letter(uint8_t f);
uint32_t tk_key_from_ss3(uint8_t f);
void tk_emit(tk_t* t);
void tk_paste_begin(tk_t* t);
void tk_ev_init(tk_t* t, int kind);
void tk_emit_key(tk_t* t, uint32_t key, unsigned mods, int action);
void tk_emit_unknown(tk_t* t, uint8_t intro, const uint8_t* d, size_t n, unsigned flags);
void tk_csi_dispatch(tk_t* t, uint8_t fin);
void tk_ss3_dispatch(tk_t* t, uint8_t c);
void tk_x10_dispatch(tk_t* t);
void tk_str_dispatch(tk_t* t);
void tk_mouse_decode(tk_t* t, int b, int x, int y, int release_final);

#endif
