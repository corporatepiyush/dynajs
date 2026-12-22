#include "mmapds-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_MMAPDS)

#include <sched.h>
#include <stdlib.h>
#include <unistd.h>

typedef struct mds_rt_hook {
    JSRuntime* rt;
    struct mds_rt_hook* next;
} mds_rt_hook_t;

// Async job queue & runtime/reactor teardown cleanup (same pattern as dyna:file)
static _Thread_local mds_async_job_t* mds_active_jobs;
static _Thread_local mds_rt_hook_t* mds_rt_hooks;

static void mds_job_unlink(mds_async_job_t* j)
{
    if (!j->linked)
        return;
    if (j->prev)
        j->prev->next = j->next;
    else
        mds_active_jobs = j->next;
    if (j->next)
        j->next->prev = j->prev;
    j->prev = NULL;
    j->next = NULL;
    j->linked = 0;
}

static void mds_job_free(mds_async_job_t* j)
{
    mds_job_unlink(j);
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    free(j);
}

static int mds_js_obj_ensure_locks(mds_js_obj_t* obj)
{
    if (!obj)
        return -1;
    if (obj->locks_init)
        return 0;
    if (pthread_rwlock_init(&obj->io_rwlock, NULL) != 0)
        return -1;
    obj->js_tid = pthread_self();
    obj->locks_init = 1u;
    return 0;
}

void mds_js_guard_acquire_slow(mds_js_obj_t* obj, int write)
{
    if (!obj || !obj->locks_init)
        return;
    if (write) {
        if (obj->js_lock_mode == 2u)
            return;
        if (obj->js_lock_mode == 1u)
            pthread_rwlock_unlock(&obj->io_rwlock);
        pthread_rwlock_wrlock(&obj->io_rwlock);
        obj->js_lock_mode = 2u;
    } else {
        if (obj->js_lock_mode != 0u)
            return;
        pthread_rwlock_rdlock(&obj->io_rwlock);
        obj->js_lock_mode = 1u;
    }
}

void mds_js_guard_release_slow(mds_js_obj_t* obj)
{
    if (!obj || !obj->locks_init || obj->js_lock_mode == 0u)
        return;
    pthread_rwlock_unlock(&obj->io_rwlock);
    obj->js_lock_mode = 0u;
}

static void mds_js_promote_guard_lock(mds_js_obj_t* obj)
{
    if (!obj || !obj->guard_top || obj->js_lock_mode != 0u)
        return;
    int any_w = 0;
    for (mds_js_guard_t* g = obj->guard_top; g; g = g->prev) {
        if (g->is_write) {
            any_w = 1;
            break;
        }
    }
    mds_js_guard_acquire_slow(obj, any_w);
}

static void mds_job_release_src(mds_async_job_t* j)
{
    if (j->job_counted && j->src_obj) {
        if (j->src_obj != j->obj && j->src_obj->worker_jobs > 0u)
            j->src_obj->worker_jobs--;
        j->src_obj = NULL;
    }
}

static void mds_job_release_pin(JSContext* ctx, JSRuntime* rt, mds_async_job_t* j)
{
    if (j->val_epoch != 0u && j->obj && j->obj->st && j->obj->ops && j->obj->ops->val_unpin_only) {
        j->obj->ops->val_unpin_only(j->obj->st, j->val_epoch);
        j->val_epoch = 0u;
        if (j->obj->ops->val_has_retired && j->obj->ops->val_has_retired(j->obj->st)) {
            MDS_GUARD(sg);
            mds_js_guard_lock_obj(j->obj, 1, &sg);
            j->obj->ops->val_sweep(j->obj->st, 0);
        }
    }
    if (j->job_counted) {
        if (j->obj && j->obj->worker_jobs > 0u)
            j->obj->worker_jobs--;
        if (j->src_obj && j->src_obj != j->obj && j->src_obj->worker_jobs > 0u)
            j->src_obj->worker_jobs--;
        j->src_obj = NULL;
        j->job_counted = 0u;
    }
    if (j->res) {
        if (j->res->async_users > 0)
            j->res->async_users--;
        j->res = NULL;
    }
    if (!JS_IsUndefined(j->obj_val)) {
        if (ctx)
            JS_FreeValue(ctx, j->obj_val);
        else
            JS_FreeValueRT(rt, j->obj_val);
        j->obj_val = JS_UNDEFINED;
    }
}

static void mds_job_kill(JSContext* ctx, JSRuntime* rt, mds_async_job_t* j)
{
    // Atomically abort queued jobs (0 -> 3) so overflow-backlog jobs never hang shutdown; wait only if actively running (1)
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&j->work_state, &expected, 3,
            memory_order_acq_rel, memory_order_acquire)) {
        while (atomic_load_explicit(&j->work_state, memory_order_acquire) == 1)
            sched_yield();
    }
    if (!ctx)
        j->ctx = NULL;
    mds_job_release_src(j);
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    mds_job_release_pin(ctx, rt, j);
    JS_FreeValueRT(rt, j->resolve);
    JS_FreeValueRT(rt, j->reject);
    j->resolve = JS_UNDEFINED;
    j->reject = JS_UNDEFINED;
    j->ctx = NULL;
    j->dead = 1;
    if (j->held) {
        j->held = 0;
        dyn_net_reactor_release_rt(rt);
    }
}

static void mds_rt_sweep(JSContext* ctx, JSRuntime* rt, void* opaque)
{
    mds_rt_hook_t* h = (mds_rt_hook_t*)opaque;
    for (mds_async_job_t* j = mds_active_jobs; j; j = j->next) {
        if (j->rt == rt && !j->dead)
            mds_job_kill(ctx, rt, j);
    }
    for (mds_rt_hook_t** pp = &mds_rt_hooks; *pp; pp = &(*pp)->next) {
        if (*pp == h) {
            *pp = h->next;
            break;
        }
    }
    free(h);
    dyn_net_reactor_weak_drop(rt);
}

static int mds_rt_arm(JSRuntime* rt)
{
    for (mds_rt_hook_t* h = mds_rt_hooks; h; h = h->next) {
        if (h->rt == rt)
            return 0;
    }
    mds_rt_hook_t* h = (mds_rt_hook_t*)malloc(sizeof(*h));
    if (!h)
        return -1;
    h->rt = rt;
    if (JS_AddShutdownSweep(rt, mds_rt_sweep, h) < 0) {
        free(h);
        return -1;
    }
    h->next = mds_rt_hooks;
    mds_rt_hooks = h;
    dyn_net_reactor_weak_hold();
    return 0;
}

static void mds_jobs_reap(void)
{
    while (mds_active_jobs) {
        mds_async_job_t* j = mds_active_jobs;
        mds_active_jobs = j->next;
        if (mds_active_jobs)
            mds_active_jobs->prev = NULL;
        j->prev = NULL;
        j->next = NULL;
        j->linked = 0;
        if (!j->dead)
            mds_job_kill(j->ctx, j->rt, j);
        free(j);
    }
}

static void mds_job_work_trampoline(void* arg)
{
    mds_async_job_t* j = (mds_async_job_t*)arg;
    int expected = 0;
    if (!atomic_compare_exchange_strong_explicit(&j->work_state, &expected, 1,
            memory_order_acq_rel, memory_order_acquire))
        return;
    mds_js_obj_t* obj = j->obj;
    mds_js_obj_t* src = (j->src_obj && j->src_obj != obj) ? j->src_obj : NULL;
    int on_js = (obj && obj->locks_init && pthread_equal(pthread_self(), obj->js_tid));
    if (!on_js && obj && obj->locks_init) {
        if (src && src->locks_init) {
            if ((uintptr_t)obj < (uintptr_t)src) {
                if (j->write_lock)
                    pthread_rwlock_wrlock(&obj->io_rwlock);
                else
                    pthread_rwlock_rdlock(&obj->io_rwlock);
                pthread_rwlock_rdlock(&src->io_rwlock);
            } else {
                pthread_rwlock_rdlock(&src->io_rwlock);
                if (j->write_lock)
                    pthread_rwlock_wrlock(&obj->io_rwlock);
                else
                    pthread_rwlock_rdlock(&obj->io_rwlock);
            }
        } else {
            if (j->write_lock)
                pthread_rwlock_wrlock(&obj->io_rwlock);
            else
                pthread_rwlock_rdlock(&obj->io_rwlock);
        }
    }
    if (j->work)
        j->work(j);
    if (!on_js && obj && obj->locks_init) {
        if (src && src->locks_init)
            pthread_rwlock_unlock(&src->io_rwlock);
        pthread_rwlock_unlock(&obj->io_rwlock);
    }
    atomic_store_explicit(&j->work_state, 2, memory_order_release);
}

static void mds_reject_current_exc(JSContext* ctx, JSValueConst reject_fn)
{
    if (JS_HasUncatchableException(ctx))
        return;
    JSValue exc = JS_GetException(ctx);
    JSValue r = JS_Call(ctx, reject_fn, JS_UNDEFINED, 1, (JSValueConst*)&exc);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, exc);
}

static void mds_job_done_trampoline(void* arg)
{
    mds_async_job_t* j = (mds_async_job_t*)arg;
    if (j->dead) {
        mds_job_free(j);
        return;
    }
    JSContext* ctx = j->ctx;
    JSRuntime* rt = j->rt;
    int held = j->held;
    j->held = 0;
    mds_job_unlink(j);

    // Release src_obj worker_jobs count before finish()/cleanup() unlocks & possibly frees src JS object
    mds_job_release_src(j);
    // Keep resource locked & alive throughout finish() and cleanup() so dropped handles cannot dispose j->obj->st
    JSValue val = JS_UNDEFINED;
    int failed = 0;
    if (j->err != MDS_OK) {
        (void)mds_js_throw(ctx, j->err, "mmapds");
        failed = 1;
    } else if (j->finish) {
        MDS_GUARD(fg);
        if (j->obj)
            mds_js_guard_lock_obj(j->obj, 0, &fg);
        val = j->finish(ctx, j);
        if (JS_IsException(val))
            failed = 1;
    }
    if (j->cleanup) {
        j->cleanup(j);
        j->cleanup = NULL;
    }
    mds_job_release_pin(ctx, rt, j);
    if (failed) {
        mds_reject_current_exc(ctx, j->reject);
    } else {
        JSValue r = JS_Call(ctx, j->resolve, JS_UNDEFINED, 1, (JSValueConst*)&val);
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, val);
    }
    JS_FreeValue(ctx, j->resolve);
    JS_FreeValue(ctx, j->reject);
    mds_job_free(j);
    if (held)
        dyn_net_reactor_release_rt(rt);
}

static JSValue mds_verify_finish(JSContext* ctx, mds_async_job_t* j);

static JSValue mds_js_reject_err(JSContext* ctx, int err, const char* who)
{
    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise))
        return promise;
    (void)mds_js_throw(ctx, err, who);
    if (JS_HasUncatchableException(ctx)) {
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
        JS_FreeValue(ctx, promise);
        return JS_EXCEPTION;
    }
    JSValue exc = JS_GetException(ctx);
    JSValue r = JS_Call(ctx, funcs[1], JS_UNDEFINED, 1, (JSValueConst*)&exc);
    JS_FreeValue(ctx, r);
    JS_FreeValue(ctx, exc);
    JS_FreeValue(ctx, funcs[0]);
    JS_FreeValue(ctx, funcs[1]);
    return promise;
}

JSValue mds_js_submit_job2(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_js_obj_t* src_obj, mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup,
    void* udata, const char* who)
{
    DynResource* r = dyn_res_get(ctx, this_val, class_id);
    if (!r || (write_lock ? dyn_res_check_write(ctx, r, who) < 0 : dyn_res_check_read(ctx, r, who) < 0)) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_EXCEPTION;
    }
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    }
    if (write_lock && obj->ops->is_readonly(obj->st)) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return mds_js_reject_err(ctx, MDS_ERR_RDONLY, who);
    }
    if (mds_js_obj_ensure_locks(obj) < 0 || (src_obj && src_obj != obj && mds_js_obj_ensure_locks(src_obj) < 0)) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_ThrowOutOfMemory(ctx);
    }

    mds_async_job_t* j = (mds_async_job_t*)calloc(1, sizeof(*j));
    if (!j) {
        if (cleanup) {
            mds_async_job_t tmp = { 0 };
            tmp.ctx = ctx;
            tmp.rt = JS_GetRuntime(ctx);
            tmp.udata = udata;
            cleanup(&tmp);
        }
        return JS_ThrowOutOfMemory(ctx);
    }
    j->ctx = ctx;
    j->rt = JS_GetRuntime(ctx);
    j->obj = obj;
    j->src_obj = src_obj;
    j->obj_val = JS_UNDEFINED;
    j->write_lock = (uint8_t)(write_lock != 0);
    j->work = work;
    j->finish = finish;
    j->cleanup = cleanup;
    j->udata = udata;

    JSValue funcs[2];
    JSValue promise = JS_NewPromiseCapability(ctx, funcs);
    if (JS_IsException(promise)) {
        mds_job_free(j);
        return promise;
    }
    j->resolve = funcs[0];
    j->reject = funcs[1];

    j->aio = dyn_net_reactor_acquire(ctx);
    if (!j->aio || mds_rt_arm(j->rt) < 0 || dyn_net_on_reactor_free(mds_jobs_reap) != 0) {
        if (j->aio)
            dyn_net_reactor_release_rt(j->rt);
        JS_FreeValue(ctx, j->resolve);
        JS_FreeValue(ctx, j->reject);
        JS_FreeValue(ctx, promise);
        mds_job_free(j);
        return JS_ThrowInternalError(ctx, "%s: async pool unavailable", who);
    }

    // Promote heap-backed slab 0 before the very first async job on this store
    if (obj->worker_jobs == 0u)
        (void)obj->ops->promote_if_heap(obj->st);
    if (src_obj && src_obj != obj && src_obj->worker_jobs == 0u && src_obj->st)
        (void)src_obj->ops->promote_if_heap(src_obj->st);

    // If an active sync guard on the JS thread is open (e.g. getter or helper), acquire io_rwlock before queueing
    mds_js_promote_guard_lock(obj);
    if (src_obj && src_obj != obj)
        mds_js_promote_guard_lock(src_obj);

    j->res = r;
    r->async_users++;
    j->obj_val = JS_DupValue(ctx, this_val);
    atomic_init(&j->work_state, 0);
    // Only jobs returning dval_t refs across work() -> finish() need an epoch pin (never compact/evict/verify)
    if (finish && finish != mds_verify_finish && obj->ops->val_pin) {
        j->val_epoch = obj->ops->val_pin(obj->st);
        if (j->val_epoch == 0u) {
            r->async_users--;
            JS_FreeValue(ctx, j->obj_val);
            j->obj_val = JS_UNDEFINED;
            JS_FreeValue(ctx, j->resolve);
            JS_FreeValue(ctx, j->reject);
            JS_FreeValue(ctx, promise);
            dyn_net_reactor_release_rt(j->rt);
            mds_job_free(j);
            return JS_ThrowOutOfMemory(ctx);
        }
    } else {
        j->val_epoch = 0u;
    }

    obj->worker_jobs++;
    if (src_obj && src_obj != obj)
        src_obj->worker_jobs++;
    j->job_counted = 1u;

    j->held = 1;
    j->linked = 1;
    j->next = mds_active_jobs;
    if (mds_active_jobs)
        mds_active_jobs->prev = j;
    mds_active_jobs = j;

    if (dyn_aio_offload(j->aio, mds_job_work_trampoline, mds_job_done_trampoline, j) < 0) {
        atomic_store_explicit(&j->work_state, 2, memory_order_release);
        j->err = MDS_ERR_IO;
        mds_job_done_trampoline(j);
    }
    return promise;
}

JSValue mds_js_submit_job(JSContext* ctx, JSValueConst this_val, JSClassID class_id, int write_lock,
    mds_job_work_fn work, mds_job_finish_fn finish, mds_job_free_fn cleanup, void* udata, const char* who)
{
    return mds_js_submit_job2(ctx, this_val, class_id, write_lock, NULL, work, finish, cleanup, udata, who);
}

struct mds_persist_fiber {
    mds_js_obj_t* obj;
    DynResource* res;
    struct mds_persist_fiber* next;
    JSValue obj_val;
    JSValue resolve;
    JSValue reject;
    int full;
    uint32_t pad0;
};

static int mds_persist_run_one(mds_js_obj_t* obj, int full)
{
    void* plan = NULL;
    int rc = MDS_OK;

    if (!obj->st || !obj->ops) {
        rc = MDS_ERR_CLOSED;
    } else {
        MDS_GUARD(g1);
        mds_js_guard_lock_obj(obj, 1, &g1);
        rc = obj->ops->persist_prep(obj->st, &plan);
    }
    if (rc == MDS_OK)
        rc = DYN_OFFLOAD_IO(obj->ops->persist_sync_data(plan, full));
    if (rc == MDS_OK && obj->st) {
        MDS_GUARD(g2);
        mds_js_guard_lock_obj(obj, 1, &g2);
        rc = obj->ops->persist_commit_meta(plan, full, NULL);
    }
    if (rc == MDS_OK) {
        rc = DYN_OFFLOAD_IO(obj->ops->persist_sync_meta(plan, full));
        if (obj->st) {
            MDS_GUARD(g3);
            mds_js_guard_lock_obj(obj, 1, &g3);
            obj->ops->persist_finish_meta(plan, rc);
        }
    }
    if (plan && obj->ops)
        obj->ops->persist_plan_release(plan);
    return rc;
}

static JSValue mds_persist_fiber_entry(JSContext* ctx, void* arg)
{
    mds_persist_fiber_t* pf = (mds_persist_fiber_t*)arg;
    mds_js_obj_t* obj = pf->obj;
    int rc = mds_persist_run_one(obj, pf->full);

    // Drain any overlapping persist() waiters strictly FIFO so A/B superblock slots never race
    while (obj->persist_q_head) {
        mds_persist_fiber_t* w = obj->persist_q_head;
        obj->persist_q_head = w->next;
        if (!obj->persist_q_head)
            obj->persist_q_tail = NULL;
        int wrc = mds_persist_run_one(obj, w->full);
        if (wrc != MDS_OK) {
            (void)mds_js_throw(ctx, wrc, "persist");
            mds_reject_current_exc(ctx, w->reject);
        } else {
            JSValue u = JS_UNDEFINED;
            JSValue r = JS_Call(ctx, w->resolve, JS_UNDEFINED, 1, (JSValueConst*)&u);
            JS_FreeValue(ctx, r);
        }
        JS_FreeValue(ctx, w->resolve);
        JS_FreeValue(ctx, w->reject);
        if (w->res && w->res->async_users > 0)
            w->res->async_users--;
        JS_FreeValue(ctx, w->obj_val);
        free(w);
    }
    obj->persist_in_flight = 0u;

    if (pf->res && pf->res->async_users > 0)
        pf->res->async_users--;
    JS_FreeValue(ctx, pf->obj_val);
    free(pf);
    if (rc != MDS_OK)
        return mds_js_throw(ctx, rc, "persist");
    return JS_UNDEFINED;
}

static void mds_free_udata(mds_async_job_t* j)
{
    free(j->udata);
    j->udata = NULL;
}

JSValue mds_js_common_persist(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv,
    JSClassID class_id, const char* who)
{
    if (argc > 1)
        return JS_ThrowTypeError(ctx, "%s: expected at most 1 options object", who);
    int full = 0;
    if (argc > 0 && !JS_IsUndefined(argv[0])) {
        static const char* const persist_keys[] = { "full" };
        int plain = mds_js_is_plain_opts(ctx, argv[0]);
        if (plain < 0)
            return JS_EXCEPTION;
        if (!plain)
            return JS_ThrowTypeError(ctx, "%s: options must be a plain object", who);
        if (dyn_opts_strict(ctx, argv[0], persist_keys, 1) < 0)
            return JS_EXCEPTION;
        JSValue fv = mds_js_get_own_prop(ctx, argv[0], "full");
        if (JS_IsException(fv))
            return fv;
        if (!JS_IsUndefined(fv)) {
            if (!JS_IsBool(fv)) {
                JS_FreeValue(ctx, fv);
                return JS_ThrowTypeError(ctx, "%s: full must be a boolean", who);
            }
            full = JS_ToBool(ctx, fv);
        }
        JS_FreeValue(ctx, fv);
    }
    DynResource* r = dyn_res_get(ctx, this_val, class_id);
    if (!r)
        return JS_EXCEPTION;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st)
        return mds_js_throw(ctx, MDS_ERR_CLOSED, who);
    if (obj->ops->is_readonly(obj->st))
        return mds_js_reject_err(ctx, MDS_ERR_RDONLY, who);
    if (mds_js_obj_ensure_locks(obj) < 0)
        return JS_ThrowOutOfMemory(ctx);
    mds_persist_fiber_t* pf = (mds_persist_fiber_t*)calloc(1, sizeof(*pf));
    if (!pf)
        return JS_ThrowOutOfMemory(ctx);
    pf->obj = obj;
    pf->res = r;
    pf->full = full;
    pf->resolve = JS_UNDEFINED;
    pf->reject = JS_UNDEFINED;

    if (obj->persist_in_flight) {
        JSValue funcs[2];
        JSValue promise = JS_NewPromiseCapability(ctx, funcs);
        if (JS_IsException(promise)) {
            free(pf);
            return promise;
        }
        pf->resolve = funcs[0];
        pf->reject = funcs[1];
        pf->obj_val = JS_DupValue(ctx, this_val);
        r->async_users++;
        if (obj->persist_q_tail)
            obj->persist_q_tail->next = pf;
        else
            obj->persist_q_head = pf;
        obj->persist_q_tail = pf;
        return promise;
    }

    pf->obj_val = JS_DupValue(ctx, this_val);
    r->async_users++;
    obj->persist_in_flight = 1u;
    JSValue p = dyn_fiber_start(ctx, mds_persist_fiber_entry, pf);
    if (JS_IsException(p)) {
        obj->persist_in_flight = 0u;
        if (r->async_users > 0)
            r->async_users--;
        JS_FreeValue(ctx, pf->obj_val);
        free(pf);
    }
    return p;
}

static void mds_verify_work(mds_async_job_t* j)
{
    int rc = j->obj->ops->verify(j->obj->st);
    int* ok = (int*)j->udata;
    if (rc == MDS_OK) {
        *ok = 1;
        j->err = MDS_OK;
    } else if (rc == MDS_ERR_CORRUPT || rc == MDS_ERR_DIRTY) {
        *ok = 0;
        j->err = MDS_OK;
    } else {
        j->err = rc;
    }
}

static JSValue mds_verify_finish(JSContext* ctx, mds_async_job_t* j)
{
    (void)ctx;
    int* ok = (int*)j->udata;
    return (ok && *ok) ? JS_TRUE : JS_FALSE;
}

JSValue mds_js_common_verify(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    int* ok = (int*)calloc(1, sizeof(int));
    if (!ok)
        return JS_ThrowOutOfMemory(ctx);
    return mds_js_submit_job(ctx, this_val, class_id, 0, mds_verify_work, mds_verify_finish, mds_free_udata, ok, who);
}

static void mds_evict_work(mds_async_job_t* j)
{
    j->obj->ops->evict_cold(j->obj->st);
    j->err = MDS_OK;
}

JSValue mds_js_common_evict_cold(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    return mds_js_submit_job(ctx, this_val, class_id, 0, mds_evict_work, NULL, NULL, NULL, who);
}

static void mds_compact_work(mds_async_job_t* j)
{
    j->err = j->obj->ops->compact ? j->obj->ops->compact(j->obj->st) : MDS_OK;
}

JSValue mds_js_common_compact(JSContext* ctx, JSValueConst this_val, JSClassID class_id, const char* who)
{
    return mds_js_submit_job(ctx, this_val, class_id, 1, mds_compact_work, NULL, NULL, NULL, who);
}


mds_js_obj_t* mds_js_get_obj_guarded(JSContext* ctx, JSValueConst tv, JSClassID cid, int write, const char* who,
    mds_js_guard_t* guard)
{
    DynResource* r = dyn_res_get(ctx, tv, cid);
    if (!r)
        return NULL;
    if (write ? dyn_res_check_write(ctx, r, who) < 0 : dyn_res_check_read(ctx, r, who) < 0)
        return NULL;
    mds_js_obj_t* obj = (mds_js_obj_t*)r->native;
    if (!obj || !obj->st) {
        (void)mds_js_throw(ctx, MDS_ERR_CLOSED, who);
        return NULL;
    }
    mds_js_guard_lock_obj(obj, write, guard);
    dyn_res_hold(ctx, r);
    return obj;
}


#endif
