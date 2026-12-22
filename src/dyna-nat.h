#ifndef DYNAJS_NAT_H
#define DYNAJS_NAT_H

#include "dynajs.h"

#ifdef CONFIG_NATIVE_MODULES

#include <stddef.h>
#include <stdatomic.h>
#include <stdint.h>
#include <sys/types.h>

#include "dyna-io.h"

typedef void (*DynDisposeFunc)(void* native);

typedef JSValue DynClosingFunc(JSContext* ctx, void* native);

// Native handle behind a resource object: dyn_res_finalizer and close() end in dyn_res_release, which disposes once
typedef struct {
    // native: owned until dyn_res_release (dispose, then NULL) or dyn_res_mark_closed (NULL without dispose)
    void* native;
    DynDisposeFunc dispose;
    // closing: optional hook run by close() before release; its result is the value close() returns
    DynClosingFunc* closing;
    // closed: set by release or mark_closed; dyn_res_get then throws and dyn_res_peek returns NULL
    uint32_t closed : 1;
    // rw_write: exclusive async write lock held on this resource (blocks all JS/async readers, writers and close)
    uint32_t rw_write : 1;
    // async_users: in-flight async calls counted by modules not using DynResLock; close() throws while nonzero
    int async_users : 30;
    // rw_reads: shared async read locks held on this resource (blocks writers and close, allows concurrent readers)
    uint32_t rw_reads;
    // use_span, use_seq: borrow marker of a running method (dyn_res_hold); close() throws while it is borrowed
    uint32_t use_span;
    uint64_t use_seq;
    // pin: owned self reference set by dyn_res_pin, dropped by unpin, release or the shutdown sweep; else undefined
    JSValue pin;
} DynResource;
_Static_assert(sizeof(DynResource) <= 64, "DynResource fits in one 64-byte cache line");

typedef struct DynFiber DynFiber;
typedef JSValue DynFiberEntry(JSContext* ctx, void* arg);

extern _Atomic int dyn_fiber_offloaded_n;
extern _Atomic int dyn_fiber_live_n;
extern _Atomic int dyn_fiber_draining_cpu;

JSValue dyn_fiber_start(JSContext* ctx, DynFiberEntry* entry, void* arg);
JSValue dyn_fiber_call(JSContext* ctx, JSCFunction* fn, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue dyn_fiber_call_magic(JSContext* ctx, JSCFunctionMagic* fn, JSValueConst this_val, int argc, JSValueConst* argv, int magic);
void* dyn_fiber_arg(DynFiberEntry* entry);
void dyn_fiber_offload(void);
void dyn_fiber_offload_pool_slow(int cls);
int dyn_fiber_can_offload_slow(void);
int dyn_fiber_cancel_state(void);
void dyn_fiber_onjs_slow(void);
JSValue dyn_fiber_await(JSContext* ctx, JSValue v);
void dyn_fiber_stats(uint64_t* spawned, uint64_t* ran_inline, int* live);

static inline void dyn_fiber_onjs(void)
{
    if (__builtin_expect(atomic_load_explicit(&dyn_fiber_offloaded_n, memory_order_relaxed) != 0, 0))
        dyn_fiber_onjs_slow();
}

static inline int dyn_fiber_any(void)
{
    return atomic_load_explicit(&dyn_fiber_live_n, memory_order_relaxed) != 0;
}

static inline int dyn_fiber_can_offload(void)
{
    return dyn_fiber_any() && dyn_fiber_can_offload_slow();
}

#define DYN_OFFLOAD_IF_(live, cls, expr) __extension__({ int dyn_off_l_ = (live); if (__builtin_expect(dyn_off_l_ != 0, 0)) dyn_fiber_offload_pool_slow(cls); __typeof__(expr) dyn_off_r_ = (expr); if (__builtin_expect(dyn_off_l_ != 0, 0)) dyn_fiber_onjs(); dyn_off_r_; })
#define DYN_OFFLOAD_CPU_IF(live, expr) DYN_OFFLOAD_IF_(live, 1, expr)
#define DYN_OFFLOAD_CPU(expr) DYN_OFFLOAD_IF_(dyn_fiber_any(), 1, expr)
#define DYN_OFFLOAD_IO(expr) DYN_OFFLOAD_IF_(dyn_fiber_any(), 2, expr)

JSValue dyn_res_wrap(JSContext* ctx, JSValueConst new_target,
    JSClassID class_id, void* native,
    DynDisposeFunc dispose);

DynResource* dyn_res_get(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id);

void dyn_res_mark_closed(JSRuntime* rt, JSValue obj, JSClassID class_id);

void dyn_res_hold(JSContext* ctx, DynResource* r);
int dyn_res_pin(JSContext* ctx, JSValueConst obj, JSClassID class_id);
void dyn_res_unpin(JSRuntime* rt, JSValueConst obj, JSClassID class_id);

typedef struct {
    DynResource* res;
    JSValue obj;
    uint8_t write;
} DynResLock;

int dyn_res_lock(JSContext* ctx, JSValueConst obj, JSClassID class_id, int write, DynResLock* lock);
void dyn_res_unlock(JSContext* ctx, DynResLock* lock);
void dyn_res_unlock_rt(JSRuntime* rt, DynResLock* lock);
int dyn_res_check_read(JSContext* ctx, const DynResource* r, const char* who);
int dyn_res_check_write(JSContext* ctx, const DynResource* r, const char* who);

static inline int dyn_res_is_writing(const DynResource* r)
{
    return r != NULL && r->rw_write != 0;
}

static inline int dyn_res_is_locked(const DynResource* r)
{
    return r != NULL && (r->rw_write != 0 || r->rw_reads != 0);
}

void* dyn_nat_malloc(size_t size);
void* dyn_nat_calloc(size_t nmemb, size_t size);
void* dyn_nat_realloc(void* ptr, size_t size);
char* dyn_nat_strdup(const char* s);
void dyn_nat_free(void* ptr);
JSValue dyn_nat_u8_copy(JSContext* ctx, const uint8_t* data, size_t len);
JSValue dyn_nat_new_string_wf(JSContext* ctx, const char* s, size_t len);
JSValue dyn_nat_ab_take(JSContext* ctx, void* data, size_t len);
JSValue dyn_utf8_lossy_string(JSContext* ctx, const uint8_t* p, size_t n);
size_t dyn_utf8_lossy_into(const uint8_t* p, size_t n, uint8_t* out, int* changed);
int dyn_utf8_valid(const uint8_t* p, size_t n);

int dyn_nat_track(size_t size);
void dyn_nat_untrack(size_t size);

uint64_t dyn_nat_bytes(void);
void dyn_nat_set_limit(uint64_t limit);
int dyn_nat_set_script_limit(uint64_t limit, uint64_t* ceiling_out);
uint64_t dyn_nat_limit(void);
uint64_t dyn_nat_operator_limit(void);

struct DfkCsvSpec;
typedef JSValue DynDfCsvReader(JSContext* ctx, const char* op, const uint8_t* buf,
    size_t len, const struct DfkCsvSpec* spec);
extern DynDfCsvReader* const dyn_df_csv_reader;
JSValue dyn_df_read_csv(JSContext* ctx, const char* op, const uint8_t* buf,
    size_t len, const struct DfkCsvSpec* spec);
struct DfkCsvOut;
typedef JSValue DynDfCsvOutFrame(JSContext* ctx, const char* op, struct DfkCsvOut* out);
extern DynDfCsvOutFrame* const dyn_df_csv_frame;
JSValue dyn_df_csv_out_frame(JSContext* ctx, const char* op, struct DfkCsvOut* out);

JSValue dyn_plain_wrap(JSContext* ctx, JSValueConst new_target,
    JSClassID class_id, void* native,
    DynDisposeFunc dispose);

JSValue dyn_ctor_proto(JSContext* ctx, JSValueConst new_target,
    JSClassID class_id);

static inline void* dyn_plain_get(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id)
{
    return JS_GetOpaque2(ctx, this_val, class_id);
}

static inline int dyn_js_len(JSContext* ctx, JSValueConst obj, int64_t* out)
{
    JSValue l = JS_GetPropertyStr(ctx, obj, "length");
    int r = JS_ToInt64(ctx, out, l);
    JS_FreeValue(ctx, l);
    if (r)
        *out = 0;
    return r;
}

static inline int dyn_js_len_u32(JSContext* ctx, JSValueConst obj, uint32_t* out)
{
    JSValue l = JS_GetPropertyStr(ctx, obj, "length");
    int r = JS_ToUint32(ctx, out, l);
    JS_FreeValue(ctx, l);
    if (r)
        *out = 0;
    return r;
}

void js_std_set_job_error_rt(JSRuntime* rt, JSValue exc);
int js_std_job_error_pending_rt(JSRuntime* rt);
int js_std_take_job_error_ctx(JSContext* ctx);

static inline void dyn_exc_forward(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_GetException(ctx));
}

static inline int dyn_exc_reclaim(JSContext* ctx, int pending_before)
{
    if (pending_before || !js_std_take_job_error_ctx(ctx))
        return 0;
    JS_SetUncatchableException(ctx, 1);
    return 1;
}

static inline void dyn_exc_drop(JSContext* ctx)
{
    if (JS_HasUncatchableException(ctx))
        js_std_set_job_error_rt(JS_GetRuntime(ctx), JS_GetException(ctx));
    else
        JS_FreeValue(ctx, JS_GetException(ctx));
}

static inline int dyn_settle(JSContext* ctx, JSValueConst p, JSValueConst v, int is_reject)
{
    if (JS_PromiseSettle(ctx, p, v, is_reject) == 0)
        return 0;
    if (JS_HasUncatchableException(ctx))
        return -1;
    JS_FreeValue(ctx, JS_GetException(ctx));
    return 0;
}

static inline int dyn_settle_value(JSContext* ctx, JSValueConst p, JSValueConst v)
{
    JSValue e;
    int rc;
    if (!JS_IsException(v))
        return dyn_settle(ctx, p, v, 0);
    if (JS_HasUncatchableException(ctx))
        return -1;
    e = JS_GetException(ctx);
    rc = dyn_settle(ctx, p, e, 1);
    JS_FreeValue(ctx, e);
    return rc;
}

static inline int dyn_get(JSContext* ctx, JSValueConst obj, const char* name, JSValue* out)
{
    *out = JS_GetPropertyStr(ctx, obj, name);
    return JS_IsException(*out) ? -1 : 0;
}

static inline int dyn_take_syntax_error(JSContext* ctx)
{
    JSValue ex;
    if (JS_HasUncatchableException(ctx))
        return 0;
    ex = JS_GetException(ctx);
    if (JS_IsSyntaxError(ctx, ex)) {
        JS_FreeValue(ctx, ex);
        return 1;
    }
    JS_Throw(ctx, ex);
    return 0;
}

static inline int dyn_get_truthy(JSContext* ctx, JSValueConst obj, const char* name)
{
    JSValue v = JS_GetPropertyStr(ctx, obj, name);
    int b;
    if (JS_IsException(v))
        return -1;
    b = JS_ToBool(ctx, v);
    JS_FreeValue(ctx, v);
    return b;
}

static inline double dyn_num_value(JSValueConst v)
{
    return JS_VALUE_GET_TAG(v) == JS_TAG_INT ? (double)JS_VALUE_GET_INT(v) : JS_VALUE_GET_FLOAT64(v);
}

static inline int32_t dyn_int_or(JSValueConst v, int32_t def)
{
    return JS_VALUE_GET_TAG(v) == JS_TAG_INT ? JS_VALUE_GET_INT(v) : def;
}

static inline int dyn_idx_arg(JSContext* ctx, JSValueConst v, uint32_t* out)
{
    double nd;
    if (JS_ToFloat64(ctx, &nd, v))
        return -1;
    if (!(nd >= 0) || nd > (double)UINT32_MAX) {
        if (nd > (double)UINT32_MAX) {
            JS_ThrowRangeError(ctx, "index out of range");
            return -1;
        }
        *out = UINT32_MAX;
        return 0;
    }
    if (nd != (double)(uint32_t)nd) {
        JS_ThrowRangeError(ctx, "index out of range");
        return -1;
    }
    *out = (uint32_t)nd;
    return 0;
}

JSValue dyn_tls_missing(JSContext* ctx, const char* who, const char* what);
int dyn_register_plain_class(JSContext* ctx, JSModuleDef* m, JSClassID* pid,
    const JSClassDef* def,
    const JSCFunctionListEntry* proto_funcs,
    int n_funcs, JSCFunction* ctor_fn,
    const char* name);
JSValue dyn_class_publish_full(JSContext* ctx, JSClassID* pid, const JSClassDef* def,
    const JSCFunctionListEntry* funcs, int n_funcs,
    const JSCFunctionListEntry* static_funcs, int n_static,
    JSCFunction* ctor_fn, const char* name, int length, int closable);

static inline int dyn_wtf8_has_surrogate(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i + 1 < n; i++)
        if ((unsigned char)s[i] == 0xED && (unsigned char)s[i + 1] >= 0xA0)
            return 1;
    return 0;
}

extern int (*dyn_sink_direct)(JSContext* ctx, JSValueConst sink, JSValueConst write_fn, const uint8_t* p, size_t n);
extern JSClassID dyn_sink_direct_cid;

static inline void* dyn_res_native(JSContext* ctx, JSValueConst this_val,
    JSClassID class_id)
{
    DynResource* r = dyn_res_get(ctx, this_val, class_id);
    return r ? r->native : NULL;
}

void dyn_res_class_common(JSContext* ctx, JSClassID class_id, JSValue proto);
int dyn_res_class_try(JSContext* ctx, JSClassID class_id, JSValue proto);
int dyn_register_target_class(JSContext* ctx, JSValueConst target, JSClassID* pid, const JSClassDef* def,
    const JSCFunctionListEntry* funcs, int n_funcs, JSCFunction* ctor_fn, int length, const char* name, int closable);
JSValue dyn_res_close_method(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);

void dyn_res_finalizer(JSRuntime* rt, JSValue val);
void* dyn_res_peek(JSValueConst val, JSClassID class_id);

int dyn_register_class(JSContext* ctx, JSModuleDef* m, JSClassID* pid,
    const JSClassDef* def,
    const JSCFunctionListEntry* proto_funcs, int n_funcs,
    JSCFunction* ctor_fn, const char* name);

int dyn_register_class_static(JSContext* ctx, JSModuleDef* m, JSClassID* pid,
    const JSClassDef* def,
    const JSCFunctionListEntry* proto_funcs, int n_funcs,
    const JSCFunctionListEntry* static_funcs, int n_static,
    JSCFunction* ctor_fn, const char* name);

const char* dyn_path_borrow(JSContext* ctx, JSValueConst v, const char* what,
    size_t* plen);
int dyn_value_is_path(JSValueConst v);

int js_nat_init_mmapds(JSContext* ctx);
int mds_roar_extract_u64_ids(JSContext* ctx, JSValueConst fv, uint64_t** out_ids, size_t* out_n);
int mds_bitset_extract_u64_ids(JSContext* ctx, JSValueConst fv, uint64_t** out_ids, size_t* out_n);
JSValue mds_ast_from_native(JSContext* ctx, uint32_t n, const uint32_t* parent, const uint16_t* kind,
    const uint32_t* order, const uint32_t* tok, const uint32_t* tok_end,
    const char* const* names, const size_t* name_len, uint32_t nkinds);
JSAtom dyn_registered_symbol(JSContext* ctx, const char* key);
#define DYN_HTTP_REQUEST_HOOK "dyna.http.request"
#define DYN_HTTP_REDIRECT_HOOK "dyna.http.redirect"
struct dyn_aio;
struct dyn_aio* dyn_net_reactor_acquire(JSContext* ctx);
void dyn_net_reactor_release(JSContext* ctx);
void dyn_net_reactor_weak_hold(void);
void dyn_net_reactor_hold(void);
void dyn_net_reactor_weak_drop(JSRuntime* rt);
JSValue dyn_net_throw_no_reactor(JSContext* ctx, const char* who);
void dyn_net_reactor_release_rt(JSRuntime* rt);
int dyn_net_on_drain(void (*fn)(void*), void* udata);
int dyn_net_on_tick(void (*fn)(void*), void* udata);
int dyn_net_on_reactor_free(void (*fn)(void));
int dyn_net_on_drain_notick(void (*fn)(void*), void* udata);
void dyn_net_off_drain(void* udata);
extern JSClassID dyn_sp_class_id;
JSValue dyn_sp_ctor(JSContext* ctx, JSValueConst new_target,
    int argc, JSValueConst* argv);
JSValue dyn_sp_constructor(JSContext* ctx);
int dyn_sp_install(JSContext* ctx, JSValueConst global_obj);
JSValue dyn_form_decode(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);
JSValue dyn_form_encode(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);
static inline int dyn_hm_ows(char c) { return c == ' ' || c == '\t'; }
int dyn_mp_ctl(const char* s, size_t n);
void dyn_hm_trim(const char* s, size_t* b, size_t* e);
size_t dyn_hm_next_elem(const char* s, size_t n, size_t i, size_t* end);
JSValue dyn_hm_ctype_parse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);
JSValue dyn_mp_parse(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);
JSValue dyn_mp_format(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv);
JSValue dyn_http_multipart_format(JSContext* ctx, JSValueConst parts);
JSValue dyn_http_multipart_parse(JSContext* ctx, JSValueConst ctype, JSValueConst body);
enum {
    NET_HK_TCP_CONNECT = 0,
    NET_HK_TCP_DATA,
    NET_HK_TCP_CLOSE,
    NET_HK_UDP_MESSAGE,
    NET_HK_TCP_DRAIN,
    NET_HK_DNS_QUERY,
    NET_HK_N
};
void dyn_net_handler_result(JSContext* ctx, JSValue r, int kind);
uint64_t dyn_net_handler_throw_count(void);
int dyn_idna_hostname_ok(const char* utf8, size_t n);
#ifdef CONFIG_NATIVE_MODULE_NET
int js_nat_init_net(JSContext* ctx);
int dyn_tcp_register(JSContext* ctx, JSModuleDef* m);
void dyn_tcp_add_exports(JSContext* ctx, JSModuleDef* m);
int dyn_ratelimit_register(JSContext* ctx, JSModuleDef* m);
void dyn_ratelimit_add_exports(JSContext* ctx, JSModuleDef* m);
#endif
#ifdef CONFIG_NATIVE_MODULE_NETIP
int js_nat_init_netip(JSContext* ctx);
int dyn_netip_register(JSContext* ctx, JSModuleDef* m);
int dyn_netip_add_exports(JSContext* ctx, JSModuleDef* m);
#endif
#ifdef CONFIG_NATIVE_MODULE_HTTP
int js_nat_init_http(JSContext* ctx);
int dyn_http_register(JSContext* ctx, JSModuleDef* m);
void dyn_http_add_exports(JSContext* ctx, JSModuleDef* m);
#endif
#ifdef CONFIG_NATIVE_MODULE_DNS
int js_nat_init_dns(JSContext* ctx);
int dyn_dns_register(JSContext* ctx, JSModuleDef* m);
void dyn_dns_add_exports(JSContext* ctx, JSModuleDef* m);
#endif
#ifdef CONFIG_NATIVE_MODULE_PROXY
int js_nat_init_proxy(JSContext* ctx);
int dyn_proxy_register(JSContext* ctx, JSModuleDef* m);
void dyn_proxy_add_exports(JSContext* ctx, JSModuleDef* m);
#endif
#ifdef CONFIG_NATIVE_MODULE_METRICS
int js_nat_init_metrics(JSContext* ctx);
int dyn_metrics_register(JSContext* ctx, JSModuleDef* m);
void dyn_metrics_add_exports(JSContext* ctx, JSModuleDef* m);
enum { DYN_MET_COUNTER,
    DYN_MET_GAUGE,
    DYN_MET_HISTOGRAM };
void dyn_metrics_c_record(int kind, const char* name, double value);
typedef struct {
    _Atomic uint32_t key;
} dyn_met_handle_t;
void dyn_metrics_c_record_h(dyn_met_handle_t* h, int kind, const char* name, double value);
char* dyn_metrics_c_scrape(size_t* out_len);
#endif
#ifdef CONFIG_NATIVE_MODULE_POSTGRES
int js_nat_init_postgres(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_MYSQL
int js_nat_init_mysql(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_GRPC
int js_nat_init_grpc(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_REDIS
int js_nat_init_redis(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_MQTT
int js_nat_init_mqtt(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_NATS
int js_nat_init_nats(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_OTEL
int js_nat_init_otel(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SMTP
int js_nat_init_smtp(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_IMAP
int js_nat_init_imap(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_S3
int js_nat_init_s3(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_POP3
int js_nat_init_pop3(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SMPP
int js_nat_init_smpp(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_WEBAUTHN
int js_nat_init_webauthn(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_FIDO
int js_nat_init_fido(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_FTP
int js_nat_init_ftp(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_WIREGUARD
int js_nat_init_wireguard(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SQL
int js_nat_init_sql(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_SQLITE) && defined(CONFIG_SQLITE)
int js_nat_init_sqlite(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ML
int js_nat_init_ml(JSContext* ctx);
int dyn_ml_csr_view(JSContext* ctx, JSValueConst v, size_t* rows, size_t* cols, size_t* nnz,
    const double** val, const uint32_t** col, const size_t** ptr);
#endif
#ifdef CONFIG_SDL3
int js_nat_init_sdl(JSContext* ctx);
int dyn_sdl_renderer_parts(JSContext* ctx, JSValueConst v, void** renderer, void** window);
int dyn_sdl_renderer_alive(JSValueConst v);
#endif
#ifdef CONFIG_RAYLIB
int js_nat_init_raylib(JSContext* ctx);
int dyn_raylib_target(JSContext* ctx, JSValueConst v, int* in_frame);
int dyn_raylib_texture_height(void);
int dyn_raylib_blend_mode(void);
int dyn_raylib_window_alive(JSValueConst v);
#endif
#ifdef CONFIG_UI
int js_nat_init_ui(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_COMPRESS
int js_nat_init_compress(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_RANDOM
int js_nat_init_random(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SIMD
int js_nat_init_simd(JSContext* ctx);
#endif
#if defined(CONFIG_IO_URING) && defined(__linux__)
int js_nat_init_uring(JSContext* ctx);
int dyn_uring_read_all(const char* path, char** out, size_t* outlen);
#endif
#ifdef CONFIG_NATIVE_MODULE_FILE
int js_nat_init_file(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_CRON
int js_nat_init_cron(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_JOBQUEUE) && defined(CONFIG_SQLITE)
int js_nat_init_jobqueue(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_FTS
int js_nat_init_fts(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_MESH
int js_nat_init_mesh(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_KV
int js_nat_init_kv(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SEMVER
int js_nat_init_semver(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_UNICODE
int js_nat_init_unicode(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ARGS
int js_nat_init_args(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_VEC
int js_nat_init_vec(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_NN
int js_nat_init_nn(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SVG
int js_nat_init_svg(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_BYTES
int js_nat_init_bytes(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_CRYPTO
int js_nat_init_hash(JSContext* ctx);
int js_nat_init_crypto(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_MATCHER
int js_nat_init_matcher(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ENCODING
int js_nat_init_encoding(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_TIME
int js_nat_init_time(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_MATHX
int js_nat_init_mathx(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_TS
int js_nat_init_ts(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_IMAGE
int js_nat_init_image(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_LEXPARSE
int js_nat_init_lexparse(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_AUDIO
int js_nat_init_audio(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_CANVAS
int js_nat_init_canvas(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_TRANSFORMER
int js_nat_init_transformer(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_PDF
int js_nat_init_pdf(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_CSV
int js_nat_init_csv(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_DATAFRAME
int js_nat_init_dataframe(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ARROW
int js_nat_init_arrow(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_PARQUET
int js_nat_init_parquet(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_UUID
int js_nat_init_uuid(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_OTP
int js_nat_init_otp(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_NLP
int js_nat_init_nlp(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_PROTOBUF
int js_nat_init_protobuf(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ASN1
int js_nat_init_asn1(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_DKIM) && defined(CONFIG_OPENSSL)
int js_nat_init_dkim(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_CONFIG
int js_nat_init_config(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_LOG
int js_nat_init_log(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_VM
int js_nat_init_vm(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_EMAIL
int js_nat_init_email(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_FFI
int js_nat_init_ffi(JSContext* ctx);
extern int dyn_ffi_allow_unsafe;
#endif
#ifdef CONFIG_NATIVE_MODULE_URL
int js_nat_init_url(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SSH
int js_nat_init_ssh(JSContext* ctx);
int js_nat_init_sftp(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_WEBRTC) && defined(CONFIG_TLS)
int js_nat_init_webrtc(JSContext* ctx);
void js_webrtc_install_globals(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_TERM
int js_nat_init_term(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_VALIDATE
int js_nat_init_validate(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_JSON
int js_nat_init_json(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SCHEMA
int js_nat_init_schema(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_XML
int js_nat_init_xml(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_YAML
int js_nat_init_yaml(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_DECIMAL
int js_nat_init_decimal(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_DOCDB
int js_nat_init_docdb(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_VSERIALIZE
int js_nat_init_vserialize(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_VSERIALIZE) || defined(CONFIG_NATIVE_MODULE_SCHEMA)
int dyn_value_hash64(JSContext* ctx, JSValueConst v, uint64_t* out);
#endif
#ifdef CONFIG_NATIVE_MODULE_HTML
int js_nat_init_html(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SYS
int js_nat_init_sys(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_PTY
int js_nat_init_pty(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_POSIX
int js_nat_init_posix(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_ASYNC
int js_nat_init_async(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_SCRAPE
int js_nat_init_scrape(JSContext* ctx);
#endif
#if defined(CONFIG_NATIVE_MODULE_LLM) && defined(CONFIG_NATIVE_MODULE_HTTP)
int js_nat_init_llm(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_BENCH
int js_nat_init_bench(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_TEST
int js_nat_init_test(JSContext* ctx);
#endif
#ifdef CONFIG_NATIVE_MODULE_OAUTH2
int js_nat_init_oauth2(JSContext* ctx);
#endif

int js_nat_init_all(JSContext* ctx);

#endif
const char* dyn_nat_cstring_nonul(JSContext* ctx, JSValueConst v, const char* what);
const char* dyn_nat_cstring_nonul_idl(JSContext* ctx, JSValueConst v, const char* what);
const char* dyn_nat_cstring_nonul_len(JSContext* ctx, size_t* len, JSValueConst v, const char* what);
int dyn_nat_to_port(JSContext* ctx, JSValueConst v, int64_t* port);
int dyn_nat_is_record(JSContext* ctx, JSValueConst v);
const char* dyn_nat_atom_key(JSContext* ctx, JSAtom atom);
int dyn_opts_strict(JSContext* ctx, JSValueConst opts, const char* const* keys, int nkeys);
int dyn_opt_bool(JSContext* ctx, JSValueConst opts, const char* name, const char* fn, int* out);
int dyn_opts_bag(JSContext* ctx, int argc, JSValueConst* argv, int idx, const char* const* keys, int nkeys, const char* fn);
JSValue dyn_res_async_dispose(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv);
JSValue dyn_bigint_to_number(JSContext* ctx, JSValue big);

#endif
