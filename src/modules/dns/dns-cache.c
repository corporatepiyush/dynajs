#include "dns-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_DNS)

static void dns_name_fold(char* s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s - 'A' + 'a');
}

static void dns_cache_free_entry(JSContext* ctx, dns_cache_entry_t* e)
{
    if (e->used) {
        JS_FreeValue(ctx, e->records);
        e->records = JS_UNDEFINED;
        e->used = 0;
    }
}

void dns_cache_free_entry_rt(JSRuntime* rt, dns_cache_entry_t* e)
{
    if (e->used) {
        JS_FreeValueRT(rt, e->records);
        e->records = JS_UNDEFINED;
        e->used = 0;
    }
}

void dns_cache_store(dyn_resolver_t* r, const char* name,
    uint16_t qtype, uint32_t min_ttl, JSValue records)
{
    JSContext* ctx = r->ctx;
    dns_cache_entry_t *slot = NULL, *victim = NULL;
    int i;
    uint64_t ttl_ms;

    if (!r->ttl_cap_s || !min_ttl)
        return;
    ttl_ms = 1000ull * (min_ttl < r->ttl_cap_s ? min_ttl : r->ttl_cap_s);
    for (i = 0; i < DNS_CACHE_SLOTS; i++) {
        dns_cache_entry_t* e = &r->cache[i];
        if (!e->used) {
            slot = e;
            break;
        }
        if (e->expire_ms <= dyn_timer_now_ms()) {
            slot = e;
            break;
        }
        if (!victim || e->stamp < victim->stamp)
            victim = e;
    }
    if (!slot)
        slot = victim;
    dns_cache_free_entry(ctx, slot);
    slot->used = 1;
    snprintf(slot->name, sizeof(slot->name), "%s", name);
    dns_name_fold(slot->name);
    slot->qtype = qtype;
    slot->expire_ms = dyn_timer_now_ms() + ttl_ms;
    slot->stamp = ++r->cache_seq;
    slot->records = dns_clone_records(ctx, records);
    if (JS_IsException(slot->records)) {
        dyn_exc_drop(ctx);
        slot->records = JS_UNDEFINED;
        slot->used = 0;
    }
}

JSValue dns_cache_fetch(dyn_resolver_t* r, const char* name,
    uint16_t qtype)
{
    JSContext* ctx = r->ctx;
    char key[DYN_DNS_MAX_NAME + 1];
    int i;

    if (!r->ttl_cap_s)
        return JS_UNDEFINED;
    snprintf(key, sizeof(key), "%s", name);
    dns_name_fold(key);
    for (i = 0; i < DNS_CACHE_SLOTS; i++) {
        dns_cache_entry_t* e = &r->cache[i];
        if (!e->used || e->qtype != qtype || strcmp(e->name, key) != 0)
            continue;
        if (e->expire_ms <= dyn_timer_now_ms()) {
            dns_cache_free_entry(ctx, e);
            return JS_UNDEFINED;
        }
        return dns_clone_records(ctx, e->records);
    }
    return JS_UNDEFINED;
}

// argv: flags (bit 0 is_promise, the rest shape), cb, resolve, reject, records; the job queue owns all five
static JSValue dns_hit_job(JSContext* ctx, int argc, JSValueConst* argv)
{
    int flags = JS_VALUE_GET_INT(argv[0]);

    (void)argc;
    if (flags & 1) {
        dns_pending_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        tmp.is_promise = 1;
        tmp.shape = flags >> 1;
        tmp.resolve = argv[2];
        tmp.reject = argv[3];
        dns_promise_settle(ctx, &tmp, JS_NULL, argv[4]);
    } else if (JS_IsFunction(ctx, argv[1])) {
        JSValueConst a[2] = { JS_NULL, argv[4] };
        JSValue r = JS_Call(ctx, argv[1], JS_UNDEFINED, 2, a);
        if (JS_IsException(r))
            dyn_exc_drop(ctx);
        else
            JS_FreeValue(ctx, r);
    }
    return JS_UNDEFINED;
}

int dns_cache_deliver(JSContext* ctx, JSValue records, int shape,
    JSValueConst cb, JSValue resolve, JSValue reject,
    int is_promise)
{
    JSValueConst a[5] = { JS_NewInt32(ctx, (shape << 1) | (is_promise != 0)),
        JS_IsFunction(ctx, cb) ? cb : JS_UNDEFINED,
        is_promise ? resolve : JS_UNDEFINED, is_promise ? reject : JS_UNDEFINED, records };

    return JS_EnqueueJob(ctx, dns_hit_job, 5, a) < 0 ? -1 : 0;
}

#endif
