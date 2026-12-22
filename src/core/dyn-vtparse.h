#ifndef DYN_VTPARSE_H
#define DYN_VTPARSE_H

#include <stddef.h>
#include <stdint.h>

#define VTP_PARAMS_MAX 32
#define VTP_INTER_MAX 4
#define VTP_PARAM_SAT 0x7fffffff
#define VTP_LIMIT_MIN 16u
#define VTP_LIMIT_MAX (1u << 28)
#define VTP_OSC_DEFAULT (1u << 20)
#define VTP_APC_DEFAULT (1u << 20)
#define VTP_DCS_DEFAULT (4u << 20)
#define VTP_C1 1u

/* TEXT is valid non-empty UTF-8; adjacent TEXT events are one run split only by chunking. OVERFLOW is emitted once when
   a sequence exceeds a limit; the rest of that sequence is dropped without an event. */
typedef enum {
    VTP_TEXT = 1,
    VTP_EXEC,
    VTP_ESC,
    VTP_CSI,
    VTP_OSC,
    VTP_DCS_START,
    VTP_DCS_DATA,
    VTP_DCS_END,
    VTP_APC,
    VTP_PM,
    VTP_SOS,
    VTP_OVERFLOW
} vtp_kind_t;

enum { VTP_TERM_BEL = 1, VTP_TERM_ST = 2, VTP_TERM_C1 = 3, VTP_TERM_ABORT = 4, VTP_TERM_LIMIT = 5 };

/* final is the EXEC code or the ESC/CSI/DCS_START final byte; params[i] is -1 when omitted, colon bit i marks ':'.
   data/len live only during the callback; DCS_DATA never splits a UTF-8 character; what is the overflowed kind. */
typedef struct {
    vtp_kind_t kind;
    uint8_t final, priv, ninter, nparams, term, what;
    uint8_t inter[VTP_INTER_MAX];
    uint32_t colon;
    int32_t params[VTP_PARAMS_MAX];
    const uint8_t* data;
    size_t len;
} vtp_event_t;

/* Event sink called synchronously from vtp_feed/vtp_finish; it must not call back into the same parser. */
typedef void (*vtp_cb_t)(void* ud, const vtp_event_t* ev);

/* A zero limit selects its default; flags is VTP_C1 or 0; alloc is realloc-like (NULL: realloc/free; size 0 frees). */
typedef struct {
    uint32_t max_osc, max_apc, max_dcs, flags;
    void* (*alloc)(void* ptr, size_t size);
} vtp_cfg_t;

typedef struct vtp vtp_t;

/* Creates a parser; cfg may be NULL. Returns NULL on allocation failure or a limit outside VTP_LIMIT_MIN..VTP_LIMIT_MAX. */
vtp_t* vtp_new(const vtp_cfg_t* cfg);

/* Frees the parser and its buffers; p may be NULL. */
void vtp_free(vtp_t* p);

/* Drops any partial sequence and incomplete UTF-8 and returns to the ground state without emitting events. */
void vtp_reset(vtp_t* p);

/* Parses n bytes, calling cb per event in order; returns 0, or -1 if a string buffer could not grow (that string is OVERFLOW). */
int vtp_feed(vtp_t* p, const uint8_t* s, size_t n, vtp_cb_t cb, void* ud);

/* Ends the stream: a dangling UTF-8 prefix is one U+FFFD TEXT event, an unfinished sequence is dropped, back to ground. */
void vtp_finish(vtp_t* p, vtp_cb_t cb, void* ud);

/* Splits an OSC payload "N;rest": returns N (-1 if absent or above 2^31-1) and the offset of rest (after the ';', else len). */
int32_t vtp_osc_split(const uint8_t* data, size_t len, size_t* rest);

#endif
