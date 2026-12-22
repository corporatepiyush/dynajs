#ifndef PTY_INTERNAL_H
#define PTY_INTERNAL_H

#include "dyna-nat.h"
#include "core/dyn-pty.h"
#include "core/dyn-errstr.h"
#include "core/dyn-childreg.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_PTY)

#include "dyna-aio.h"
#include "dyna-evloop.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>
#include <unistd.h>

struct dyn_aio* dyn_net_reactor_acquire(JSContext* ctx);
void dyn_net_reactor_release_rt(JSRuntime* rt);
int dyn_net_on_drain(void (*fn)(void*), void* udata);
void dyn_net_off_drain(void* udata);

#define PTY_DEFAULT_GRACE_MS 2000
#define PTY_MAX_GRACE_MS 60000
#define PTY_CHUNK 65536

// Queued write promise holding one jspty ref; flush, error and sweep paths free it and then call pty_release
typedef struct pty_wr {
    struct pty_wr* next;
    uint64_t target;
    JSValue resolve, reject;
} pty_wr_t;

// Owned by the Pty JS object and pending work through refs; pty_release at 0 tears down and frees: touch nothing after
typedef struct jspty {
    // refs: Pty object (finalizer) + pending spawn, read, wait + 1 per queued write + 1 per running callback
    int refs;
    // dead: written right before free in pty_release; every reader holds a ref and sees 0, so it never guards anything
    int dead;
    // closed: close() ran; the master is shut and no new read or write may use jp->k
    int closed;
    int exited;
    int eof;
    int code, sig;
    int interest;
    // xfd: exit-watch fd owned by jp; closed by pty_try_reap or pty_teardown, -1 afterwards
    int xfd;
    // hooked: pty_tick is registered with dyn_net_on_drain; pty_hook_sync or pty_teardown removes it
    int hooked;
    int rd_err;
    int rd_pending;
    int rd_chunk;
    int spawn_pending;
    int64_t kill_at;
    int64_t grace_ms;
    size_t wmax;
    JSRuntime* rt;
    JSContext* ctx;
    // k: owned, freed by pty_teardown at the last release and NULL afterwards, so every user must test it
    dyn_pty_t* k;
    // aio: reactor reference, returned once by pty_idle_release or pty_teardown; NULL afterwards
    struct dyn_aio* aio;
    // rd_*, wait_*: owned JSValues; each live set holds one ref and is settled or freed by pty_settle, pty_sweep or release
    JSValue rd_buf, rd_res, rd_rej;
    JSValue wait_promise, wait_res, wait_rej;
    // spawn_val: strong self reference until the spawn settles (pty_on_exec) or pty_sweep runs
    JSValue spawn_val, spawn_res, spawn_rej;
    // wr_head, wr_tail: queued write promises, each holding one ref; freed on flush, close, sweep or release
    pty_wr_t *wr_head, *wr_tail;
} jspty_t;

extern JSClassID pty_class_id;

void pty_release(jspty_t* jp);
void pty_ref(jspty_t* jp);
void pty_sweep(JSContext* ctx, JSRuntime* rt, void* opaque);
int pty_attach(jspty_t* jp);
void pty_try_reap(jspty_t* jp);
void pty_update_watch(jspty_t* jp);
void pty_settle(JSContext* ctx, JSValue* res, JSValue* rej, JSValue val, int failed);
JSValue pty_promise(JSContext* ctx, JSValue* res, JSValue* rej);
JSValue pty_resolved(JSContext* ctx, JSValue v);
JSValue pty_rejected(JSContext* ctx, JSValue exc);
JSValue pty_error(JSContext* ctx, const char* kind, const char* code, const char* fmt, ...)
    __attribute__((format(printf, 4, 5)));
const char* pty_errname(int e);
const char* pty_signame(int sig);
int pty_signum(const char* name);
uint8_t* pty_view_bytes(JSContext* ctx, JSValueConst v, size_t* plen);
int64_t pty_now_ms(void);

JSValue pty_read(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue pty_next(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue pty_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue pty_wait(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue pty_close(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue pty_kill(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

#endif
#endif
