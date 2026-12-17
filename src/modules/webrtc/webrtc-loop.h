#ifndef DYNA_WEBRTC_LOOP_H
#define DYNA_WEBRTC_LOOP_H

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBRTC) && defined(CONFIG_TLS)

struct wrt_pc;
struct wjs_pc;
struct wrt_rt_bridge;
typedef struct JSContext JSContext;
typedef struct JSRuntime JSRuntime;

#define WRT_WAKE_FLUSH 1u
#define WRT_WAKE_TICK 2u

#define WRT_EV_RING_CAP 256u
#define WRT_EV_RING_MASK (WRT_EV_RING_CAP - 1u)

typedef struct {
    void* evs;
    uint32_t nev;
    uint8_t* arena;
    uint32_t arena_len;
} wrt_ev_batch;

typedef struct {
    _Atomic uint32_t head;
    _Atomic uint32_t tail;
    wrt_ev_batch slots[WRT_EV_RING_CAP];
} wrt_ev_ring;

typedef void (*wrt_bridge_drain_fn)(JSContext* ctx, struct wjs_pc* p);
typedef int (*wrt_loop_sync_fn)(struct wrt_pc* pc, void* ud);

void wrt_ev_ring_init(wrt_ev_ring* r);
void wrt_ev_ring_free(wrt_ev_ring* r);
int wrt_ev_ring_has_data(const wrt_ev_ring* r);
int wrt_ev_ring_pop(wrt_ev_ring* r, wrt_ev_batch* out);
int wrt_pc_publish_events(struct wrt_pc* pc);

struct wrt_rt_bridge* wrt_rt_bridge_add(JSContext* ctx, struct wjs_pc* p, wrt_bridge_drain_fn drain_fn);
void wrt_rt_bridge_remove(JSRuntime* rt, struct wrt_rt_bridge* br, struct wjs_pc* p);
void wrt_rt_bridge_wake(struct wrt_rt_bridge* br);

int wrt_loop_attach(struct wrt_pc* pc, struct wrt_rt_bridge* br);
void wrt_loop_detach_close(struct wrt_pc* pc);
int wrt_loop_sync(wrt_loop_sync_fn fn, struct wrt_pc* pc, void* ud);
void wrt_loop_wake_pc(struct wrt_pc* pc, uint32_t flags);
void wrt_loop_enter(void);
void wrt_loop_leave(void);
int wrt_loop_is_running(void);

#endif

#endif
