#include "dyna-nat.h"

#ifdef CONFIG_NATIVE_MODULES

#include "cutils.h"
#include "dyna-arg.h"
#include "dyna-class.h"
#include "core/ds/ds-mpmc-ring.h"
#include "core/dyn-meshk.h"
#include "core/dyn-prng.h"

#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MESH_MAX_NODES_CAP 65535u
#define MESH_INBOX_CAP 1024u
#define MESH_UDP_CAP 256u
#define MESH_MSG_MAX_BYTES 1280u
#define MESH_INBOX_INLINE 64u
#define MESH_SESS_BUCKS 32u
#define MESH_BATCH_OFFLOAD_THRESHOLD 8u
#define MESH_TRACK_COORD 4096u
#define MESH_TRACK_NODE 8192u

static JSClassID mesh_coord_class_id;
static JSClassID mesh_node_class_id;

typedef struct mesh_coord mesh_coord_t;
typedef struct mesh_node mesh_node_t;

typedef struct {
    uint32_t from_id;
    char from_name[MK_NAME_MAX + 1];
    uint8_t via_relay;
    uint8_t proto;
    uint16_t port;
    uint32_t len;
    uint8_t inl[MESH_INBOX_INLINE];
    /* non-NULL only when len > MESH_INBOX_INLINE; freed on recv or node free */
    uint8_t* data;
} mesh_inbox_msg_t;

typedef struct {
    uint32_t peer_id;
    rtc_addr dst;
    uint16_t len;
    uint8_t data[MK_DISCO_MAX];
} mesh_udp_ev_t;

typedef struct mesh_tx_sess {
    uint32_t peer_id;
    uint64_t epoch;
    _Atomic uint64_t next_seq;
    uint8_t src_fp[32];
    uint8_t dst_fp[32];
    uint8_t key[32];
    struct mesh_tx_sess* next;
} mesh_tx_sess_t;

typedef struct mesh_rx_sess {
    uint32_t peer_id;
    uint64_t epoch;
    _Atomic uint32_t refs;
    pthread_mutex_t win_mu;
    uint64_t top;
    uint64_t win;
    uint8_t src_fp[32];
    uint8_t dst_fp[32];
    uint8_t key[32];
    struct mesh_rx_sess* next;
} mesh_rx_sess_t;

typedef struct {
    rtc_addr ep;
    mesh_node_t* node;
    uint8_t used;
} mesh_ep_ent_t;

struct mesh_node {
    pthread_mutex_t mu;
    uint32_t refs;
    int closed;
    _Atomic int closed_flag;
    int rotating;
    size_t tracked;
    /* owned ref on coordinator; released in mesh_node_unref */
    mesh_coord_t* coord;
    mk_identity_t id;
    uint8_t fp[32];
    mk_session_t sess;
    mk_session_t coord_sess;
    uint32_t node_id;
    uint8_t ip4[4];
    uint8_t ip6[16];
    char name[MK_NAME_MAX + 1];
    char domain[MK_NAME_MAX + 1];
    char pub_b64[64];
    char fp_b64[64];
    char ip4_s[16];
    char ip6_s[48];
    mk_view_t* view;
    mk_names_t* names;
    mk_filter_t* filter;
    mk_nat_t* nat;
    mk_cursor_t cur;
    uint64_t clock_ms;
    dyn_ring_t* inbox_ring;
    _Atomic(dyn_ring_t*) udp_ring;
    _Atomic int capture_udp;
    mesh_tx_sess_t* tx_tab[MESH_SESS_BUCKS];
    mesh_rx_sess_t* rx_tab[MESH_SESS_BUCKS];
    _Atomic uint64_t stat_sent_direct;
    _Atomic uint64_t stat_sent_relay;
    _Atomic uint64_t stat_received;
    _Atomic uint64_t stat_pq_handshakes;
    _Atomic uint64_t stat_session_hits;
    _Atomic uint64_t stat_inbox_drops;
};

struct mesh_coord {
    pthread_mutex_t mu;
    uint32_t refs;
    int closed;
    int rotating;
    size_t tracked;
    mk_identity_t id;
    uint8_t fp[32];
    char pub_b64[64];
    char fp_b64[64];
    mk_coord_t* coord;
    mk_policy_t* policy;
    char domain[MK_NAME_MAX + 1];
    /* non-owning pointers to live attached nodes; cleared on node or coord close */
    mesh_node_t** nodes;
    size_t nnodes;
    size_t nodes_cap;
    mesh_node_t** slot_nodes;
    size_t slot_nodes_cap;
    mesh_ep_ent_t* ep_tab;
    size_t ep_cap;
    int ep_dirty;
};

static uint64_t mesh_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) == 0)
        return (uint64_t)ts.tv_sec * 1000u + (uint64_t)(ts.tv_nsec / 1000000);
    return 1000u;
}

static uint64_t mesh_os_u64(void)
{
    uint64_t v = 0;
    if (dyn_os_entropy(&v, sizeof v) != 0 || v == 0)
        v = mesh_now_ms() ^ UINT64_C(0x9e3779b97f4a7c15);
    return v;
}

static JSValue mesh_throw_err(JSContext* ctx, const char* prefix, const char* msg)
{
    char buf[256];
    JSValue err = JS_NewError(ctx);
    if (JS_IsException(err))
        return JS_EXCEPTION;
    snprintf(buf, sizeof buf, "%s: %s", prefix, msg && msg[0] ? msg : "failed");
    if (JS_DefinePropertyValueStr(ctx, err, "message", JS_NewString(ctx, buf), JS_PROP_WRITABLE | JS_PROP_CONFIGURABLE) < 0) {
        JS_FreeValue(ctx, err);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, err);
}

static JSValue mesh_promise_settle(JSContext* ctx, int is_reject, JSValue val)
{
    JSValue funcs[2], p, r;
    p = JS_NewPromiseCapability(ctx, funcs);
    if (!JS_IsException(p)) {
        r = JS_Call(ctx, funcs[is_reject ? 1 : 0], JS_UNDEFINED, 1, (JSValueConst*)&val);
        if (JS_IsException(r)) {
            JS_FreeValue(ctx, p);
            p = JS_EXCEPTION;
        }
        JS_FreeValue(ctx, r);
        JS_FreeValue(ctx, funcs[0]);
        JS_FreeValue(ctx, funcs[1]);
    }
    JS_FreeValue(ctx, val);
    return p;
}

static JSValue mesh_rejected(JSContext* ctx)
{
    JSValue e;
    if (JS_HasUncatchableException(ctx))
        return JS_EXCEPTION;
    e = JS_GetException(ctx);
    return mesh_promise_settle(ctx, 1, e);
}

static int mesh_b64_encode(const uint8_t* in, size_t n, char* out, size_t cap)
{
    static const char tbl[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    size_t need = ((n + 2) / 3) * 4;
    size_t i = 0, o = 0;
    if (cap < need + 1)
        return -1;
    while (i + 3 <= n) {
        uint32_t v = ((uint32_t)in[i] << 16) | ((uint32_t)in[i + 1] << 8) | in[i + 2];
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = tbl[(v >> 6) & 63];
        out[o++] = tbl[v & 63];
        i += 3;
    }
    if (i < n) {
        uint32_t v = (uint32_t)in[i] << 16;
        if (i + 1 < n)
            v |= (uint32_t)in[i + 1] << 8;
        out[o++] = tbl[(v >> 18) & 63];
        out[o++] = tbl[(v >> 12) & 63];
        out[o++] = (i + 1 < n) ? tbl[(v >> 6) & 63] : '=';
        out[o++] = '=';
    }
    out[o] = '\0';
    return (int)o;
}

static int mesh_b64_val(unsigned char c)
{
    if (c >= 'A' && c <= 'Z')
        return c - 'A';
    if (c >= 'a' && c <= 'z')
        return c - 'a' + 26;
    if (c >= '0' && c <= '9')
        return c - '0' + 52;
    if (c == '+')
        return 62;
    if (c == '/')
        return 63;
    return -1;
}

static int mesh_b64_decode32(const char* s, size_t n, uint8_t out[32])
{
    size_t i, o = 0;
    if (n != 44 || s[43] != '=')
        return -1;
    for (i = 0; i < 40; i += 4) {
        int a = mesh_b64_val((unsigned char)s[i]);
        int b = mesh_b64_val((unsigned char)s[i + 1]);
        int c = mesh_b64_val((unsigned char)s[i + 2]);
        int d = mesh_b64_val((unsigned char)s[i + 3]);
        if (a < 0 || b < 0 || c < 0 || d < 0)
            return -1;
        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        out[o++] = (uint8_t)(((b & 15) << 4) | (c >> 2));
        out[o++] = (uint8_t)(((c & 3) << 6) | d);
    }
    {
        int a = mesh_b64_val((unsigned char)s[40]);
        int b = mesh_b64_val((unsigned char)s[41]);
        int c = mesh_b64_val((unsigned char)s[42]);
        if (a < 0 || b < 0 || c < 0 || (c & 3) != 0)
            return -1;
        out[o++] = (uint8_t)((a << 2) | (b >> 4));
        out[o++] = (uint8_t)(((b & 15) << 4) | (c >> 2));
    }
    return o == 32 ? 0 : -1;
}

static void mesh_fmt_ip4(const uint8_t ip[4], char buf[16])
{
    snprintf(buf, 16, "%u.%u.%u.%u", ip[0], ip[1], ip[2], ip[3]);
}

static void mesh_fmt_ip6(const uint8_t ip[16], char buf[48])
{
    rtc_addr a;
    memset(&a, 0, sizeof a);
    a.fam = 6;
    memcpy(a.ip, ip, 16);
    if (!rtc_addr_fmt(&a, buf, 48))
        snprintf(buf, 48, "::");
}

static int mesh_parse_ep(const char* s, size_t n, rtc_addr* out)
{
    const char* colon = NULL;
    const char* host = s;
    size_t host_len = 0;
    uint32_t port = 0;
    size_t i;
    if (!s || n == 0 || memchr(s, 0, n))
        return -1;
    if (s[0] == '[') {
        const char* rb = memchr(s, ']', n);
        if (!rb || (size_t)(rb - s) + 2 >= n || rb[1] != ':')
            return -1;
        host = s + 1;
        host_len = (size_t)(rb - s - 1);
        colon = rb + 1;
    } else {
        for (i = n; i > 0; i--) {
            if (s[i - 1] == ':') {
                colon = s + i - 1;
                break;
            }
        }
        if (!colon || colon == s)
            return -1;
        host_len = (size_t)(colon - s);
    }
    {
        size_t plen = n - (size_t)(colon + 1 - s);
        if (plen == 0 || plen > 5)
            return -1;
        for (i = 0; i < plen; i++) {
            unsigned char ch = (unsigned char)colon[1 + i];
            if (ch < '0' || ch > '9')
                return -1;
            port = port * 10u + (uint32_t)(ch - '0');
        }
        if (port == 0 || port > 65535u)
            return -1;
    }
    return rtc_addr_parse(host, host_len, (uint16_t)port, out) == 0 ? 0 : -1;
}

static int mesh_fmt_ep(const rtc_addr* a, char* buf, size_t cap)
{
    char ipbuf[64];
    if (!a || (a->fam != 4 && a->fam != 6) || a->port == 0)
        return -1;
    if (!rtc_addr_fmt(a, ipbuf, sizeof ipbuf))
        return -1;
    if (a->fam == 6)
        snprintf(buf, cap, "[%s]:%u", ipbuf, (unsigned)a->port);
    else
        snprintf(buf, cap, "%s:%u", ipbuf, (unsigned)a->port);
    return 0;
}

static const char* mesh_nat_state_str(int st)
{
    if (st == MK_NAT_PROBING)
        return "probing";
    if (st == MK_NAT_DIRECT)
        return "direct";
    if (st == MK_NAT_RELAY)
        return "relay";
    return "none";
}

static int mesh_known_keys(JSContext* ctx, JSValueConst opts, const char* const* keys, const char* who)
{
    JSPropertyEnum* tab;
    uint32_t n, i;
    int rc = 0;
    if (JS_IsUndefined(opts))
        return 0;
    if (!JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, opts, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    for (i = 0; i < n && !rc; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        const char* k;
        size_t klen = 0;
        const char* const* want = keys;
        if (JS_IsException(av)) {
            rc = -1;
            break;
        }
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "%s: unknown symbol option", who);
            rc = -1;
            break;
        }
        k = JS_ToCStringLen(ctx, &klen, av);
        JS_FreeValue(ctx, av);
        if (!k) {
            rc = -1;
            break;
        }
        if (memchr(k, 0, klen)) {
            JS_FreeCString(ctx, k);
            JS_ThrowTypeError(ctx, "%s: option key must not contain NUL", who);
            rc = -1;
            break;
        }
        for (; *want; want++) {
            size_t wl = strlen(*want);
            if (wl == klen && memcmp(*want, k, klen) == 0)
                break;
        }
        if (!*want) {
            JS_ThrowTypeError(ctx, "%s: unknown option \"%.40s\"", who, k);
            rc = -1;
        }
        JS_FreeCString(ctx, k);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    return rc;
}

static int mesh_opt_str_nonul(JSContext* ctx, JSValueConst opts, const char* key, const char* who, char** out, int req)
{
    JSValue v;
    const char* s;
    size_t n = 0;
    char* copy;
    *out = NULL;
    if (JS_IsUndefined(opts)) {
        if (req) {
            JS_ThrowTypeError(ctx, "%s: %s is required", who, key);
            return -1;
        }
        return 0;
    }
    v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v)) {
        if (req) {
            JS_ThrowTypeError(ctx, "%s: %s is required", who, key);
            return -1;
        }
        return 0;
    }
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a string", who, key);
        return -1;
    }
    s = JS_ToCStringLen(ctx, &n, v);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        JS_ThrowTypeError(ctx, "%s: %s must not contain NUL", who, key);
        return -1;
    }
    copy = malloc(n + 1);
    if (!copy) {
        JS_FreeCString(ctx, s);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    memcpy(copy, s, n + 1);
    JS_FreeCString(ctx, s);
    *out = copy;
    return 0;
}

static int mesh_opt_u64(JSContext* ctx, JSValueConst opts, const char* key, const char* who, uint64_t lo, uint64_t hi, uint64_t* out)
{
    JSValue v;
    double d;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsNumber(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a number", who, key);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v)) {
        JS_FreeValue(ctx, v);
        return -1;
    }
    JS_FreeValue(ctx, v);
    if (!isfinite(d) || d != floor(d) || d < (double)lo || d > (double)hi) {
        JS_ThrowRangeError(ctx, "%s: %s out of range", who, key);
        return -1;
    }
    *out = (uint64_t)d;
    return 0;
}

static int mesh_opt_bool(JSContext* ctx, JSValueConst opts, const char* key, const char* who, int* out)
{
    JSValue v;
    if (JS_IsUndefined(opts))
        return 0;
    v = JS_GetPropertyStr(ctx, opts, key);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsBool(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", who, key);
        return -1;
    }
    *out = JS_ToBool(ctx, v);
    return 0;
}

static void mesh_strlist_free(char** list, size_t n)
{
    size_t i;
    if (!list)
        return;
    for (i = 0; i < n; i++)
        free(list[i]);
    free(list);
}

static int mesh_read_str_array(JSContext* ctx, JSValueConst arr, const char* who, size_t max_n, char*** out, size_t* out_n)
{
    int64_t len, i;
    char** list;
    int is_arr;
    *out = NULL;
    *out_n = 0;
    is_arr = JS_IsArray(ctx, arr);
    if (is_arr <= 0) {
        if (!is_arr)
            JS_ThrowTypeError(ctx, "%s: expected an array of strings", who);
        return -1;
    }
    if (dyn_js_len(ctx, arr, &len))
        return -1;
    if (len < 0 || (uint64_t)len > max_n) {
        JS_ThrowRangeError(ctx, "%s: array too large", who);
        return -1;
    }
    if (len == 0)
        return 0;
    list = calloc((size_t)len, sizeof *list);
    if (!list) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < len; i++) {
        JSValue el = JS_GetPropertyUint32(ctx, arr, (uint32_t)i);
        const char* s;
        size_t sl = 0;
        if (JS_IsException(el)) {
            mesh_strlist_free(list, (size_t)len);
            return -1;
        }
        if (!JS_IsString(el)) {
            JS_FreeValue(ctx, el);
            mesh_strlist_free(list, (size_t)len);
            JS_ThrowTypeError(ctx, "%s: array element must be a string", who);
            return -1;
        }
        s = JS_ToCStringLen(ctx, &sl, el);
        JS_FreeValue(ctx, el);
        if (!s) {
            mesh_strlist_free(list, (size_t)len);
            return -1;
        }
        if (memchr(s, 0, sl)) {
            JS_FreeCString(ctx, s);
            mesh_strlist_free(list, (size_t)len);
            JS_ThrowTypeError(ctx, "%s: string must not contain NUL", who);
            return -1;
        }
        list[i] = malloc(sl + 1);
        if (!list[i]) {
            JS_FreeCString(ctx, s);
            mesh_strlist_free(list, (size_t)len);
            JS_ThrowOutOfMemory(ctx);
            return -1;
        }
        memcpy(list[i], s, sl + 1);
        JS_FreeCString(ctx, s);
    }
    *out = list;
    *out_n = (size_t)len;
    return 0;
}

static int mesh_read_eps_array(JSContext* ctx, JSValueConst arr, const char* who, rtc_addr out[MK_MAX_EPS], unsigned* out_n)
{
    char** strs = NULL;
    size_t n = 0, i;
    *out_n = 0;
    if (mesh_read_str_array(ctx, arr, who, MK_MAX_EPS, &strs, &n))
        return -1;
    for (i = 0; i < n; i++) {
        if (mesh_parse_ep(strs[i], strlen(strs[i]), &out[i])) {
            mesh_strlist_free(strs, n);
            JS_ThrowTypeError(ctx, "%s: invalid endpoint", who);
            return -1;
        }
    }
    mesh_strlist_free(strs, n);
    *out_n = (unsigned)n;
    return 0;
}

typedef struct {
    char* name;
    char** members;
    size_t n;
} mesh_pol_kv_t;

typedef struct {
    char* name;
    char* cidr;
} mesh_pol_host_t;

typedef struct {
    char* proto;
    char** src;
    size_t nsrc;
    char** dst;
    size_t ndst;
} mesh_pol_rule_t;

typedef struct {
    mesh_pol_kv_t* groups;
    size_t ngroups;
    mesh_pol_kv_t* tag_owners;
    size_t ntag_owners;
    mesh_pol_host_t* hosts;
    size_t nhosts;
    mesh_pol_rule_t* rules;
    size_t nrules;
} mesh_pol_spec_t;

static void mesh_pol_spec_free(mesh_pol_spec_t* sp)
{
    size_t i;
    if (!sp)
        return;
    for (i = 0; i < sp->ngroups; i++) {
        free(sp->groups[i].name);
        mesh_strlist_free(sp->groups[i].members, sp->groups[i].n);
    }
    free(sp->groups);
    for (i = 0; i < sp->ntag_owners; i++) {
        free(sp->tag_owners[i].name);
        mesh_strlist_free(sp->tag_owners[i].members, sp->tag_owners[i].n);
    }
    free(sp->tag_owners);
    for (i = 0; i < sp->nhosts; i++) {
        free(sp->hosts[i].name);
        free(sp->hosts[i].cidr);
    }
    free(sp->hosts);
    for (i = 0; i < sp->nrules; i++) {
        free(sp->rules[i].proto);
        mesh_strlist_free(sp->rules[i].src, sp->rules[i].nsrc);
        mesh_strlist_free(sp->rules[i].dst, sp->rules[i].ndst);
    }
    free(sp->rules);
    memset(sp, 0, sizeof *sp);
}

static int mesh_read_kv_map(JSContext* ctx, JSValueConst obj, const char* who, mesh_pol_kv_t** out, size_t* out_n)
{
    JSPropertyEnum* tab;
    uint32_t n, i;
    mesh_pol_kv_t* arr;
    if (!JS_IsObject(obj) || JS_IsArray(ctx, obj) > 0) {
        JS_ThrowTypeError(ctx, "%s: expected an object map", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, obj, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    if (n == 0) {
        JS_FreePropertyEnum(ctx, tab, n);
        return 0;
    }
    arr = calloc(n, sizeof *arr);
    if (!arr) {
        JS_FreePropertyEnum(ctx, tab, n);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        JSValue v;
        const char* k;
        size_t kl = 0;
        if (JS_IsException(av))
            goto fail;
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "%s: symbol keys are not allowed", who);
            goto fail;
        }
        k = JS_ToCStringLen(ctx, &kl, av);
        JS_FreeValue(ctx, av);
        if (!k)
            goto fail;
        if (memchr(k, 0, kl)) {
            JS_FreeCString(ctx, k);
            JS_ThrowTypeError(ctx, "%s: key must not contain NUL", who);
            goto fail;
        }
        arr[i].name = malloc(kl + 1);
        if (!arr[i].name) {
            JS_FreeCString(ctx, k);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(arr[i].name, k, kl + 1);
        JS_FreeCString(ctx, k);
        v = JS_GetProperty(ctx, obj, tab[i].atom);
        if (JS_IsException(v))
            goto fail;
        if (mesh_read_str_array(ctx, v, who, MK_ACL_MAX_SEL, &arr[i].members, &arr[i].n)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        JS_FreeValue(ctx, v);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    *out = arr;
    *out_n = n;
    return 0;
fail:
    for (i = 0; i < n; i++) {
        free(arr[i].name);
        mesh_strlist_free(arr[i].members, arr[i].n);
    }
    free(arr);
    JS_FreePropertyEnum(ctx, tab, n);
    return -1;
}

static int mesh_read_hosts_map(JSContext* ctx, JSValueConst obj, const char* who, mesh_pol_host_t** out, size_t* out_n)
{
    JSPropertyEnum* tab;
    uint32_t n, i;
    mesh_pol_host_t* arr;
    if (!JS_IsObject(obj) || JS_IsArray(ctx, obj) > 0) {
        JS_ThrowTypeError(ctx, "%s: hosts must be an object", who);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &n, obj, JS_GPN_STRING_MASK | JS_GPN_SYMBOL_MASK | JS_GPN_ENUM_ONLY))
        return -1;
    if (n == 0) {
        JS_FreePropertyEnum(ctx, tab, n);
        return 0;
    }
    arr = calloc(n, sizeof *arr);
    if (!arr) {
        JS_FreePropertyEnum(ctx, tab, n);
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    for (i = 0; i < n; i++) {
        JSValue av = JS_AtomToValue(ctx, tab[i].atom);
        JSValue v;
        const char* k;
        const char* cv;
        size_t kl = 0, cl = 0;
        if (JS_IsException(av))
            goto fail;
        if (JS_IsSymbol(av)) {
            JS_FreeValue(ctx, av);
            JS_ThrowTypeError(ctx, "%s: symbol keys are not allowed", who);
            goto fail;
        }
        k = JS_ToCStringLen(ctx, &kl, av);
        JS_FreeValue(ctx, av);
        if (!k)
            goto fail;
        if (memchr(k, 0, kl)) {
            JS_FreeCString(ctx, k);
            JS_ThrowTypeError(ctx, "%s: host key must not contain NUL", who);
            goto fail;
        }
        arr[i].name = malloc(kl + 1);
        if (!arr[i].name) {
            JS_FreeCString(ctx, k);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(arr[i].name, k, kl + 1);
        JS_FreeCString(ctx, k);
        v = JS_GetProperty(ctx, obj, tab[i].atom);
        if (JS_IsException(v))
            goto fail;
        if (!JS_IsString(v)) {
            JS_FreeValue(ctx, v);
            JS_ThrowTypeError(ctx, "%s: host value must be a string", who);
            goto fail;
        }
        cv = JS_ToCStringLen(ctx, &cl, v);
        JS_FreeValue(ctx, v);
        if (!cv)
            goto fail;
        if (memchr(cv, 0, cl)) {
            JS_FreeCString(ctx, cv);
            JS_ThrowTypeError(ctx, "%s: host CIDR must not contain NUL", who);
            goto fail;
        }
        arr[i].cidr = malloc(cl + 1);
        if (!arr[i].cidr) {
            JS_FreeCString(ctx, cv);
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(arr[i].cidr, cv, cl + 1);
        JS_FreeCString(ctx, cv);
    }
    JS_FreePropertyEnum(ctx, tab, n);
    *out = arr;
    *out_n = n;
    return 0;
fail:
    for (i = 0; i < n; i++) {
        free(arr[i].name);
        free(arr[i].cidr);
    }
    free(arr);
    JS_FreePropertyEnum(ctx, tab, n);
    return -1;
}

static int mesh_snapshot_policy(JSContext* ctx, JSValueConst pol, const char* who, mesh_pol_spec_t* out)
{
    static const char* const pol_keys[] = { "groups", "tagOwners", "hosts", "rules", NULL };
    static const char* const rule_keys[] = { "proto", "src", "dst", NULL };
    JSValue v;
    memset(out, 0, sizeof *out);
    if (!JS_IsObject(pol) || JS_IsArray(ctx, pol) > 0) {
        JS_ThrowTypeError(ctx, "%s: policy must be an object", who);
        return -1;
    }
    if (mesh_known_keys(ctx, pol, pol_keys, who))
        return -1;
    v = JS_GetPropertyStr(ctx, pol, "groups");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        if (mesh_read_kv_map(ctx, v, who, &out->groups, &out->ngroups)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, pol, "tagOwners");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        if (mesh_read_kv_map(ctx, v, who, &out->tag_owners, &out->ntag_owners)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, pol, "hosts");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        if (mesh_read_hosts_map(ctx, v, who, &out->hosts, &out->nhosts)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
    }
    JS_FreeValue(ctx, v);
    v = JS_GetPropertyStr(ctx, pol, "rules");
    if (JS_IsException(v))
        goto fail;
    if (!JS_IsUndefined(v)) {
        int64_t rlen, i;
        int is_arr = JS_IsArray(ctx, v);
        if (is_arr <= 0) {
            JS_FreeValue(ctx, v);
            if (!is_arr)
                JS_ThrowTypeError(ctx, "%s: rules must be an array", who);
            goto fail;
        }
        if (dyn_js_len(ctx, v, &rlen)) {
            JS_FreeValue(ctx, v);
            goto fail;
        }
        if (rlen < 0 || (uint64_t)rlen > MK_ACL_MAX_RULES) {
            JS_FreeValue(ctx, v);
            JS_ThrowRangeError(ctx, "%s: too many rules", who);
            goto fail;
        }
        if (rlen > 0) {
            out->rules = calloc((size_t)rlen, sizeof *out->rules);
            if (!out->rules) {
                JS_FreeValue(ctx, v);
                JS_ThrowOutOfMemory(ctx);
                goto fail;
            }
            out->nrules = (size_t)rlen;
            for (i = 0; i < rlen; i++) {
                JSValue r = JS_GetPropertyUint32(ctx, v, (uint32_t)i);
                JSValue sv, dv;
                if (JS_IsException(r)) {
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                if (!JS_IsObject(r) || JS_IsArray(ctx, r) > 0) {
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    JS_ThrowTypeError(ctx, "%s: rule must be an object", who);
                    goto fail;
                }
                if (mesh_known_keys(ctx, r, rule_keys, who)
                    || mesh_opt_str_nonul(ctx, r, "proto", who, &out->rules[i].proto, 0)) {
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                sv = JS_GetPropertyStr(ctx, r, "src");
                if (JS_IsException(sv)) {
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                if (mesh_read_str_array(ctx, sv, who, MK_ACL_MAX_SEL, &out->rules[i].src, &out->rules[i].nsrc)) {
                    JS_FreeValue(ctx, sv);
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                JS_FreeValue(ctx, sv);
                dv = JS_GetPropertyStr(ctx, r, "dst");
                if (JS_IsException(dv)) {
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                if (mesh_read_str_array(ctx, dv, who, MK_ACL_MAX_SEL, &out->rules[i].dst, &out->rules[i].ndst)) {
                    JS_FreeValue(ctx, dv);
                    JS_FreeValue(ctx, r);
                    JS_FreeValue(ctx, v);
                    goto fail;
                }
                JS_FreeValue(ctx, dv);
                JS_FreeValue(ctx, r);
            }
        }
    }
    JS_FreeValue(ctx, v);
    return 0;
fail:
    mesh_pol_spec_free(out);
    return -1;
}

static int mesh_compile_policy(const mesh_pol_spec_t* sp, mk_policy_t** out, char errmsg[160])
{
    mk_policy_t* p = mk_policy_new();
    size_t i;
    int rc = 0;
    *out = NULL;
    errmsg[0] = '\0';
    if (!p)
        return MK_E_NOMEM;
    for (i = 0; i < sp->ngroups && !rc; i++)
        rc = mk_policy_group(p, sp->groups[i].name, (const char* const*)sp->groups[i].members, sp->groups[i].n);
    for (i = 0; i < sp->ntag_owners && !rc; i++)
        rc = mk_policy_tag_owner(p, sp->tag_owners[i].name, (const char* const*)sp->tag_owners[i].members, sp->tag_owners[i].n);
    for (i = 0; i < sp->nhosts && !rc; i++)
        rc = mk_policy_host(p, sp->hosts[i].name, sp->hosts[i].cidr);
    for (i = 0; i < sp->nrules && !rc; i++) {
        const char* proto = sp->rules[i].proto ? sp->rules[i].proto : "any";
        rc = mk_policy_rule(p, proto, (const char* const*)sp->rules[i].src, sp->rules[i].nsrc,
            (const char* const*)sp->rules[i].dst, sp->rules[i].ndst);
    }
    if (!rc)
        rc = mk_policy_prepare(p);
    if (rc) {
        const char* em = mk_policy_errmsg(p);
        snprintf(errmsg, 160, "%s", em && em[0] ? em : "invalid policy");
        mk_policy_free(p);
        return rc;
    }
    *out = p;
    return 0;
}

static void rx_sess_unref(mesh_rx_sess_t* s)
{
    if (!s)
        return;
    if (atomic_fetch_sub_explicit(&s->refs, 1, memory_order_acq_rel) != 1)
        return;
    mk_wipe(s->key, sizeof s->key);
    pthread_mutex_destroy(&s->win_mu);
    free(s);
}

static void mesh_node_clear_sessions_locked(mesh_node_t* n)
{
    size_t i;
    for (i = 0; i < MESH_SESS_BUCKS; i++) {
        mesh_tx_sess_t* tx = n->tx_tab[i];
        mesh_rx_sess_t* rx = n->rx_tab[i];
        n->tx_tab[i] = NULL;
        n->rx_tab[i] = NULL;
        while (tx) {
            mesh_tx_sess_t* nx = tx->next;
            mk_wipe(tx->key, sizeof tx->key);
            free(tx);
            tx = nx;
        }
        while (rx) {
            mesh_rx_sess_t* nx = rx->next;
            rx_sess_unref(rx);
            rx = nx;
        }
    }
}

static void mesh_node_update_cached(mesh_node_t* n)
{
    mk_keys_fp(&n->id.pub, n->fp);
    (void)mesh_b64_encode(n->id.pub.x_pub, 32, n->pub_b64, sizeof n->pub_b64);
    (void)mesh_b64_encode(n->fp, 32, n->fp_b64, sizeof n->fp_b64);
    mesh_fmt_ip4(n->ip4, n->ip4_s);
    mesh_fmt_ip6(n->ip6, n->ip6_s);
}

static void mesh_coord_update_cached(mesh_coord_t* c)
{
    mk_keys_fp(&c->id.pub, c->fp);
    (void)mesh_b64_encode(c->id.pub.x_pub, 32, c->pub_b64, sizeof c->pub_b64);
    (void)mesh_b64_encode(c->fp, 32, c->fp_b64, sizeof c->fp_b64);
}

static uint64_t mesh_ep_hash(const rtc_addr* a)
{
    uint64_t h = ((uint64_t)a->fam << 16) | (uint64_t)a->port;
    uint64_t w0 = 0, w1 = 0;
    memcpy(&w0, a->ip, 8);
    memcpy(&w1, a->ip + 8, 8);
    h ^= w0 * UINT64_C(0x9e3779b97f4a7c15) ^ (w1 * UINT64_C(0xbf58476d1ce4e5b9));
    h = (h ^ (h >> 30)) * UINT64_C(0xbf58476d1ce4e5b9);
    h = (h ^ (h >> 27)) * UINT64_C(0x94d049bb133111eb);
    return h ^ (h >> 31);
}

static void mesh_coord_rebuild_ep_tab_locked(mesh_coord_t* c)
{
    size_t i, cap = 32, total = 0;
    mesh_ep_ent_t* tab;
    c->ep_dirty = 0;
    for (i = 0; i < c->nnodes; i++) {
        rtc_addr eps[MK_MAX_EPS];
        if (!c->nodes[i]->closed)
            total += mk_nat_local_eps(c->nodes[i]->nat, eps);
    }
    if (total == 0) {
        free(c->ep_tab);
        c->ep_tab = NULL;
        c->ep_cap = 0;
        return;
    }
    while (cap < total * 2u + 4u)
        cap <<= 1;
    tab = calloc(cap, sizeof *tab);
    if (!tab)
        return;
    for (i = 0; i < c->nnodes; i++) {
        mesh_node_t* nd = c->nodes[i];
        rtc_addr eps[MK_MAX_EPS];
        unsigned nep, j;
        if (!nd || nd->closed)
            continue;
        nep = mk_nat_local_eps(nd->nat, eps);
        for (j = 0; j < nep; j++) {
            size_t slot = (size_t)mesh_ep_hash(&eps[j]) & (cap - 1u);
            while (tab[slot].used) {
                if (rtc_addr_eq(&tab[slot].ep, &eps[j]))
                    break;
                slot = (slot + 1u) & (cap - 1u);
            }
            if (!tab[slot].used) {
                tab[slot].ep = eps[j];
                tab[slot].node = nd;
                tab[slot].used = 1;
            }
        }
    }
    free(c->ep_tab);
    c->ep_tab = tab;
    c->ep_cap = cap;
}

static mesh_node_t* mesh_coord_find_node_locked(mesh_coord_t* c, uint32_t node_id)
{
    uint32_t slot = (node_id & 0xFFFFFFu);
    if (slot == 0)
        return NULL;
    slot--;
    if (slot < c->slot_nodes_cap) {
        mesh_node_t* nd = c->slot_nodes[slot];
        if (nd && nd->node_id == node_id && !nd->closed)
            return nd;
    }
    return NULL;
}

static int mesh_coord_set_slot_locked(mesh_coord_t* c, uint32_t node_id, mesh_node_t* nd)
{
    uint32_t slot = (node_id & 0xFFFFFFu);
    if (slot == 0)
        return 0;
    slot--;
    if (slot >= c->slot_nodes_cap) {
        size_t ncap = c->slot_nodes_cap ? c->slot_nodes_cap : 64u;
        mesh_node_t** nl;
        while (ncap <= slot)
            ncap *= 2u;
        nl = realloc(c->slot_nodes, ncap * sizeof *nl);
        if (!nl)
            return -1;
        memset(nl + c->slot_nodes_cap, 0, (ncap - c->slot_nodes_cap) * sizeof *nl);
        c->slot_nodes = nl;
        c->slot_nodes_cap = ncap;
    }
    c->slot_nodes[slot] = nd;
    return 0;
}

static dyn_ring_t* mesh_ensure_udp_ring(mesh_node_t* n)
{
    dyn_ring_t* r = atomic_load_explicit(&n->udp_ring, memory_order_acquire);
    dyn_ring_t* created;
    if (r)
        return r;
    created = dyn_ring_new(sizeof(mesh_udp_ev_t), MESH_UDP_CAP);
    if (!created)
        return NULL;
    if (atomic_compare_exchange_strong_explicit(&n->udp_ring, &r, created,
            memory_order_acq_rel, memory_order_acquire))
        return created;
    dyn_ring_free(created);
    return r;
}

static void mesh_coord_unref(mesh_coord_t* c)
{
    int last;
    if (!c)
        return;
    pthread_mutex_lock(&c->mu);
    last = (--c->refs == 0);
    pthread_mutex_unlock(&c->mu);
    if (!last)
        return;
    if (c->tracked)
        dyn_nat_untrack(c->tracked);
    mk_identity_wipe(&c->id);
    mk_coord_free(c->coord);
    mk_policy_free(c->policy);
    free(c->nodes);
    free(c->slot_nodes);
    free(c->ep_tab);
    pthread_mutex_destroy(&c->mu);
    free(c);
}

static void mesh_coord_ref(mesh_coord_t* c)
{
    pthread_mutex_lock(&c->mu);
    c->refs++;
    pthread_mutex_unlock(&c->mu);
}

static void mesh_node_unref(mesh_node_t* n)
{
    int last;
    dyn_ring_t* ur;
    if (!n)
        return;
    pthread_mutex_lock(&n->mu);
    last = (--n->refs == 0);
    pthread_mutex_unlock(&n->mu);
    if (!last)
        return;
    if (n->inbox_ring) {
        mesh_inbox_msg_t m;
        while (dyn_ring_try_pop(n->inbox_ring, &m) == 0) {
            if (m.data) {
                dyn_nat_untrack(m.len);
                free(m.data);
            }
        }
        dyn_ring_free(n->inbox_ring);
    }
    ur = atomic_load_explicit(&n->udp_ring, memory_order_relaxed);
    if (ur)
        dyn_ring_free(ur);
    mesh_node_clear_sessions_locked(n);
    if (n->tracked)
        dyn_nat_untrack(n->tracked);
    mk_identity_wipe(&n->id);
    mk_session_wipe(&n->sess);
    mk_session_wipe(&n->coord_sess);
    mk_view_free(n->view);
    mk_names_free(n->names);
    mk_filter_free(n->filter);
    mk_nat_free(n->nat);
    mesh_coord_unref(n->coord);
    pthread_mutex_destroy(&n->mu);
    free(n);
}

static void mesh_node_ref(mesh_node_t* n)
{
    pthread_mutex_lock(&n->mu);
    n->refs++;
    pthread_mutex_unlock(&n->mu);
}

static void mesh_coord_detach_node_locked(mesh_coord_t* c, mesh_node_t* n)
{
    size_t i;
    uint32_t slot = n->node_id & 0xFFFFFFu;
    if (slot > 0 && (slot - 1u) < c->slot_nodes_cap && c->slot_nodes[slot - 1u] == n)
        c->slot_nodes[slot - 1u] = NULL;
    c->ep_dirty = 1;
    for (i = 0; i < c->nnodes; i++) {
        if (c->nodes[i] == n) {
            c->nodes[i] = c->nodes[c->nnodes - 1];
            c->nnodes--;
            return;
        }
    }
}

static void mesh_node_view_cb(void* ud, int ev, const mk_peer_t* old, const mk_peer_t* cur)
{
    mesh_node_t* n = ud;
    (void)old;
    if (ev == MK_V_ADD || ev == MK_V_CHANGE) {
        if (cur) {
            (void)mk_names_set(n->names, cur->id, cur->name, cur->ip4, cur->ip6);
            (void)mk_nat_peer_set(n->nat, cur->id, cur->pub, cur->ep, cur->nep, n->clock_ms);
        }
    } else if (ev == MK_V_REMOVE && old) {
        (void)mk_names_del(n->names, old->id);
        (void)mk_nat_peer_del(n->nat, old->id);
    }
}

// Routes in-process disco UDP probes via O(1) endpoint hash table.
static void mesh_node_nat_emit(void* ud, const mk_nat_ev_t* ev)
{
    mesh_node_t* src = ud;
    mesh_coord_t* c;
    rtc_addr my_eps[MK_MAX_EPS];
    unsigned my_nep;
    mesh_node_t* matched = NULL;
    if (!ev || ev->kind != MK_NAT_EV_SEND_UDP || !src || !src->coord)
        return;
    c = src->coord;
    if (c->ep_dirty)
        mesh_coord_rebuild_ep_tab_locked(c);
    my_nep = mk_nat_local_eps(src->nat, my_eps);
    if (c->ep_tab && c->ep_cap && my_nep > 0) {
        size_t slot = (size_t)mesh_ep_hash(&ev->dst) & (c->ep_cap - 1u);
        while (c->ep_tab[slot].used) {
            if (rtc_addr_eq(&c->ep_tab[slot].ep, &ev->dst)) {
                mesh_node_t* dst = c->ep_tab[slot].node;
                if (dst && dst != src && !dst->closed)
                    matched = dst;
                break;
            }
            slot = (slot + 1u) & (c->ep_cap - 1u);
        }
    }
    if (atomic_load_explicit(&src->capture_udp, memory_order_relaxed) || !matched) {
        if (ev->pkt && ev->pkt_n > 0 && ev->pkt_n <= MK_DISCO_MAX) {
            dyn_ring_t* ur = mesh_ensure_udp_ring(src);
            if (ur) {
                mesh_udp_ev_t pkt;
                pkt.peer_id = ev->peer_id;
                pkt.dst = ev->dst;
                pkt.len = (uint16_t)ev->pkt_n;
                memcpy(pkt.data, ev->pkt, ev->pkt_n);
                (void)dyn_ring_try_push(ur, &pkt);
            }
        }
    }
    if (matched)
        (void)mk_nat_on_udp(matched->nat, &my_eps[0], ev->pkt, ev->pkt_n, src->clock_ms);
}

static int mesh_sync_node_locked(mesh_coord_t* c, mesh_node_t* n)
{
    uint8_t buf[MK_MSG_MAX];
    int rc;
    if (c->closed || n->closed)
        return 0;
    for (;;) {
        rc = mk_coord_netmap(c->coord, n->node_id, &n->cur, buf, sizeof buf);
        if (rc < 0)
            return rc;
        if (rc == 0)
            break;
        if (mk_view_apply(n->view, buf, (size_t)rc) != MK_E_OK)
            return MK_E_FORMAT;
    }
    rc = mk_coord_filter_msg(c->coord, n->node_id, buf, sizeof buf);
    if (rc > 0) {
        mk_filter_msg_t fm;
        mk_filter_t* nf = NULL;
        if (mk_dec_filter(buf, (size_t)rc, &fm) == MK_E_OK && mk_filter_decode(fm.blob, fm.blob_n, &nf) == MK_E_OK) {
            mk_filter_free(n->filter);
            n->filter = nf;
        }
    }
    return 0;
}

static void mesh_sync_all_locked(mesh_coord_t* c)
{
    size_t i;
    for (i = 0; i < c->nnodes; i++)
        (void)mesh_sync_node_locked(c, c->nodes[i]);
}

static void mesh_coord_dispose(void* native)
{
    mesh_coord_t* c = native;
    if (!c)
        return;
    pthread_mutex_lock(&c->mu);
    c->closed = 1;
    c->nnodes = 0;
    if (c->slot_nodes && c->slot_nodes_cap)
        memset(c->slot_nodes, 0, c->slot_nodes_cap * sizeof *c->slot_nodes);
    c->ep_dirty = 1;
    pthread_mutex_unlock(&c->mu);
    mesh_coord_unref(c);
}

static void mesh_node_dispose(void* native)
{
    mesh_node_t* n = native;
    mesh_coord_t* c;
    if (!n)
        return;
    c = n->coord;
    if (c) {
        pthread_mutex_lock(&c->mu);
        pthread_mutex_lock(&n->mu);
        n->closed = 1;
        atomic_store_explicit(&n->closed_flag, 1, memory_order_release);
        pthread_mutex_unlock(&n->mu);
        mesh_coord_detach_node_locked(c, n);
        if (!c->closed && n->node_id)
            (void)mk_coord_set_online(c->coord, n->node_id, 0, mesh_now_ms());
        pthread_mutex_unlock(&c->mu);
    } else {
        pthread_mutex_lock(&n->mu);
        n->closed = 1;
        atomic_store_explicit(&n->closed_flag, 1, memory_order_release);
        pthread_mutex_unlock(&n->mu);
    }
    mesh_node_unref(n);
}

static const JSClassDef mesh_coord_class = {
    "MeshCoordinator",
    .finalizer = dyn_res_finalizer,
};

static const JSClassDef mesh_node_class = {
    "MeshNode",
    .finalizer = dyn_res_finalizer,
};

static JSValue mesh_peer_to_js(JSContext* ctx, const mk_peer_t* p, const mk_nat_status_t* st)
{
    JSValue obj, tags, eps;
    char ip4[16], ip6[48], b64[64];
    unsigned i;
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    mesh_fmt_ip4(p->ip4, ip4);
    mesh_fmt_ip6(p->ip6, ip6);
    if (JS_DefinePropertyValueStr(ctx, obj, "id", JS_NewUint32(ctx, p->id), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "name", JS_NewStringLen(ctx, p->name, p->name_n), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "user", JS_NewStringLen(ctx, p->user, p->user_n), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "ipv4", JS_NewString(ctx, ip4), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "ipv6", JS_NewString(ctx, ip6), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "online", JS_NewBool(ctx, (p->flags & MK_PF_ONLINE) != 0), JS_PROP_C_W_E) < 0)
        goto fail;
    (void)mesh_b64_encode(p->pub, 32, b64, sizeof b64);
    if (JS_DefinePropertyValueStr(ctx, obj, "publicKey", JS_NewString(ctx, b64), JS_PROP_C_W_E) < 0)
        goto fail;
    (void)mesh_b64_encode(p->fp, 32, b64, sizeof b64);
    if (JS_DefinePropertyValueStr(ctx, obj, "fingerprint", JS_NewString(ctx, b64), JS_PROP_C_W_E) < 0)
        goto fail;
    tags = JS_NewArray(ctx);
    if (JS_IsException(tags))
        goto fail;
    for (i = 0; i < p->ntags; i++) {
        if (JS_DefinePropertyValueUint32(ctx, tags, i, JS_NewString(ctx, p->tag[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, tags);
            goto fail;
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "tags", tags, JS_PROP_C_W_E) < 0)
        goto fail;
    eps = JS_NewArray(ctx);
    if (JS_IsException(eps))
        goto fail;
    for (i = 0; i < p->nep; i++) {
        char epbuf[80];
        if (mesh_fmt_ep(&p->ep[i], epbuf, sizeof epbuf) == 0) {
            if (JS_DefinePropertyValueUint32(ctx, eps, i, JS_NewString(ctx, epbuf), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(ctx, eps);
                goto fail;
            }
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "endpoints", eps, JS_PROP_C_W_E) < 0)
        goto fail;
    {
        const char* pstr = st ? mesh_nat_state_str(st->state) : "none";
        JSValue best = JS_NULL;
        if (JS_DefinePropertyValueStr(ctx, obj, "path", JS_NewString(ctx, pstr), JS_PROP_C_W_E) < 0)
            goto fail;
        if (st && st->state == MK_NAT_DIRECT) {
            char epbuf[80];
            if (mesh_fmt_ep(&st->best_ep, epbuf, sizeof epbuf) == 0) {
                best = JS_NewString(ctx, epbuf);
                if (JS_IsException(best))
                    goto fail;
            }
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "bestEndpoint", best, JS_PROP_C_W_E) < 0)
            goto fail;
    }
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

typedef struct {
    char* domain;
    uint32_t max_nodes;
    uint64_t ephemeral_ms;
    uint64_t key_ttl_ms;
    int has_policy;
    mesh_pol_spec_t pol_spec;
    mesh_coord_t* coord;
    int rc;
    char errmsg[160];
} mesh_coord_create_job_t;

static void mesh_coord_create_job_free(mesh_coord_create_job_t* j)
{
    if (!j)
        return;
    free(j->domain);
    mesh_pol_spec_free(&j->pol_spec);
    mesh_coord_unref(j->coord);
    free(j);
}

static int mesh_coord_create_work(mesh_coord_create_job_t* j)
{
    mesh_coord_t* c;
    mk_coord_cfg_t cfg;
    mk_policy_t* pol = NULL;
    if (dyn_nat_track(MESH_TRACK_COORD)) {
        j->rc = MK_E_NOMEM;
        return -1;
    }
    c = calloc(1, sizeof *c);
    if (!c) {
        dyn_nat_untrack(MESH_TRACK_COORD);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    if (pthread_mutex_init(&c->mu, NULL) != 0) {
        free(c);
        dyn_nat_untrack(MESH_TRACK_COORD);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    c->refs = 1;
    c->tracked = MESH_TRACK_COORD;
    if (mk_identity_new(&c->id) != MK_E_OK) {
        snprintf(j->errmsg, sizeof j->errmsg, "hybrid identity generation failed");
        j->rc = MK_E_STATE;
        mesh_coord_unref(c);
        return -1;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.domain = j->domain;
    cfg.max_nodes = j->max_nodes;
    cfg.ephemeral_ms = j->ephemeral_ms;
    cfg.key_ttl_ms = j->key_ttl_ms;
    cfg.seed = mesh_os_u64();
    c->coord = mk_coord_new(&cfg);
    if (!c->coord) {
        snprintf(j->errmsg, sizeof j->errmsg, "invalid coordinator configuration");
        j->rc = MK_E_FORMAT;
        mesh_coord_unref(c);
        return -1;
    }
    snprintf(c->domain, sizeof c->domain, "%s", j->domain);
    mesh_coord_update_cached(c);
    if (j->has_policy) {
        int prc = mesh_compile_policy(&j->pol_spec, &pol, j->errmsg);
        if (prc) {
            j->rc = prc;
            mesh_coord_unref(c);
            return -1;
        }
        if (mk_coord_set_policy(c->coord, pol) != MK_E_OK) {
            mk_policy_free(pol);
            snprintf(j->errmsg, sizeof j->errmsg, "failed to install policy");
            j->rc = MK_E_STATE;
            mesh_coord_unref(c);
            return -1;
        }
        c->policy = pol;
    }
    j->coord = c;
    j->rc = 0;
    return 0;
}

static JSValue mesh_coord_create_entry(JSContext* ctx, void* arg)
{
    mesh_coord_create_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_coord_create_work(j));
    if (j->rc == MK_E_NOMEM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->rc) {
        r = JS_ThrowTypeError(ctx, "MeshCoordinator.create: %s", j->errmsg[0] ? j->errmsg : "failed");
    } else {
        r = dyn_res_wrap(ctx, JS_UNDEFINED, mesh_coord_class_id, j->coord, mesh_coord_dispose);
        j->coord = NULL;
    }
    mesh_coord_create_job_free(j);
    return r;
}

static JSValue mesh_coord_create(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "domain", "maxNodes", "ephemeralMs", "keyTtlMs", "policy", NULL };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    mesh_coord_create_job_t* j;
    uint64_t max_nodes = 1024;
    uint64_t eph_ms = 300000;
    uint64_t ttl_ms = 0;
    JSValue pv = JS_UNDEFINED;
    (void)this_val;
    if (mesh_known_keys(ctx, opts, keys, "MeshCoordinator.create"))
        return mesh_rejected(ctx);
    j = calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    if (mesh_opt_str_nonul(ctx, opts, "domain", "MeshCoordinator.create", &j->domain, 0)
        || mesh_opt_u64(ctx, opts, "maxNodes", "MeshCoordinator.create", 1, MESH_MAX_NODES_CAP, &max_nodes)
        || mesh_opt_u64(ctx, opts, "ephemeralMs", "MeshCoordinator.create", 0, (uint64_t)1 << 40, &eph_ms)
        || mesh_opt_u64(ctx, opts, "keyTtlMs", "MeshCoordinator.create", 0, (uint64_t)1 << 40, &ttl_ms)) {
        mesh_coord_create_job_free(j);
        return mesh_rejected(ctx);
    }
    if (!j->domain) {
        j->domain = strdup("mesh.internal");
        if (!j->domain) {
            mesh_coord_create_job_free(j);
            JS_ThrowOutOfMemory(ctx);
            return mesh_rejected(ctx);
        }
    }
    if (!mk_domain_ok(j->domain)) {
        mesh_coord_create_job_free(j);
        JS_ThrowTypeError(ctx, "MeshCoordinator.create: invalid domain");
        return mesh_rejected(ctx);
    }
    j->max_nodes = (uint32_t)max_nodes;
    j->ephemeral_ms = eph_ms;
    j->key_ttl_ms = ttl_ms;
    if (!JS_IsUndefined(opts)) {
        pv = JS_GetPropertyStr(ctx, opts, "policy");
        if (JS_IsException(pv)) {
            mesh_coord_create_job_free(j);
            return mesh_rejected(ctx);
        }
        if (!JS_IsUndefined(pv)) {
            if (mesh_snapshot_policy(ctx, pv, "MeshCoordinator.create", &j->pol_spec)) {
                JS_FreeValue(ctx, pv);
                mesh_coord_create_job_free(j);
                return mesh_rejected(ctx);
            }
            j->has_policy = 1;
        }
        JS_FreeValue(ctx, pv);
    }
    {
        JSValue p = dyn_fiber_start(ctx, mesh_coord_create_entry, j);
        if (JS_IsException(p))
            mesh_coord_create_job_free(j);
        return p;
    }
}

static mesh_coord_t* mesh_coord_this(JSContext* ctx, JSValueConst this_val)
{
    return dyn_res_native(ctx, this_val, mesh_coord_class_id);
}

static JSValue mesh_coord_create_authkey(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "user", "tags", "reusable", "ephemeral", "expiresMs", NULL };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    DynResource* res = dyn_res_get(ctx, this_val, mesh_coord_class_id);
    mesh_coord_t* c;
    char* user = NULL;
    char** tags = NULL;
    size_t ntags = 0;
    int reusable = 0, ephemeral = 0;
    uint64_t expires_ms = 0;
    uint8_t raw[32];
    char b64[64];
    int rc;
    if (!res)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (JS_IsUndefined(opts) || !JS_IsObject(opts))
        return JS_ThrowTypeError(ctx, "MeshCoordinator.createAuthKey: options object is required");
    if (mesh_known_keys(ctx, opts, keys, "MeshCoordinator.createAuthKey")
        || mesh_opt_str_nonul(ctx, opts, "user", "MeshCoordinator.createAuthKey", &user, 1)
        || mesh_opt_bool(ctx, opts, "reusable", "MeshCoordinator.createAuthKey", &reusable)
        || mesh_opt_bool(ctx, opts, "ephemeral", "MeshCoordinator.createAuthKey", &ephemeral)
        || mesh_opt_u64(ctx, opts, "expiresMs", "MeshCoordinator.createAuthKey", 0, (uint64_t)1 << 40, &expires_ms)) {
        free(user);
        return JS_EXCEPTION;
    }
    {
        JSValue tv = JS_GetPropertyStr(ctx, opts, "tags");
        if (JS_IsException(tv)) {
            free(user);
            return JS_EXCEPTION;
        }
        if (!JS_IsUndefined(tv)) {
            if (mesh_read_str_array(ctx, tv, "MeshCoordinator.createAuthKey", MK_NODE_TAGS, &tags, &ntags)) {
                JS_FreeValue(ctx, tv);
                free(user);
                return JS_EXCEPTION;
            }
        }
        JS_FreeValue(ctx, tv);
    }
    c = mesh_coord_this(ctx, this_val);
    if (!c) {
        free(user);
        mesh_strlist_free(tags, ntags);
        return JS_EXCEPTION;
    }
    if (dyn_os_entropy(raw, sizeof raw) != 0) {
        free(user);
        mesh_strlist_free(tags, ntags);
        return mesh_throw_err(ctx, "MeshCoordinator.createAuthKey", "OS entropy failed");
    }
    pthread_mutex_lock(&c->mu);
    {
        uint64_t exp_at = expires_ms ? (mesh_now_ms() + expires_ms) : 0;
        rc = c->closed ? MK_E_STATE : mk_coord_authkey_add(c->coord, raw, user, (const char* const*)tags, ntags, reusable, ephemeral, exp_at);
    }
    pthread_mutex_unlock(&c->mu);
    free(user);
    mesh_strlist_free(tags, ntags);
    if (rc != MK_E_OK) {
        mk_wipe(raw, sizeof raw);
        if (rc == MK_E_NOMEM)
            return JS_ThrowOutOfMemory(ctx);
        return JS_ThrowTypeError(ctx, "MeshCoordinator.createAuthKey: invalid user or tags");
    }
    (void)mesh_b64_encode(raw, sizeof raw, b64, sizeof b64);
    mk_wipe(raw, sizeof raw);
    return JS_NewString(ctx, b64);
}

static JSValue mesh_coord_revoke_authkey(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    const char* s;
    size_t n = 0;
    uint8_t raw[32];
    int rc;
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MeshCoordinator.revokeAuthKey: key must be a string");
    s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (memchr(s, 0, n) || mesh_b64_decode32(s, n, raw)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "MeshCoordinator.revokeAuthKey: invalid auth key");
    }
    JS_FreeCString(ctx, s);
    pthread_mutex_lock(&c->mu);
    rc = c->closed ? MK_E_STATE : mk_coord_authkey_revoke(c->coord, raw);
    pthread_mutex_unlock(&c->mu);
    mk_wipe(raw, sizeof raw);
    return JS_NewBool(ctx, rc == MK_E_OK);
}

typedef struct {
    mesh_coord_t* coord;
    mesh_pol_spec_t spec;
    int rc;
    char errmsg[160];
} mesh_set_pol_job_t;

static void mesh_set_pol_job_free(mesh_set_pol_job_t* j)
{
    if (!j)
        return;
    mesh_pol_spec_free(&j->spec);
    mesh_coord_unref(j->coord);
    free(j);
}

static int mesh_set_pol_work(mesh_set_pol_job_t* j)
{
    mk_policy_t* pol = NULL;
    int rc = mesh_compile_policy(&j->spec, &pol, j->errmsg);
    if (rc) {
        j->rc = rc;
        return -1;
    }
    pthread_mutex_lock(&j->coord->mu);
    if (j->coord->closed) {
        pthread_mutex_unlock(&j->coord->mu);
        mk_policy_free(pol);
        snprintf(j->errmsg, sizeof j->errmsg, "coordinator is closed");
        j->rc = MK_E_STATE;
        return -1;
    }
    rc = mk_coord_set_policy(j->coord->coord, pol);
    if (rc != MK_E_OK) {
        pthread_mutex_unlock(&j->coord->mu);
        mk_policy_free(pol);
        snprintf(j->errmsg, sizeof j->errmsg, "failed to apply policy");
        j->rc = rc;
        return -1;
    }
    mk_policy_free(j->coord->policy);
    j->coord->policy = pol;
    mesh_sync_all_locked(j->coord);
    pthread_mutex_unlock(&j->coord->mu);
    j->rc = 0;
    return 0;
}

static JSValue mesh_set_pol_entry(JSContext* ctx, void* arg)
{
    mesh_set_pol_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_set_pol_work(j));
    if (j->rc == MK_E_NOMEM)
        r = JS_ThrowOutOfMemory(ctx);
    else if (j->rc)
        r = JS_ThrowTypeError(ctx, "MeshCoordinator.setPolicy: %s", j->errmsg[0] ? j->errmsg : "failed");
    else
        r = JS_UNDEFINED;
    mesh_set_pol_job_free(j);
    return r;
}

static JSValue mesh_coord_set_policy(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_coord_class_id);
    mesh_coord_t* c;
    mesh_set_pol_job_t* j;
    if (!res)
        return mesh_rejected(ctx);
    dyn_res_hold(ctx, res);
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "MeshCoordinator.setPolicy: policy is required");
        return mesh_rejected(ctx);
    }
    j = calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    if (mesh_snapshot_policy(ctx, argv[0], "MeshCoordinator.setPolicy", &j->spec)) {
        mesh_set_pol_job_free(j);
        return mesh_rejected(ctx);
    }
    c = mesh_coord_this(ctx, this_val);
    if (!c) {
        mesh_set_pol_job_free(j);
        return mesh_rejected(ctx);
    }
    mesh_coord_ref(c);
    j->coord = c;
    {
        JSValue p = dyn_fiber_start(ctx, mesh_set_pol_entry, j);
        if (JS_IsException(p))
            mesh_set_pol_job_free(j);
        return p;
    }
}

static JSValue mesh_coord_peers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    JSValue arr;
    size_t it = 0;
    uint32_t out_i = 0;
    mk_peer_t p;
    (void)argc;
    (void)argv;
    if (!c)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    pthread_mutex_lock(&c->mu);
    while (!c->closed && mk_coord_next(c->coord, &it, &p)) {
        JSValue v;
        pthread_mutex_unlock(&c->mu);
        v = mesh_peer_to_js(ctx, &p, NULL);
        if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, out_i++, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        pthread_mutex_lock(&c->mu);
    }
    pthread_mutex_unlock(&c->mu);
    return arr;
}

static JSValue mesh_coord_remove_node(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    int64_t id = 0;
    int rc;
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_int(ctx, argv[0], "MeshCoordinator.removeNode", "id", 1, UINT32_MAX, &id))
        return JS_EXCEPTION;
    pthread_mutex_lock(&c->mu);
    rc = c->closed ? MK_E_STATE : mk_coord_remove(c->coord, (uint32_t)id);
    if (rc == MK_E_OK) {
        mesh_node_t* victim = mesh_coord_find_node_locked(c, (uint32_t)id);
        if (victim) {
            pthread_mutex_lock(&victim->mu);
            victim->closed = 1;
            atomic_store_explicit(&victim->closed_flag, 1, memory_order_release);
            pthread_mutex_unlock(&victim->mu);
            mesh_coord_detach_node_locked(c, victim);
        }
        mesh_sync_all_locked(c);
    }
    pthread_mutex_unlock(&c->mu);
    return JS_NewBool(ctx, rc == MK_E_OK);
}

static JSValue mesh_coord_resolve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    const char* s;
    size_t n = 0;
    uint32_t id = 0;
    uint8_t ip4[4], ip6[16];
    char ip4s[16], ip6s[48], rname[MK_NAME_MAX + 1];
    int found = 0;
    if (!c)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MeshCoordinator.resolve: name must be a string");
    s = JS_ToCStringLen(ctx, &n, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (memchr(s, 0, n)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "MeshCoordinator.resolve: name must not contain NUL");
    }
    pthread_mutex_lock(&c->mu);
    if (!c->closed && n > 0)
        found = mk_coord_resolve(c->coord, s, n, &id, ip4, ip6, rname) == MK_E_OK;
    pthread_mutex_unlock(&c->mu);
    JS_FreeCString(ctx, s);
    if (!found)
        return JS_NULL;
    mesh_fmt_ip4(ip4, ip4s);
    mesh_fmt_ip6(ip6, ip6s);
    {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj))
            return obj;
        if (JS_DefinePropertyValueStr(ctx, obj, "id", JS_NewUint32(ctx, id), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "name", JS_NewString(ctx, rname), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "ipv4", JS_NewString(ctx, ip4s), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "ipv6", JS_NewString(ctx, ip6s), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
}

static JSValue mesh_coord_snapshot(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    uint8_t* blob = NULL;
    size_t blob_n = 0;
    int rc;
    JSValue u8;
    (void)argc;
    (void)argv;
    if (!c)
        return JS_EXCEPTION;
    pthread_mutex_lock(&c->mu);
    rc = c->closed ? MK_E_STATE : mk_coord_snapshot(c->coord, &blob, &blob_n);
    pthread_mutex_unlock(&c->mu);
    if (rc == MK_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (rc != MK_E_OK)
        return mesh_throw_err(ctx, "MeshCoordinator.snapshot", "snapshot failed");
    u8 = dyn_nat_u8_copy(ctx, blob, blob_n);
    free(blob);
    return u8;
}

typedef struct {
    uint8_t* blob;
    size_t blob_n;
    uint32_t max_nodes;
    uint64_t ephemeral_ms;
    uint64_t key_ttl_ms;
    int has_policy;
    mesh_pol_spec_t pol_spec;
    mesh_coord_t* coord;
    int rc;
    char errmsg[160];
} mesh_coord_restore_job_t;

static void mesh_coord_restore_job_free(mesh_coord_restore_job_t* j)
{
    if (!j)
        return;
    free(j->blob);
    mesh_pol_spec_free(&j->pol_spec);
    mesh_coord_unref(j->coord);
    free(j);
}

static int mesh_coord_restore_work(mesh_coord_restore_job_t* j)
{
    mesh_coord_t* c;
    mk_coord_cfg_t cfg;
    mk_policy_t* pol = NULL;
    int rc;
    if (dyn_nat_track(MESH_TRACK_COORD)) {
        j->rc = MK_E_NOMEM;
        return -1;
    }
    c = calloc(1, sizeof *c);
    if (!c) {
        dyn_nat_untrack(MESH_TRACK_COORD);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    if (pthread_mutex_init(&c->mu, NULL) != 0) {
        free(c);
        dyn_nat_untrack(MESH_TRACK_COORD);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    c->refs = 1;
    c->tracked = MESH_TRACK_COORD;
    if (mk_identity_new(&c->id) != MK_E_OK) {
        snprintf(j->errmsg, sizeof j->errmsg, "hybrid identity generation failed");
        j->rc = MK_E_STATE;
        mesh_coord_unref(c);
        return -1;
    }
    memset(&cfg, 0, sizeof cfg);
    cfg.max_nodes = j->max_nodes;
    cfg.ephemeral_ms = j->ephemeral_ms;
    cfg.key_ttl_ms = j->key_ttl_ms;
    rc = mk_coord_restore(j->blob, j->blob_n, &cfg, &c->coord);
    if (rc != MK_E_OK) {
        snprintf(j->errmsg, sizeof j->errmsg, rc == MK_E_NOMEM ? "out of memory" : "corrupt or invalid coordinator snapshot");
        j->rc = rc;
        mesh_coord_unref(c);
        return -1;
    }
    snprintf(c->domain, sizeof c->domain, "%s", mk_coord_domain(c->coord));
    mesh_coord_update_cached(c);
    if (j->has_policy) {
        int prc = mesh_compile_policy(&j->pol_spec, &pol, j->errmsg);
        if (prc || mk_coord_set_policy(c->coord, pol) != MK_E_OK) {
            mk_policy_free(pol);
            j->rc = prc ? prc : MK_E_STATE;
            mesh_coord_unref(c);
            return -1;
        }
        c->policy = pol;
    }
    j->coord = c;
    j->rc = 0;
    return 0;
}

static JSValue mesh_coord_restore_entry(JSContext* ctx, void* arg)
{
    mesh_coord_restore_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_coord_restore_work(j));
    if (j->rc == MK_E_NOMEM)
        r = JS_ThrowOutOfMemory(ctx);
    else if (j->rc)
        r = JS_ThrowTypeError(ctx, "MeshCoordinator.restore: %s", j->errmsg[0] ? j->errmsg : "failed");
    else {
        r = dyn_res_wrap(ctx, JS_UNDEFINED, mesh_coord_class_id, j->coord, mesh_coord_dispose);
        j->coord = NULL;
    }
    mesh_coord_restore_job_free(j);
    return r;
}

static JSValue mesh_coord_restore(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = { "maxNodes", "ephemeralMs", "keyTtlMs", "policy", NULL };
    const uint8_t* ptr = NULL;
    size_t len = 0;
    const char* owned = NULL;
    mesh_coord_restore_job_t* j;
    uint64_t max_nodes = 0, eph_ms = 0, ttl_ms = 0;
    (void)this_val;
    if (argc < 1) {
        JS_ThrowTypeError(ctx, "MeshCoordinator.restore: snapshot bytes are required");
        return mesh_rejected(ctx);
    }
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        if (mesh_known_keys(ctx, argv[1], keys, "MeshCoordinator.restore")
            || mesh_opt_u64(ctx, argv[1], "maxNodes", "MeshCoordinator.restore", 1, MESH_MAX_NODES_CAP, &max_nodes)
            || mesh_opt_u64(ctx, argv[1], "ephemeralMs", "MeshCoordinator.restore", 0, (uint64_t)1 << 40, &eph_ms)
            || mesh_opt_u64(ctx, argv[1], "keyTtlMs", "MeshCoordinator.restore", 0, (uint64_t)1 << 40, &ttl_ms))
            return mesh_rejected(ctx);
    }
    if (dyn_arg_bytes(ctx, argv[0], DYN_ARG_RAWBYTES, "MeshCoordinator.restore", "snapshot", &ptr, &len, &owned))
        return mesh_rejected(ctx);
    j = calloc(1, sizeof *j);
    if (!j) {
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    j->blob = malloc(len ? len : 1);
    if (!j->blob) {
        if (owned)
            JS_FreeCString(ctx, owned);
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    if (len && ptr)
        memcpy(j->blob, ptr, len);
    if (owned)
        JS_FreeCString(ctx, owned);
    j->blob_n = len;
    j->max_nodes = (uint32_t)max_nodes;
    j->ephemeral_ms = eph_ms;
    j->key_ttl_ms = ttl_ms;
    if (argc >= 2 && !JS_IsUndefined(argv[1])) {
        JSValue pv = JS_GetPropertyStr(ctx, argv[1], "policy");
        if (JS_IsException(pv)) {
            mesh_coord_restore_job_free(j);
            return mesh_rejected(ctx);
        }
        if (!JS_IsUndefined(pv)) {
            if (mesh_snapshot_policy(ctx, pv, "MeshCoordinator.restore", &j->pol_spec)) {
                JS_FreeValue(ctx, pv);
                mesh_coord_restore_job_free(j);
                return mesh_rejected(ctx);
            }
            j->has_policy = 1;
        }
        JS_FreeValue(ctx, pv);
    }
    {
        JSValue p = dyn_fiber_start(ctx, mesh_coord_restore_entry, j);
        if (JS_IsException(p))
            mesh_coord_restore_job_free(j);
        return p;
    }
}

static JSValue mesh_coord_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    mesh_coord_t* c = mesh_coord_this(ctx, this_val);
    uint32_t cnt;
    uint64_t ver;
    if (!c)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_NewString(ctx, c->pub_b64);
    if (magic == 1)
        return JS_NewString(ctx, c->fp_b64);
    if (magic == 2)
        return JS_NewString(ctx, c->domain);
    pthread_mutex_lock(&c->mu);
    cnt = c->closed ? 0 : mk_coord_count(c->coord);
    ver = c->closed ? 0 : mk_coord_version(c->coord);
    pthread_mutex_unlock(&c->mu);
    if (magic == 3)
        return JS_NewUint32(ctx, cnt);
    return JS_NewInt64(ctx, (int64_t)ver);
}

static JSValue mesh_coord_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "MeshCoordinator: use MeshCoordinator.create()");
}

typedef struct {
    mesh_coord_t* coord;
    uint8_t authkey[32];
    char* name;
    rtc_addr eps[MK_MAX_EPS];
    unsigned nep;
    rtc_addr stuns[MK_NAT_MAX_STUN];
    unsigned nstun;
    uint64_t relay_fallback_ms;
    uint64_t direct_expire_ms;
    mesh_node_t* node;
    int rc;
    char errmsg[160];
} mesh_join_job_t;

static void mesh_join_job_free(mesh_join_job_t* j)
{
    if (!j)
        return;
    mk_wipe(j->authkey, sizeof j->authkey);
    free(j->name);
    mesh_node_unref(j->node);
    mesh_coord_unref(j->coord);
    free(j);
}

static int mesh_join_work(mesh_join_job_t* j)
{
    mesh_node_t* n;
    mk_hs_t hs_c, hs_s;
    mk_session_t sess_s;
    uint8_t msg1[MK_HS1_LEN], msg2[MK_HS2_LEN];
    mk_register_t reg;
    mk_registered_t regd;
    mk_auth_t auth;
    uint8_t wire[MK_MSG_MAX], sealed[MK_MSG_MAX], opened[MK_MSG_MAX];
    mk_w_t w;
    int code = 0, wlen, slen, olen, rc;
    mk_nat_cfg_t ncfg;
    if (dyn_nat_track(MESH_TRACK_NODE)) {
        j->rc = MK_E_NOMEM;
        return -1;
    }
    n = calloc(1, sizeof *n);
    if (!n) {
        dyn_nat_untrack(MESH_TRACK_NODE);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    if (pthread_mutex_init(&n->mu, NULL) != 0) {
        free(n);
        dyn_nat_untrack(MESH_TRACK_NODE);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    n->refs = 1;
    n->tracked = MESH_TRACK_NODE;
    n->inbox_ring = dyn_ring_new(sizeof(mesh_inbox_msg_t), MESH_INBOX_CAP);
    if (!n->inbox_ring) {
        mesh_node_unref(n);
        j->rc = MK_E_NOMEM;
        return -1;
    }
    mesh_coord_ref(j->coord);
    n->coord = j->coord;
    n->clock_ms = mesh_now_ms();
    if (mk_identity_new(&n->id) != MK_E_OK) {
        snprintf(j->errmsg, sizeof j->errmsg, "hybrid identity generation failed");
        j->rc = MK_E_STATE;
        mesh_node_unref(n);
        return -1;
    }
    memset(&hs_c, 0, sizeof hs_c);
    memset(&hs_s, 0, sizeof hs_s);
    memset(&sess_s, 0, sizeof sess_s);
    if (mk_noise_init_write1(&hs_c, &n->id, &j->coord->id.pub, NULL, 0, msg1) != MK_E_OK
        || mk_noise_resp_read1(&hs_s, &j->coord->id, NULL, 0, msg1, sizeof msg1) != MK_E_OK
        || mk_noise_resp_write2(&hs_s, msg2, &sess_s) != MK_E_OK
        || mk_noise_init_read2(&hs_c, msg2, sizeof msg2, &n->sess) != MK_E_OK) {
        mk_hs_wipe(&hs_c);
        mk_hs_wipe(&hs_s);
        mk_session_wipe(&sess_s);
        snprintf(j->errmsg, sizeof j->errmsg, "hybrid Noise handshake failed");
        j->rc = MK_E_AUTH;
        mesh_node_unref(n);
        return -1;
    }
    memset(&reg, 0, sizeof reg);
    memcpy(reg.authkey, j->authkey, 32);
    memcpy(reg.dsa_pub, n->id.pub.dsa_pub, DYN_DSA_PUB);
    if (mk_auth_prove(&n->sess, MK_CTX_REGISTER, &n->id, reg.sig) != MK_E_OK) {
        mk_session_wipe(&sess_s);
        snprintf(j->errmsg, sizeof j->errmsg, "ML-DSA proof generation failed");
        j->rc = MK_E_AUTH;
        mesh_node_unref(n);
        return -1;
    }
    {
        size_t nlen = strlen(j->name);
        if (nlen > MK_NAME_MAX)
            nlen = MK_NAME_MAX;
        reg.name_n = (uint8_t)nlen;
        memcpy(reg.name, j->name, nlen);
    }
    reg.nep = (uint8_t)j->nep;
    if (j->nep)
        memcpy(reg.ep, j->eps, j->nep * sizeof(rtc_addr));
    mk_w_init(&w, wire, sizeof wire);
    wlen = mk_enc_register(&w, &reg);
    if (wlen <= 0) {
        mk_session_wipe(&sess_s);
        snprintf(j->errmsg, sizeof j->errmsg, "register encode failed");
        j->rc = MK_E_FORMAT;
        mesh_node_unref(n);
        return -1;
    }
    slen = mk_session_seal(&n->sess, wire, (size_t)wlen, sealed);
    olen = slen == 0 ? mk_session_open(&sess_s, sealed, (size_t)wlen + MK_SEAL_OVERHEAD, opened) : -1;
    if (olen != 0 || mk_dec_register(opened, (size_t)wlen, &reg) != MK_E_OK
        || mk_auth_check(&sess_s, MK_CTX_REGISTER, reg.dsa_pub, reg.sig, &auth) != MK_E_OK) {
        mk_session_wipe(&sess_s);
        snprintf(j->errmsg, sizeof j->errmsg, "hybrid session confirmation or ML-DSA verification failed");
        j->rc = MK_E_AUTH;
        mesh_node_unref(n);
        return -1;
    }
    n->coord_sess = sess_s;
    memset(&ncfg, 0, sizeof ncfg);
    ncfg.seed = mesh_os_u64();
    ncfg.relay_fallback_ms = j->relay_fallback_ms;
    ncfg.direct_expire_ms = j->direct_expire_ms;
    ncfg.allow_relay = 1;
    n->nat = mk_nat_new(n->id.pub.x_pub, &ncfg, mesh_node_nat_emit, n);
    n->view = mk_view_new(mesh_node_view_cb, n);
    if (!n->nat || !n->view) {
        j->rc = MK_E_NOMEM;
        mesh_node_unref(n);
        return -1;
    }
    if (j->nep)
        (void)mk_nat_set_local(n->nat, j->eps, j->nep);
    if (j->nstun)
        (void)mk_nat_set_stun(n->nat, j->stuns, j->nstun);
    mk_cursor_init(&n->cur);

    pthread_mutex_lock(&j->coord->mu);
    if (j->coord->closed) {
        pthread_mutex_unlock(&j->coord->mu);
        snprintf(j->errmsg, sizeof j->errmsg, "coordinator is closed");
        j->rc = MK_E_STATE;
        mesh_node_unref(n);
        return -1;
    }
    rc = mk_coord_register(j->coord->coord, &auth, &reg, n->clock_ms, &regd, &code);
    if (rc != MK_E_OK) {
        pthread_mutex_unlock(&j->coord->mu);
        snprintf(j->errmsg, sizeof j->errmsg, "registration rejected (code %d)", code);
        j->rc = MK_E_AUTH;
        mesh_node_unref(n);
        return -1;
    }
    n->node_id = regd.id;
    memcpy(n->ip4, regd.ip4, 4);
    memcpy(n->ip6, regd.ip6, 16);
    snprintf(n->domain, sizeof n->domain, "%s", regd.domain);
    {
        mk_peer_t selfp;
        if (mk_coord_get(j->coord->coord, n->node_id, &selfp) == MK_E_OK)
            snprintf(n->name, sizeof n->name, "%.*s", (int)selfp.name_n, selfp.name);
        else
            snprintf(n->name, sizeof n->name, "%.*s", (int)reg.name_n, reg.name);
    }
    n->names = mk_names_new(n->domain);
    if (!n->names) {
        (void)mk_coord_remove(j->coord->coord, n->node_id);
        pthread_mutex_unlock(&j->coord->mu);
        j->rc = MK_E_NOMEM;
        mesh_node_unref(n);
        return -1;
    }
    (void)mk_names_set(n->names, n->node_id, n->name, n->ip4, n->ip6);
    mesh_node_update_cached(n);
    if (j->coord->nnodes == j->coord->nodes_cap) {
        size_t ncap = j->coord->nodes_cap ? j->coord->nodes_cap * 2 : 16;
        mesh_node_t** nl = realloc(j->coord->nodes, ncap * sizeof *nl);
        if (!nl) {
            (void)mk_coord_remove(j->coord->coord, n->node_id);
            pthread_mutex_unlock(&j->coord->mu);
            j->rc = MK_E_NOMEM;
            mesh_node_unref(n);
            return -1;
        }
        j->coord->nodes = nl;
        j->coord->nodes_cap = ncap;
    }
    if (mesh_coord_set_slot_locked(j->coord, n->node_id, n) != 0) {
        (void)mk_coord_remove(j->coord->coord, n->node_id);
        pthread_mutex_unlock(&j->coord->mu);
        j->rc = MK_E_NOMEM;
        mesh_node_unref(n);
        return -1;
    }
    j->coord->nodes[j->coord->nnodes++] = n;
    j->coord->ep_dirty = 1;
    mesh_sync_all_locked(j->coord);
    pthread_mutex_unlock(&j->coord->mu);
    j->node = n;
    j->rc = 0;
    return 0;
}

static JSValue mesh_node_join_entry(JSContext* ctx, void* arg)
{
    mesh_join_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_join_work(j));
    if (j->rc == MK_E_NOMEM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->rc) {
        r = mesh_throw_err(ctx, "MeshNode.join", j->errmsg);
    } else {
        r = dyn_res_wrap(ctx, JS_UNDEFINED, mesh_node_class_id, j->node, mesh_node_dispose);
        j->node = NULL;
    }
    mesh_join_job_free(j);
    return r;
}

static JSValue mesh_node_join(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    static const char* const keys[] = {
        "coordinator", "authKey", "name", "endpoints", "stunServers", "relayFallbackMs", "directExpireMs", NULL
    };
    JSValueConst opts = argc > 0 ? argv[0] : JS_UNDEFINED;
    mesh_join_job_t* j;
    JSValue cv = JS_UNDEFINED, ev = JS_UNDEFINED, sv = JS_UNDEFINED;
    char* authkey_str = NULL;
    mesh_coord_t* c;
    (void)this_val;
    if (JS_IsUndefined(opts) || !JS_IsObject(opts)) {
        JS_ThrowTypeError(ctx, "MeshNode.join: options object is required");
        return mesh_rejected(ctx);
    }
    if (mesh_known_keys(ctx, opts, keys, "MeshNode.join"))
        return mesh_rejected(ctx);
    j = calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    j->relay_fallback_ms = 1500;
    j->direct_expire_ms = 15000;
    cv = JS_GetPropertyStr(ctx, opts, "coordinator");
    if (JS_IsException(cv))
        goto fail;
    c = dyn_res_native(ctx, cv, mesh_coord_class_id);
    if (!c) {
        JS_FreeValue(ctx, cv);
        goto fail;
    }
    mesh_coord_ref(c);
    j->coord = c;
    JS_FreeValue(ctx, cv);
    if (mesh_opt_str_nonul(ctx, opts, "authKey", "MeshNode.join", &authkey_str, 1)
        || mesh_opt_str_nonul(ctx, opts, "name", "MeshNode.join", &j->name, 1)
        || mesh_opt_u64(ctx, opts, "relayFallbackMs", "MeshNode.join", 1, (uint64_t)1 << 32, &j->relay_fallback_ms)
        || mesh_opt_u64(ctx, opts, "directExpireMs", "MeshNode.join", 1, (uint64_t)1 << 32, &j->direct_expire_ms))
        goto fail;
    if (mesh_b64_decode32(authkey_str, strlen(authkey_str), j->authkey)) {
        JS_ThrowTypeError(ctx, "MeshNode.join: invalid authKey");
        goto fail;
    }
    free(authkey_str);
    authkey_str = NULL;
    ev = JS_GetPropertyStr(ctx, opts, "endpoints");
    if (JS_IsException(ev))
        goto fail;
    if (!JS_IsUndefined(ev)) {
        if (mesh_read_eps_array(ctx, ev, "MeshNode.join", j->eps, &j->nep)) {
            JS_FreeValue(ctx, ev);
            goto fail;
        }
    }
    JS_FreeValue(ctx, ev);
    sv = JS_GetPropertyStr(ctx, opts, "stunServers");
    if (JS_IsException(sv))
        goto fail;
    if (!JS_IsUndefined(sv)) {
        rtc_addr tmp[MK_MAX_EPS];
        unsigned tn = 0;
        if (mesh_read_eps_array(ctx, sv, "MeshNode.join", tmp, &tn)) {
            JS_FreeValue(ctx, sv);
            goto fail;
        }
        if (tn > MK_NAT_MAX_STUN)
            tn = MK_NAT_MAX_STUN;
        memcpy(j->stuns, tmp, tn * sizeof(rtc_addr));
        j->nstun = tn;
    }
    JS_FreeValue(ctx, sv);
    {
        JSValue p = dyn_fiber_start(ctx, mesh_node_join_entry, j);
        if (JS_IsException(p))
            mesh_join_job_free(j);
        return p;
    }
fail:
    free(authkey_str);
    mesh_join_job_free(j);
    return mesh_rejected(ctx);
}

static mesh_node_t* mesh_node_this(JSContext* ctx, JSValueConst this_val)
{
    return dyn_res_native(ctx, this_val, mesh_node_class_id);
}

static JSValue mesh_node_get_prop(JSContext* ctx, JSValueConst this_val, int magic)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    char buf[64];
    if (!n)
        return JS_EXCEPTION;
    if (magic == 0)
        return JS_NewUint32(ctx, n->node_id);
    if (magic == 1)
        return JS_NewString(ctx, n->name);
    if (magic == 2)
        return JS_NewString(ctx, n->ip4_s);
    if (magic == 3)
        return JS_NewString(ctx, n->ip6_s);
    if (magic == 4)
        return JS_NewString(ctx, n->domain);
    if (magic == 5) {
        pthread_mutex_lock(&n->mu);
        memcpy(buf, n->pub_b64, sizeof buf);
        pthread_mutex_unlock(&n->mu);
        return JS_NewString(ctx, buf);
    }
    if (magic == 6) {
        pthread_mutex_lock(&n->mu);
        memcpy(buf, n->fp_b64, sizeof buf);
        pthread_mutex_unlock(&n->mu);
        return JS_NewString(ctx, buf);
    }
    {
        uint64_t ver;
        pthread_mutex_lock(&n->coord->mu);
        ver = mk_view_version(n->view);
        pthread_mutex_unlock(&n->coord->mu);
        return JS_NewInt64(ctx, (int64_t)ver);
    }
}

static JSValue mesh_node_peers(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    JSValue arr;
    size_t it = 0;
    uint32_t out_i = 0;
    const mk_peer_t* p;
    (void)argc;
    (void)argv;
    if (!n)
        return JS_EXCEPTION;
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    pthread_mutex_lock(&n->coord->mu);
    while ((p = mk_view_next(n->view, &it)) != NULL) {
        mk_peer_t copy = *p;
        mk_nat_status_t st;
        int has_st = mk_nat_peer_status(n->nat, p->id, &st);
        JSValue v;
        pthread_mutex_unlock(&n->coord->mu);
        v = mesh_peer_to_js(ctx, &copy, has_st ? &st : NULL);
        if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, out_i++, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        pthread_mutex_lock(&n->coord->mu);
    }
    pthread_mutex_unlock(&n->coord->mu);
    return arr;
}

static JSValue mesh_node_peer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    mk_peer_t copy;
    mk_nat_status_t st;
    int found = 0, has_st = 0;
    if (!n)
        return JS_EXCEPTION;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MeshNode.peer: id or name is required");
    if (JS_IsNumber(argv[0])) {
        int64_t id = 0;
        const mk_peer_t* p;
        if (dyn_arg_int(ctx, argv[0], "MeshNode.peer", "id", 1, UINT32_MAX, &id))
            return JS_EXCEPTION;
        pthread_mutex_lock(&n->coord->mu);
        p = mk_view_by_id(n->view, (uint32_t)id);
        if (p) {
            copy = *p;
            has_st = mk_nat_peer_status(n->nat, p->id, &st);
            found = 1;
        }
        pthread_mutex_unlock(&n->coord->mu);
    } else if (JS_IsString(argv[0])) {
        const char* s;
        size_t sl = 0;
        uint32_t id = 0;
        uint8_t ip4[4], ip6[16];
        s = JS_ToCStringLen(ctx, &sl, argv[0]);
        if (!s)
            return JS_EXCEPTION;
        if (memchr(s, 0, sl)) {
            JS_FreeCString(ctx, s);
            return JS_ThrowTypeError(ctx, "MeshNode.peer: name must not contain NUL");
        }
        pthread_mutex_lock(&n->coord->mu);
        if (mk_names_find(n->names, s, sl, &id, ip4, ip6) == 0) {
            const mk_peer_t* p = mk_view_by_id(n->view, id);
            if (p) {
                copy = *p;
                has_st = mk_nat_peer_status(n->nat, p->id, &st);
                found = 1;
            }
        }
        pthread_mutex_unlock(&n->coord->mu);
        JS_FreeCString(ctx, s);
    } else {
        return JS_ThrowTypeError(ctx, "MeshNode.peer: argument must be a number or string");
    }
    return found ? mesh_peer_to_js(ctx, &copy, has_st ? &st : NULL) : JS_NULL;
}

static JSValue mesh_node_peer_status(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    int64_t id = 0;
    mk_nat_status_t st;
    int found;
    JSValue obj, best = JS_NULL;
    if (!n)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_int(ctx, argv[0], "MeshNode.peerStatus", "peerId", 1, UINT32_MAX, &id))
        return JS_EXCEPTION;
    pthread_mutex_lock(&n->coord->mu);
    found = mk_nat_peer_status(n->nat, (uint32_t)id, &st);
    pthread_mutex_unlock(&n->coord->mu);
    if (!found)
        return JS_NULL;
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "peerId", JS_NewUint32(ctx, st.peer_id), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "state", JS_NewString(ctx, mesh_nat_state_str(st.state)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "rttMs", JS_NewUint32(ctx, st.rtt_ms), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "endpoints", JS_NewUint32(ctx, st.nep), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    if (st.state == MK_NAT_DIRECT) {
        char epbuf[80];
        if (mesh_fmt_ep(&st.best_ep, epbuf, sizeof epbuf) == 0) {
            best = JS_NewString(ctx, epbuf);
            if (JS_IsException(best)) {
                JS_FreeValue(ctx, obj);
                return JS_EXCEPTION;
            }
        }
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "bestEndpoint", best, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue mesh_node_resolve(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    const char* s;
    size_t sl = 0;
    uint32_t id = 0;
    uint8_t ip4[4], ip6[16];
    char ip4s[16], ip6s[48];
    char rname[MK_NAME_MAX + 1];
    int found;
    if (!n)
        return JS_EXCEPTION;
    if (argc < 1 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MeshNode.resolve: name must be a string");
    s = JS_ToCStringLen(ctx, &sl, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (memchr(s, 0, sl)) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "MeshNode.resolve: name must not contain NUL");
    }
    pthread_mutex_lock(&n->coord->mu);
    found = mk_names_find(n->names, s, sl, &id, ip4, ip6) == 0;
    if (found) {
        if (id == n->node_id) {
            snprintf(rname, sizeof rname, "%s", n->name);
        } else {
            const mk_peer_t* p = mk_view_by_id(n->view, id);
            snprintf(rname, sizeof rname, "%.*s", p ? (int)p->name_n : 0, p ? p->name : "");
        }
    }
    pthread_mutex_unlock(&n->coord->mu);
    JS_FreeCString(ctx, s);
    if (!found)
        return JS_NULL;
    mesh_fmt_ip4(ip4, ip4s);
    mesh_fmt_ip6(ip6, ip6s);
    {
        JSValue obj = JS_NewObject(ctx);
        if (JS_IsException(obj))
            return obj;
        if (JS_DefinePropertyValueStr(ctx, obj, "id", JS_NewUint32(ctx, id), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "name", JS_NewString(ctx, rname), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "ipv4", JS_NewString(ctx, ip4s), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "ipv6", JS_NewString(ctx, ip6s), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            return JS_EXCEPTION;
        }
        return obj;
    }
}

static JSValue mesh_node_set_endpoints(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_node_class_id);
    mesh_node_t* n;
    rtc_addr eps[MK_MAX_EPS];
    unsigned nep = 0;
    if (!res)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "MeshNode.setEndpoints: endpoints array is required");
    if (mesh_read_eps_array(ctx, argv[0], "MeshNode.setEndpoints", eps, &nep))
        return JS_EXCEPTION;
    n = mesh_node_this(ctx, this_val);
    if (!n)
        return JS_EXCEPTION;
    pthread_mutex_lock(&n->coord->mu);
    if (!n->coord->closed && !n->closed) {
        (void)mk_nat_set_local(n->nat, eps, nep);
        (void)mk_coord_set_eps(n->coord->coord, n->node_id, eps, nep);
        n->coord->ep_dirty = 1;
        mesh_sync_all_locked(n->coord);
    }
    pthread_mutex_unlock(&n->coord->mu);
    return JS_UNDEFINED;
}

static JSValue mesh_node_tick(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    uint64_t now_ms;
    if (!n)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        double d;
        if (!JS_IsNumber(argv[0]))
            return JS_ThrowTypeError(ctx, "MeshNode.tick: nowMs must be a number");
        if (JS_ToFloat64(ctx, &d, argv[0]))
            return JS_EXCEPTION;
        if (!isfinite(d) || d < 0 || d > (double)DYN_ARG_SAFE_MAX || d != floor(d))
            return JS_ThrowRangeError(ctx, "MeshNode.tick: nowMs must be a safe non-negative integer");
        now_ms = (uint64_t)d;
    } else {
        now_ms = mesh_now_ms();
    }
    pthread_mutex_lock(&n->coord->mu);
    if (!n->closed) {
        n->clock_ms = now_ms;
        mk_nat_tick(n->nat, now_ms);
    }
    pthread_mutex_unlock(&n->coord->mu);
    return JS_UNDEFINED;
}

static mesh_tx_sess_t* mesh_tx_lookup_locked(mesh_node_t* n, uint32_t peer_id,
    const uint8_t src_fp[32], const uint8_t dst_fp[32])
{
    mesh_tx_sess_t* e = n->tx_tab[peer_id & (MESH_SESS_BUCKS - 1u)];
    while (e) {
        if (e->peer_id == peer_id && mk_ct_eq(e->src_fp, src_fp, 32) && mk_ct_eq(e->dst_fp, dst_fp, 32))
            return e;
        e = e->next;
    }
    return NULL;
}

static void mesh_tx_install_locked(mesh_node_t* n, uint32_t peer_id, uint64_t epoch,
    const uint8_t src_fp[32], const uint8_t dst_fp[32], const uint8_t key[32])
{
    uint32_t b = peer_id & (MESH_SESS_BUCKS - 1u);
    mesh_tx_sess_t* e = n->tx_tab[b];
    while (e) {
        if (e->peer_id == peer_id) {
            e->epoch = epoch;
            atomic_store_explicit(&e->next_seq, 0, memory_order_relaxed);
            memcpy(e->src_fp, src_fp, 32);
            memcpy(e->dst_fp, dst_fp, 32);
            memcpy(e->key, key, 32);
            return;
        }
        e = e->next;
    }
    e = calloc(1, sizeof *e);
    if (!e)
        return;
    e->peer_id = peer_id;
    e->epoch = epoch;
    atomic_init(&e->next_seq, 0);
    memcpy(e->src_fp, src_fp, 32);
    memcpy(e->dst_fp, dst_fp, 32);
    memcpy(e->key, key, 32);
    e->next = n->tx_tab[b];
    n->tx_tab[b] = e;
}

static mesh_rx_sess_t* mesh_rx_lookup_locked(mesh_node_t* dst, uint32_t src_id, uint64_t epoch,
    const uint8_t src_fp[32], const uint8_t dst_fp[32])
{
    mesh_rx_sess_t* e = dst->rx_tab[src_id & (MESH_SESS_BUCKS - 1u)];
    while (e) {
        if (e->peer_id == src_id && e->epoch == epoch
            && mk_ct_eq(e->src_fp, src_fp, 32) && mk_ct_eq(e->dst_fp, dst_fp, 32)) {
            atomic_fetch_add_explicit(&e->refs, 1, memory_order_relaxed);
            return e;
        }
        e = e->next;
    }
    return NULL;
}

static void mesh_rx_install_locked(mesh_node_t* dst, uint32_t src_id, uint64_t epoch,
    const uint8_t src_fp[32], const uint8_t dst_fp[32], const uint8_t key[32])
{
    uint32_t b = src_id & (MESH_SESS_BUCKS - 1u);
    mesh_rx_sess_t** pp = &dst->rx_tab[b];
    mesh_rx_sess_t* ne = calloc(1, sizeof *ne);
    if (!ne)
        return;
    if (pthread_mutex_init(&ne->win_mu, NULL) != 0) {
        free(ne);
        return;
    }
    while (*pp) {
        if ((*pp)->peer_id == src_id) {
            mesh_rx_sess_t* old = *pp;
            *pp = old->next;
            rx_sess_unref(old);
            break;
        }
        pp = &(*pp)->next;
    }
    ne->peer_id = src_id;
    ne->epoch = epoch;
    atomic_init(&ne->refs, 1);
    ne->top = 0;
    ne->win = 0;
    memcpy(ne->src_fp, src_fp, 32);
    memcpy(ne->dst_fp, dst_fp, 32);
    memcpy(ne->key, key, 32);
    ne->next = dst->rx_tab[b];
    dst->rx_tab[b] = ne;
}

static int mesh_inbox_push(mesh_node_t* dst, uint32_t from_id, const char* from_name,
    int via_relay, uint8_t proto, uint16_t port, const uint8_t* data, size_t len)
{
    mesh_inbox_msg_t m;
    if (atomic_load_explicit(&dst->closed_flag, memory_order_acquire) || !dst->inbox_ring)
        return MK_E_STATE;
    memset(&m, 0, sizeof m);
    m.from_id = from_id;
    snprintf(m.from_name, sizeof m.from_name, "%s", from_name);
    m.via_relay = (uint8_t)via_relay;
    m.proto = proto;
    m.port = port;
    m.len = (uint32_t)len;
    if (len <= MESH_INBOX_INLINE) {
        if (len)
            memcpy(m.inl, data, len);
    } else {
        if (dyn_nat_track(len))
            return MK_E_LIMIT;
        m.data = malloc(len);
        if (!m.data) {
            dyn_nat_untrack(len);
            return MK_E_NOMEM;
        }
        memcpy(m.data, data, len);
    }
    if (dyn_ring_try_push(dst->inbox_ring, &m) != 0) {
        if (m.data) {
            dyn_nat_untrack(len);
            free(m.data);
        }
        atomic_fetch_add_explicit(&dst->stat_inbox_drops, 1, memory_order_relaxed);
        return MK_E_LIMIT;
    }
    atomic_fetch_add_explicit(&dst->stat_received, 1, memory_order_relaxed);
    return MK_E_OK;
}

enum {
    MESH_SEND_NEED_PQ = 1
};

static int mesh_send_one(mesh_node_t* src, uint32_t peer_id, uint8_t proto, uint16_t port,
    const uint8_t* data, size_t len, int allow_pq, int* via_relay_out, int* rc_out, char errmsg[160])
{
    mesh_coord_t* c = src->coord;
    mesh_node_t* dst = NULL;
    mk_peer_t src_peer;
    mk_nat_status_t st;
    uint8_t src_fp[32], dst_fp[32], dkey[32], aad[68];
    uint64_t epoch = 0, seq_base = 0;
    mesh_rx_sess_t* rx = NULL;
    int via_relay = 1, hit = 0;
    uint8_t dgram_buf[MESH_MSG_MAX_BYTES + MK_DGRAM_OVERHEAD];
    uint8_t plain[MESH_MSG_MAX_BYTES ? MESH_MSG_MAX_BYTES : 1];

    *rc_out = 0;
    pthread_mutex_lock(&c->mu);
    pthread_mutex_lock(&src->mu);
    if (c->closed || src->closed) {
        pthread_mutex_unlock(&src->mu);
        pthread_mutex_unlock(&c->mu);
        snprintf(errmsg, 160, "node or coordinator is closed");
        *rc_out = MK_E_STATE;
        return -1;
    }
    memcpy(src_fp, src->fp, 32);
    pthread_mutex_unlock(&src->mu);

    dst = mesh_coord_find_node_locked(c, peer_id);
    if (!dst) {
        pthread_mutex_unlock(&c->mu);
        snprintf(errmsg, 160, "peer %u is not connected", peer_id);
        *rc_out = MK_E_AUTH;
        return -1;
    }
    if (mk_coord_get(c->coord, src->node_id, &src_peer) != MK_E_OK) {
        pthread_mutex_unlock(&c->mu);
        snprintf(errmsg, 160, "sender not registered");
        *rc_out = MK_E_STATE;
        return -1;
    }
    if (!dst->filter || !mk_filter_allows(dst->filter, &src_peer, proto, port)) {
        pthread_mutex_unlock(&c->mu);
        snprintf(errmsg, 160, "ACL denied traffic to peer %u", peer_id);
        *rc_out = MK_E_AUTH;
        return -1;
    }
    if (mk_nat_peer_status(src->nat, peer_id, &st) && st.state == MK_NAT_DIRECT) {
        via_relay = 0;
    } else {
        if (!mk_coord_can_relay(c->coord, src->node_id, peer_id)) {
            pthread_mutex_unlock(&c->mu);
            snprintf(errmsg, 160, "relay not permitted by policy");
            *rc_out = MK_E_AUTH;
            return -1;
        }
        via_relay = 1;
    }
    mesh_node_ref(dst);
    pthread_mutex_lock(&dst->mu);
    if (dst->closed) {
        pthread_mutex_unlock(&dst->mu);
        pthread_mutex_unlock(&c->mu);
        mesh_node_unref(dst);
        snprintf(errmsg, 160, "peer %u is not connected", peer_id);
        *rc_out = MK_E_AUTH;
        return -1;
    }
    memcpy(dst_fp, dst->fp, 32);
    pthread_mutex_unlock(&dst->mu);

    pthread_mutex_lock(&src->mu);
    if (!src->closed && mk_ct_eq(src->fp, src_fp, 32)) {
        mesh_tx_sess_t* tx = mesh_tx_lookup_locked(src, peer_id, src_fp, dst_fp);
        if (tx) {
            uint64_t cur = atomic_load_explicit(&tx->next_seq, memory_order_relaxed);
            if (cur < MK_SESSION_MAX_MSGS) {
                seq_base = atomic_fetch_add_explicit(&tx->next_seq, 1, memory_order_relaxed);
                if (seq_base < MK_SESSION_MAX_MSGS) {
                    epoch = tx->epoch;
                    memcpy(dkey, tx->key, 32);
                    hit = 1;
                }
            }
        }
    }
    pthread_mutex_unlock(&src->mu);
    if (hit) {
        pthread_mutex_lock(&dst->mu);
        rx = dst->closed ? NULL : mesh_rx_lookup_locked(dst, src->node_id, epoch, src_fp, dst_fp);
        pthread_mutex_unlock(&dst->mu);
        if (!rx)
            hit = 0;
    }
    pthread_mutex_unlock(&c->mu);

    memcpy(aad, src_fp, 32);
    memcpy(aad + 32, dst_fp, 32);
    aad[64] = proto;
    aad[65] = 0;
    rtc_wr16(aad + 66, port);

    if (hit) {
        int irc;
        if (mk_dgram_seal(epoch, &seq_base, dkey, aad, sizeof aad, data, len, dgram_buf) != 0) {
            mk_wipe(dkey, sizeof dkey);
            rx_sess_unref(rx);
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "datagram seal failed");
            *rc_out = MK_E_AUTH;
            return -1;
        }
        mk_wipe(dkey, sizeof dkey);
        pthread_mutex_lock(&rx->win_mu);
        irc = mk_dgram_open(epoch, &rx->top, &rx->win, rx->key, aad, sizeof aad, dgram_buf, len + MK_DGRAM_OVERHEAD, plain);
        pthread_mutex_unlock(&rx->win_mu);
        rx_sess_unref(rx);
        if (irc != 0) {
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "datagram open failed");
            *rc_out = MK_E_AUTH;
            return -1;
        }
        irc = mesh_inbox_push(dst, src->node_id, src->name, via_relay, proto, port, plain, len);
        mesh_node_unref(dst);
        if (irc != MK_E_OK) {
            snprintf(errmsg, 160, irc == MK_E_NOMEM ? "out of memory" : "peer inbox full or closed");
            *rc_out = irc;
            return -1;
        }
        atomic_fetch_add_explicit(&src->stat_session_hits, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(via_relay ? &src->stat_sent_relay : &src->stat_sent_direct, 1, memory_order_relaxed);
        *via_relay_out = via_relay;
        return 0;
    }

    mk_wipe(dkey, sizeof dkey);
    if (!allow_pq) {
        mesh_node_unref(dst);
        return MESH_SEND_NEED_PQ;
    }

    // Full PQ hybrid X25519 + ML-KEM-768 + ML-DSA-65 establishment + epoch seed box
    {
        mk_identity_t src_id, dst_id;
        uint8_t init_pt[40 + MESH_MSG_MAX_BYTES];
        uint8_t sealed[40 + MESH_MSG_MAX_BYTES + MK_BOX_OVERHEAD];
        uint8_t opened[40 + MESH_MSG_MAX_BYTES];
        uint8_t seed[32];
        int slen, olen, irc;

        memset(&src_id, 0, sizeof src_id);
        memset(&dst_id, 0, sizeof dst_id);
        pthread_mutex_lock(&c->mu);
        pthread_mutex_lock(&src->mu);
        if (c->closed || src->closed) {
            pthread_mutex_unlock(&src->mu);
            pthread_mutex_unlock(&c->mu);
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "node or coordinator is closed");
            *rc_out = MK_E_STATE;
            return -1;
        }
        src_id = src->id;
        memcpy(src_fp, src->fp, 32);
        pthread_mutex_unlock(&src->mu);
        pthread_mutex_lock(&dst->mu);
        if (dst->closed) {
            pthread_mutex_unlock(&dst->mu);
            pthread_mutex_unlock(&c->mu);
            mk_identity_wipe(&src_id);
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "peer %u is not connected", peer_id);
            *rc_out = MK_E_AUTH;
            return -1;
        }
        dst_id = dst->id;
        memcpy(dst_fp, dst->fp, 32);
        pthread_mutex_unlock(&dst->mu);
        pthread_mutex_unlock(&c->mu);

        if (dyn_os_entropy(seed, sizeof seed) != 0 || (epoch = mesh_os_u64() | 1ULL) == 0) {
            mk_identity_wipe(&src_id);
            mk_identity_wipe(&dst_id);
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "session entropy failed");
            *rc_out = MK_E_STATE;
            return -1;
        }
        rtc_wr64(init_pt, epoch);
        memcpy(init_pt + 8, seed, 32);
        if (len)
            memcpy(init_pt + 40, data, len);
        slen = mk_box_seal(&src_id, &dst_id.pub, init_pt, 40u + len, sealed);
        olen = slen == 0 ? mk_box_open(&dst_id, &src_id.pub, sealed, 40u + len + MK_BOX_OVERHEAD, opened) : -1;
        mk_identity_wipe(&src_id);
        mk_identity_wipe(&dst_id);
        mk_wipe(seed, sizeof seed);
        if (olen != 0 || mk_dgram_derive(epoch, opened + 8, src_fp, dst_fp, dkey) != 0) {
            mk_wipe(init_pt, sizeof init_pt);
            mk_wipe(opened, sizeof opened);
            mk_wipe(dkey, sizeof dkey);
            mesh_node_unref(dst);
            snprintf(errmsg, 160, "hybrid box open failed");
            *rc_out = MK_E_AUTH;
            return -1;
        }
        pthread_mutex_lock(&c->mu);
        pthread_mutex_lock(&src->mu);
        if (!src->closed && mk_ct_eq(src->fp, src_fp, 32))
            mesh_tx_install_locked(src, peer_id, epoch, src_fp, dst_fp, dkey);
        pthread_mutex_unlock(&src->mu);
        pthread_mutex_lock(&dst->mu);
        if (!dst->closed && mk_ct_eq(dst->fp, dst_fp, 32))
            mesh_rx_install_locked(dst, src->node_id, epoch, src_fp, dst_fp, dkey);
        pthread_mutex_unlock(&dst->mu);
        pthread_mutex_unlock(&c->mu);

        mk_wipe(dkey, sizeof dkey);
        mk_wipe(init_pt, sizeof init_pt);
        irc = mesh_inbox_push(dst, src->node_id, src->name, via_relay, proto, port, opened + 40, len);
        mk_wipe(opened, sizeof opened);
        mesh_node_unref(dst);
        if (irc != MK_E_OK) {
            snprintf(errmsg, 160, irc == MK_E_NOMEM ? "out of memory" : "peer inbox full or closed");
            *rc_out = irc;
            return -1;
        }
        atomic_fetch_add_explicit(&src->stat_pq_handshakes, 1, memory_order_relaxed);
        atomic_fetch_add_explicit(via_relay ? &src->stat_sent_relay : &src->stat_sent_direct, 1, memory_order_relaxed);
        *via_relay_out = via_relay;
        return 0;
    }
}

typedef struct {
    mesh_node_t* src;
    uint32_t peer_id;
    uint8_t proto;
    uint16_t port;
    /* owned: freed by mesh_send_job_free */
    uint8_t* data;
    size_t len;
    int via_relay;
    int rc;
    char errmsg[160];
} mesh_send_job_t;

static void mesh_send_job_free(mesh_send_job_t* j)
{
    if (!j)
        return;
    free(j->data);
    mesh_node_unref(j->src);
    free(j);
}

static int mesh_send_work(mesh_send_job_t* j)
{
    return mesh_send_one(j->src, j->peer_id, j->proto, j->port, j->data, j->len, 1, &j->via_relay, &j->rc, j->errmsg);
}

static int mesh_parse_send_opts(JSContext* ctx, int has_opts, JSValueConst opts, const char* who, uint8_t* proto_out, uint16_t* port_out)
{
    static const char* const keys[] = { "proto", "port", NULL };
    char* proto_s = NULL;
    uint64_t port = 0;
    uint8_t proto = MK_P_UDP;
    if (has_opts && !JS_IsUndefined(opts)) {
        if (mesh_known_keys(ctx, opts, keys, who)
            || mesh_opt_str_nonul(ctx, opts, "proto", who, &proto_s, 0)
            || mesh_opt_u64(ctx, opts, "port", who, 0, 65535, &port)) {
            free(proto_s);
            return -1;
        }
        if (proto_s) {
            if (strcmp(proto_s, "tcp") == 0) {
                proto = MK_P_TCP;
            } else if (strcmp(proto_s, "udp") == 0) {
                proto = MK_P_UDP;
            } else {
                free(proto_s);
                JS_ThrowTypeError(ctx, "%s: proto must be \"tcp\" or \"udp\"", who);
                return -1;
            }
            free(proto_s);
        }
    }
    *proto_out = proto;
    *port_out = (uint16_t)port;
    return 0;
}

static JSValue mesh_via_obj(JSContext* ctx, int via_relay)
{
    JSValue r = JS_NewObject(ctx);
    if (JS_IsException(r))
        return r;
    if (JS_DefinePropertyValueStr(ctx, r, "via", JS_NewString(ctx, via_relay ? "relay" : "direct"), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static JSValue mesh_send_entry(JSContext* ctx, void* arg)
{
    mesh_send_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_send_work(j));
    if (j->rc == MK_E_NOMEM) {
        r = JS_ThrowOutOfMemory(ctx);
    } else if (j->rc) {
        r = mesh_throw_err(ctx, "MeshNode.send", j->errmsg);
    } else {
        r = mesh_via_obj(ctx, j->via_relay);
    }
    mesh_send_job_free(j);
    return r;
}

static JSValue mesh_node_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_node_class_id);
    mesh_node_t* n;
    int64_t peer_id = 0;
    const uint8_t* ptr = NULL;
    size_t len = 0;
    const char* owned = NULL;
    uint16_t port = 0;
    uint8_t proto = MK_P_UDP;
    mesh_send_job_t* j;
    int fast_via = 1, fast_rc = 0, frc;
    char errmsg[160];
    if (!res)
        return mesh_rejected(ctx);
    dyn_res_hold(ctx, res);
    if (argc < 2) {
        JS_ThrowTypeError(ctx, "MeshNode.send: peerId and data are required");
        return mesh_rejected(ctx);
    }
    if (dyn_arg_int(ctx, argv[0], "MeshNode.send", "peerId", 1, UINT32_MAX, &peer_id))
        return mesh_rejected(ctx);
    if (mesh_parse_send_opts(ctx, argc >= 3, argc >= 3 ? argv[2] : JS_UNDEFINED, "MeshNode.send", &proto, &port))
        return mesh_rejected(ctx);
    if (dyn_arg_bytes(ctx, argv[1], DYN_ARG_STR | DYN_ARG_RAWBYTES, "MeshNode.send", "data", &ptr, &len, &owned))
        return mesh_rejected(ctx);
    if (len > MESH_MSG_MAX_BYTES) {
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_ThrowRangeError(ctx, "MeshNode.send: payload exceeds %u bytes", MESH_MSG_MAX_BYTES);
        return mesh_rejected(ctx);
    }
    n = mesh_node_this(ctx, this_val);
    if (!n) {
        if (owned)
            JS_FreeCString(ctx, owned);
        return mesh_rejected(ctx);
    }
    // Inline cached-session fast path (no fiber stack, no thread-pool bounce when PQ session exists)
    errmsg[0] = 0;
    frc = mesh_send_one(n, (uint32_t)peer_id, proto, port, ptr, len, 0, &fast_via, &fast_rc, errmsg);
    if (frc == 0) {
        JSValue obj;
        if (owned)
            JS_FreeCString(ctx, owned);
        obj = mesh_via_obj(ctx, fast_via);
        if (JS_IsException(obj))
            return mesh_rejected(ctx);
        return mesh_promise_settle(ctx, 0, obj);
    }
    if (frc < 0) {
        if (owned)
            JS_FreeCString(ctx, owned);
        if (fast_rc == MK_E_NOMEM)
            JS_ThrowOutOfMemory(ctx);
        else
            (void)mesh_throw_err(ctx, "MeshNode.send", errmsg);
        return mesh_rejected(ctx);
    }
    // First packet or rotated key: establish pairwise PQ session on default dyn-aio pool
    j = calloc(1, sizeof *j);
    if (!j) {
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    j->data = malloc(len ? len : 1);
    if (!j->data) {
        if (owned)
            JS_FreeCString(ctx, owned);
        free(j);
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    if (len && ptr)
        memcpy(j->data, ptr, len);
    if (owned)
        JS_FreeCString(ctx, owned);
    mesh_node_ref(n);
    j->src = n;
    j->peer_id = (uint32_t)peer_id;
    j->proto = proto;
    j->port = port;
    j->len = len;
    {
        JSValue p = dyn_fiber_start(ctx, mesh_send_entry, j);
        if (JS_IsException(p))
            mesh_send_job_free(j);
        return p;
    }
}

typedef struct {
    mesh_node_t* src;
    uint32_t peer_id;
    uint8_t proto;
    uint16_t port;
    uint8_t** bufs;
    size_t* lens;
    size_t count;
    size_t sent;
    int via_relay;
    int rc;
    char errmsg[160];
} mesh_send_batch_t;

static void mesh_send_batch_free(mesh_send_batch_t* b)
{
    size_t i;
    if (!b)
        return;
    for (i = 0; i < b->count; i++)
        free(b->bufs[i]);
    free(b->bufs);
    free(b->lens);
    mesh_node_unref(b->src);
    free(b);
}

static int mesh_send_batch_work(mesh_send_batch_t* b, size_t start_idx)
{
    size_t i;
    int via = b->via_relay;
    for (i = start_idx; i < b->count; i++) {
        if (mesh_send_one(b->src, b->peer_id, b->proto, b->port, b->bufs[i], b->lens[i], 1, &via, &b->rc, b->errmsg) != 0)
            return -1;
        b->sent++;
        b->via_relay = via;
    }
    b->rc = 0;
    return 0;
}

static JSValue mesh_batch_obj(JSContext* ctx, size_t sent, int via_relay)
{
    JSValue r = mesh_via_obj(ctx, via_relay);
    if (JS_IsException(r))
        return r;
    if (JS_DefinePropertyValueStr(ctx, r, "sent", JS_NewUint32(ctx, (uint32_t)sent), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

static JSValue mesh_send_many_entry(JSContext* ctx, void* arg)
{
    mesh_send_batch_t* b = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_send_batch_work(b, b->sent));
    if (b->rc == MK_E_NOMEM)
        r = JS_ThrowOutOfMemory(ctx);
    else if (b->rc)
        r = mesh_throw_err(ctx, "MeshNode.sendMany", b->errmsg);
    else
        r = mesh_batch_obj(ctx, b->sent, b->via_relay);
    mesh_send_batch_free(b);
    return r;
}

static JSValue mesh_node_send_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_node_class_id);
    mesh_node_t* n;
    int64_t peer_id = 0, arr_len = 0;
    uint16_t port = 0;
    uint8_t proto = MK_P_UDP;
    mesh_send_batch_t* b;
    int64_t i;
    int inline_ok = 1;
    if (!res)
        return mesh_rejected(ctx);
    dyn_res_hold(ctx, res);
    if (argc < 2 || JS_IsArray(ctx, argv[1]) <= 0) {
        if (argc >= 2 && !JS_HasException(ctx))
            JS_ThrowTypeError(ctx, "MeshNode.sendMany: peerId and payloads array are required");
        else if (argc < 2)
            JS_ThrowTypeError(ctx, "MeshNode.sendMany: peerId and payloads array are required");
        return mesh_rejected(ctx);
    }
    if (dyn_arg_int(ctx, argv[0], "MeshNode.sendMany", "peerId", 1, UINT32_MAX, &peer_id))
        return mesh_rejected(ctx);
    if (mesh_parse_send_opts(ctx, argc >= 3, argc >= 3 ? argv[2] : JS_UNDEFINED, "MeshNode.sendMany", &proto, &port))
        return mesh_rejected(ctx);
    if (dyn_js_len(ctx, argv[1], &arr_len) < 0)
        return mesh_rejected(ctx);
    if (arr_len < 0 || arr_len > (int64_t)MESH_INBOX_CAP) {
        JS_ThrowRangeError(ctx, "MeshNode.sendMany: batch size must be 0..%u", MESH_INBOX_CAP);
        return mesh_rejected(ctx);
    }
    n = mesh_node_this(ctx, this_val);
    if (!n)
        return mesh_rejected(ctx);
    if (arr_len == 0) {
        JSValue obj = mesh_batch_obj(ctx, 0, 1);
        return JS_IsException(obj) ? mesh_rejected(ctx) : mesh_promise_settle(ctx, 0, obj);
    }
    b = calloc(1, sizeof *b);
    if (!b) {
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    b->bufs = calloc((size_t)arr_len, sizeof *b->bufs);
    b->lens = calloc((size_t)arr_len, sizeof *b->lens);
    if (!b->bufs || !b->lens) {
        free(b->bufs);
        free(b->lens);
        free(b);
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    mesh_node_ref(n);
    b->src = n;
    b->peer_id = (uint32_t)peer_id;
    b->proto = proto;
    b->port = port;
    b->count = (size_t)arr_len;
    b->via_relay = 1;
    for (i = 0; i < arr_len; i++) {
        JSValue elem = JS_GetPropertyUint32(ctx, argv[1], (uint32_t)i);
        const uint8_t* ptr = NULL;
        size_t len = 0;
        const char* owned = NULL;
        if (JS_IsException(elem)) {
            mesh_send_batch_free(b);
            return mesh_rejected(ctx);
        }
        if (dyn_arg_bytes(ctx, elem, DYN_ARG_STR | DYN_ARG_RAWBYTES, "MeshNode.sendMany", "payload", &ptr, &len, &owned)) {
            JS_FreeValue(ctx, elem);
            mesh_send_batch_free(b);
            return mesh_rejected(ctx);
        }
        if (len > MESH_MSG_MAX_BYTES) {
            if (owned)
                JS_FreeCString(ctx, owned);
            JS_FreeValue(ctx, elem);
            mesh_send_batch_free(b);
            JS_ThrowRangeError(ctx, "MeshNode.sendMany: payload exceeds %u bytes", MESH_MSG_MAX_BYTES);
            return mesh_rejected(ctx);
        }
        b->bufs[i] = malloc(len ? len : 1);
        if (!b->bufs[i]) {
            if (owned)
                JS_FreeCString(ctx, owned);
            JS_FreeValue(ctx, elem);
            mesh_send_batch_free(b);
            JS_ThrowOutOfMemory(ctx);
            return mesh_rejected(ctx);
        }
        if (len && ptr)
            memcpy(b->bufs[i], ptr, len);
        b->lens[i] = len;
        if (owned)
            JS_FreeCString(ctx, owned);
        JS_FreeValue(ctx, elem);
    }
    if (b->count <= MESH_BATCH_OFFLOAD_THRESHOLD) {
        for (i = 0; i < arr_len; i++) {
            int frc = mesh_send_one(b->src, b->peer_id, b->proto, b->port, b->bufs[i], b->lens[i], 0, &b->via_relay, &b->rc, b->errmsg);
            if (frc == 0) {
                b->sent++;
                continue;
            }
            if (frc < 0) {
                int rc = b->rc;
                char msg[160];
                snprintf(msg, sizeof msg, "%s", b->errmsg);
                mesh_send_batch_free(b);
                if (rc == MK_E_NOMEM)
                    JS_ThrowOutOfMemory(ctx);
                else
                    (void)mesh_throw_err(ctx, "MeshNode.sendMany", msg);
                return mesh_rejected(ctx);
            }
            inline_ok = 0;
            break;
        }
        if (inline_ok) {
            JSValue obj = mesh_batch_obj(ctx, b->sent, b->via_relay);
            mesh_send_batch_free(b);
            if (JS_IsException(obj))
                return mesh_rejected(ctx);
            return mesh_promise_settle(ctx, 0, obj);
        }
    }
    {
        JSValue p = dyn_fiber_start(ctx, mesh_send_many_entry, b);
        if (JS_IsException(p))
            mesh_send_batch_free(b);
        return p;
    }
}

static JSValue mesh_msg_to_js(JSContext* ctx, mesh_inbox_msg_t* m)
{
    JSValue obj, u8;
    const uint8_t* ptr = m->data ? m->data : m->inl;
    if (m->data)
        dyn_nat_untrack(m->len);
    u8 = dyn_nat_u8_copy(ctx, ptr, m->len);
    free(m->data);
    m->data = NULL;
    if (JS_IsException(u8))
        return u8;
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, u8);
        return obj;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "data", u8, JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "fromId", JS_NewUint32(ctx, m->from_id), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "fromName", JS_NewString(ctx, m->from_name), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "via", JS_NewString(ctx, m->via_relay ? "relay" : "direct"), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "port", JS_NewUint32(ctx, m->port), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "proto", JS_NewString(ctx, m->proto == MK_P_TCP ? "tcp" : "udp"), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

static JSValue mesh_node_recv(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    mesh_inbox_msg_t m;
    (void)argc;
    (void)argv;
    if (!n)
        return JS_EXCEPTION;
    if (dyn_ring_try_pop(n->inbox_ring, &m) != 0)
        return JS_NULL;
    return mesh_msg_to_js(ctx, &m);
}

static JSValue mesh_node_recv_many(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    int64_t max_n = 64;
    JSValue arr;
    uint32_t out_i = 0;
    mesh_inbox_msg_t m;
    if (!n)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (dyn_arg_int(ctx, argv[0], "MeshNode.recvMany", "max", 1, MESH_INBOX_CAP, &max_n))
            return JS_EXCEPTION;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    while (out_i < (uint32_t)max_n && dyn_ring_try_pop(n->inbox_ring, &m) == 0) {
        JSValue v = mesh_msg_to_js(ctx, &m);
        if (JS_IsException(v) || JS_DefinePropertyValueUint32(ctx, arr, out_i++, v, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mesh_node_can_send(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_node_class_id);
    mesh_node_t* n;
    mesh_node_t* dst;
    int64_t peer_id = 0;
    uint16_t port = 0;
    uint8_t proto = MK_P_UDP;
    mk_peer_t src_peer;
    mk_nat_status_t st;
    int allowed = 0;
    if (!res)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (argc < 1 || dyn_arg_int(ctx, argv[0], "MeshNode.canSend", "peerId", 1, UINT32_MAX, &peer_id))
        return JS_EXCEPTION;
    if (mesh_parse_send_opts(ctx, argc >= 2, argc >= 2 ? argv[1] : JS_UNDEFINED, "MeshNode.canSend", &proto, &port))
        return JS_EXCEPTION;
    n = mesh_node_this(ctx, this_val);
    if (!n)
        return JS_EXCEPTION;
    pthread_mutex_lock(&n->coord->mu);
    if (!n->coord->closed && !n->closed) {
        dst = mesh_coord_find_node_locked(n->coord, (uint32_t)peer_id);
        if (dst && dst->filter && mk_coord_get(n->coord->coord, n->node_id, &src_peer) == MK_E_OK
            && mk_filter_allows(dst->filter, &src_peer, proto, port)) {
            if ((mk_nat_peer_status(n->nat, (uint32_t)peer_id, &st) && st.state == MK_NAT_DIRECT)
                || mk_coord_can_relay(n->coord->coord, n->node_id, (uint32_t)peer_id))
                allowed = 1;
        }
    }
    pthread_mutex_unlock(&n->coord->mu);
    return JS_NewBool(ctx, allowed);
}

static JSValue mesh_node_roam(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    DynResource* res = dyn_res_get(ctx, this_val, mesh_node_class_id);
    mesh_node_t* n;
    rtc_addr eps[MK_MAX_EPS];
    unsigned nep = 0;
    int replace_eps = 0;
    uint64_t now_ms;
    if (!res)
        return JS_EXCEPTION;
    dyn_res_hold(ctx, res);
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (mesh_read_eps_array(ctx, argv[0], "MeshNode.roam", eps, &nep))
            return JS_EXCEPTION;
        replace_eps = 1;
    }
    n = mesh_node_this(ctx, this_val);
    if (!n)
        return JS_EXCEPTION;
    now_ms = mesh_now_ms();
    pthread_mutex_lock(&n->coord->mu);
    if (!n->coord->closed && !n->closed) {
        if (replace_eps) {
            (void)mk_nat_set_local(n->nat, eps, nep);
            (void)mk_coord_set_eps(n->coord->coord, n->node_id, eps, nep);
            n->coord->ep_dirty = 1;
            mesh_sync_all_locked(n->coord);
        } else {
            n->coord->ep_dirty = 1;
        }
        n->clock_ms = now_ms;
        mk_nat_roam(n->nat, now_ms);
    }
    pthread_mutex_unlock(&n->coord->mu);
    return JS_UNDEFINED;
}

static JSValue mesh_node_feed_udp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    const char* s;
    const char* owned = NULL;
    size_t sl = 0, dlen = 0;
    const uint8_t* ptr = NULL;
    rtc_addr src;
    int rc;
    if (!n)
        return JS_EXCEPTION;
    if (argc < 2 || !JS_IsString(argv[0]))
        return JS_ThrowTypeError(ctx, "MeshNode.feedUdp: fromEndpoint string and data bytes are required");
    s = JS_ToCStringLen(ctx, &sl, argv[0]);
    if (!s)
        return JS_EXCEPTION;
    if (mesh_parse_ep(s, sl, &src) != 0) {
        JS_FreeCString(ctx, s);
        return JS_ThrowTypeError(ctx, "MeshNode.feedUdp: invalid endpoint \"%s\"", s);
    }
    JS_FreeCString(ctx, s);
    if (dyn_arg_bytes(ctx, argv[1], DYN_ARG_RAWBYTES, "MeshNode.feedUdp", "data", &ptr, &dlen, &owned))
        return JS_EXCEPTION;
    if (dlen == 0 || dlen > MK_DISCO_MAX) {
        if (owned)
            JS_FreeCString(ctx, owned);
        return JS_FALSE;
    }
    pthread_mutex_lock(&n->coord->mu);
    if (n->coord->closed || n->closed) {
        pthread_mutex_unlock(&n->coord->mu);
        if (owned)
            JS_FreeCString(ctx, owned);
        return JS_FALSE;
    }
    if (mk_stun_is(ptr, dlen))
        n->coord->ep_dirty = 1;
    rc = mk_nat_on_udp(n->nat, &src, ptr, dlen, n->clock_ms);
    pthread_mutex_unlock(&n->coord->mu);
    if (owned)
        JS_FreeCString(ctx, owned);
    return JS_NewBool(ctx, rc == MK_E_OK);
}

static JSValue mesh_node_capture_udp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    int en;
    if (!n)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (!JS_IsBool(argv[0]))
            return JS_ThrowTypeError(ctx, "MeshNode.captureUdp: enabled must be boolean");
        en = JS_ToBool(ctx, argv[0]) > 0 ? 1 : 0;
        if (en && !mesh_ensure_udp_ring(n))
            return JS_ThrowOutOfMemory(ctx);
        atomic_store_explicit(&n->capture_udp, en, memory_order_release);
    } else {
        en = atomic_load_explicit(&n->capture_udp, memory_order_acquire);
    }
    return JS_NewBool(ctx, en != 0);
}

static JSValue mesh_node_drain_udp(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    dyn_ring_t* ur;
    int64_t max_n = 64;
    JSValue arr;
    uint32_t out_i = 0;
    mesh_udp_ev_t pkt;
    if (!n)
        return JS_EXCEPTION;
    if (argc >= 1 && !JS_IsUndefined(argv[0])) {
        if (dyn_arg_int(ctx, argv[0], "MeshNode.drainUdp", "max", 1, MESH_UDP_CAP, &max_n))
            return JS_EXCEPTION;
    }
    arr = JS_NewArray(ctx);
    if (JS_IsException(arr))
        return arr;
    ur = atomic_load_explicit(&n->udp_ring, memory_order_acquire);
    if (!ur)
        return arr;
    while (out_i < (uint32_t)max_n && dyn_ring_try_pop(ur, &pkt) == 0) {
        char epbuf[80];
        JSValue obj, u8;
        if (mesh_fmt_ep(&pkt.dst, epbuf, sizeof epbuf) != 0)
            continue;
        u8 = dyn_nat_u8_copy(ctx, pkt.data, pkt.len);
        if (JS_IsException(u8)) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        obj = JS_NewObject(ctx);
        if (JS_IsException(obj)) {
            JS_FreeValue(ctx, u8);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "data", u8, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueStr(ctx, obj, "peerId", JS_NewUint32(ctx, pkt.peer_id), JS_PROP_C_W_E) < 0
            || JS_DefinePropertyValueStr(ctx, obj, "endpoint", JS_NewString(ctx, epbuf), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, obj);
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
        if (JS_DefinePropertyValueUint32(ctx, arr, out_i++, obj, JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, arr);
            return JS_EXCEPTION;
        }
    }
    return arr;
}

static JSValue mesh_node_stats(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    JSValue obj;
    size_t peers_n = 0;
    (void)argc;
    (void)argv;
    if (!n)
        return JS_EXCEPTION;
    pthread_mutex_lock(&n->coord->mu);
    if (!n->closed)
        peers_n = mk_nat_peer_count(n->nat);
    pthread_mutex_unlock(&n->coord->mu);
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    if (JS_DefinePropertyValueStr(ctx, obj, "sentDirect", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_sent_direct, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "sentRelay", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_sent_relay, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "received", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_received, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "pqHandshakes", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_pq_handshakes, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "sessionHits", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_session_hits, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "inboxDrops", JS_NewInt64(ctx, (int64_t)atomic_load_explicit(&n->stat_inbox_drops, memory_order_relaxed)), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "inboxDepth", JS_NewUint32(ctx, n->inbox_ring ? (uint32_t)dyn_ring_size_approx(n->inbox_ring) : 0u), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, obj, "peers", JS_NewUint32(ctx, (uint32_t)peers_n), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, obj);
        return JS_EXCEPTION;
    }
    return obj;
}

typedef struct {
    mesh_node_t* node;
    int rc;
    char errmsg[160];
} mesh_rotate_job_t;

static int mesh_rotate_work(mesh_rotate_job_t* j)
{
    mesh_node_t* n = j->node;
    mesh_coord_t* c = n->coord;
    mk_identity_t old_id, fresh_id;
    mk_session_t outer_c, outer_s, inner_c, inner_s;
    mk_hs_t hs_c, hs_s;
    uint8_t bind[MK_ROTATE_BIND];
    uint8_t old_fp[32];
    uint8_t msg1[MK_HS1_LEN], msg2[MK_HS2_LEN];
    uint8_t sig_old[DYN_DSA_SIG], sig_new[DYN_DSA_SIG];
    uint8_t confirm_pt[1] = { 1 }, confirm_ct[1 + MK_SEAL_OVERHEAD], confirm_out[1];
    mk_auth_t a_old, a_new;

    memset(&old_id, 0, sizeof old_id);
    memset(&fresh_id, 0, sizeof fresh_id);
    memset(&outer_c, 0, sizeof outer_c);
    memset(&outer_s, 0, sizeof outer_s);
    memset(&inner_c, 0, sizeof inner_c);
    memset(&inner_s, 0, sizeof inner_s);
    memset(&hs_c, 0, sizeof hs_c);
    memset(&hs_s, 0, sizeof hs_s);

    pthread_mutex_lock(&n->mu);
    if (n->closed || n->rotating) {
        int was_closed = n->closed;
        pthread_mutex_unlock(&n->mu);
        snprintf(j->errmsg, sizeof j->errmsg, "%s", was_closed ? "node is closed" : "key rotation already in progress");
        j->rc = MK_E_STATE;
        return -1;
    }
    n->rotating = 1;
    old_id = n->id;
    outer_c = n->sess;
    outer_s = n->coord_sess;
    pthread_mutex_unlock(&n->mu);

    if (mk_identity_new(&fresh_id) != MK_E_OK) {
        mk_identity_wipe(&old_id);
        mk_session_wipe(&outer_c);
        mk_session_wipe(&outer_s);
        pthread_mutex_lock(&n->mu);
        n->rotating = 0;
        pthread_mutex_unlock(&n->mu);
        snprintf(j->errmsg, sizeof j->errmsg, "failed to generate new identity");
        j->rc = MK_E_STATE;
        return -1;
    }
    mk_keys_fp(&old_id.pub, old_fp);
    mk_rotate_bind(&outer_c, old_fp, bind);

    if (mk_noise_init_write1(&hs_c, &fresh_id, &c->id.pub, bind, sizeof bind, msg1) != MK_E_OK
        || mk_noise_resp_read1(&hs_s, &c->id, bind, sizeof bind, msg1, sizeof msg1) != MK_E_OK
        || mk_noise_resp_write2(&hs_s, msg2, &inner_s) != MK_E_OK
        || mk_noise_init_read2(&hs_c, msg2, sizeof msg2, &inner_c) != MK_E_OK
        || mk_session_seal(&inner_c, confirm_pt, sizeof confirm_pt, confirm_ct) != 0
        || mk_session_open(&inner_s, confirm_ct, sizeof confirm_ct, confirm_out) != 0
        || mk_auth_prove(&outer_c, MK_CTX_ROTATE, &old_id, sig_old) != MK_E_OK
        || mk_auth_prove(&inner_c, MK_CTX_ROTATE, &fresh_id, sig_new) != MK_E_OK
        || mk_auth_check(&outer_s, MK_CTX_ROTATE, old_id.pub.dsa_pub, sig_old, &a_old) != MK_E_OK
        || mk_auth_check(&inner_s, MK_CTX_ROTATE, fresh_id.pub.dsa_pub, sig_new, &a_new) != MK_E_OK) {
        mk_hs_wipe(&hs_c);
        mk_hs_wipe(&hs_s);
        mk_session_wipe(&outer_c);
        mk_session_wipe(&outer_s);
        mk_session_wipe(&inner_c);
        mk_session_wipe(&inner_s);
        mk_identity_wipe(&old_id);
        mk_identity_wipe(&fresh_id);
        pthread_mutex_lock(&n->mu);
        n->rotating = 0;
        pthread_mutex_unlock(&n->mu);
        snprintf(j->errmsg, sizeof j->errmsg, "key rotation proof failed");
        j->rc = MK_E_AUTH;
        return -1;
    }
    mk_session_wipe(&outer_c);
    mk_session_wipe(&outer_s);
    mk_identity_wipe(&old_id);

    pthread_mutex_lock(&c->mu);
    pthread_mutex_lock(&n->mu);
    if (c->closed || n->closed || mk_coord_rotate(c->coord, &a_old, &a_new) != MK_E_OK) {
        n->rotating = 0;
        pthread_mutex_unlock(&n->mu);
        pthread_mutex_unlock(&c->mu);
        mk_session_wipe(&inner_c);
        mk_session_wipe(&inner_s);
        mk_identity_wipe(&fresh_id);
        snprintf(j->errmsg, sizeof j->errmsg, "coordinator rejected key rotation");
        j->rc = MK_E_AUTH;
        return -1;
    }
    mk_identity_wipe(&n->id);
    mk_session_wipe(&n->sess);
    mk_session_wipe(&n->coord_sess);
    n->id = fresh_id;
    n->sess = inner_c;
    n->coord_sess = inner_s;
    mk_nat_set_self_pub(n->nat, n->id.pub.x_pub);
    mesh_node_update_cached(n);
    mesh_node_clear_sessions_locked(n);
    n->rotating = 0;
    pthread_mutex_unlock(&n->mu);
    mesh_sync_all_locked(c);
    pthread_mutex_unlock(&c->mu);
    j->rc = 0;
    return 0;
}

static JSValue mesh_rotate_entry(JSContext* ctx, void* arg)
{
    mesh_rotate_job_t* j = arg;
    JSValue r;
    (void)DYN_OFFLOAD_CPU(mesh_rotate_work(j));
    if (j->rc)
        r = mesh_throw_err(ctx, "MeshNode.rotateKey", j->errmsg);
    else
        r = JS_UNDEFINED;
    mesh_node_unref(j->node);
    free(j);
    return r;
}

static JSValue mesh_node_rotate_key(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    mesh_rotate_job_t* j;
    (void)argc;
    (void)argv;
    if (!n)
        return mesh_rejected(ctx);
    j = calloc(1, sizeof *j);
    if (!j) {
        JS_ThrowOutOfMemory(ctx);
        return mesh_rejected(ctx);
    }
    mesh_node_ref(n);
    j->node = n;
    {
        JSValue p = dyn_fiber_start(ctx, mesh_rotate_entry, j);
        if (JS_IsException(p)) {
            mesh_node_unref(j->node);
            free(j);
        }
        return p;
    }
}

static JSValue mesh_node_wg_peer(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    mesh_node_t* n = mesh_node_this(ctx, this_val);
    int64_t id = 0;
    mk_peer_t copy;
    mk_nat_status_t st;
    int found = 0, has_st = 0;
    JSValue obj, allowed;
    char b64[64], ip4[16], ip6[48], cidr4[24], cidr6[56];
    if (!n)
        return JS_EXCEPTION;
    if (argc < 1 || dyn_arg_int(ctx, argv[0], "MeshNode.wireGuardPeerConfig", "peerId", 1, UINT32_MAX, &id))
        return JS_EXCEPTION;
    pthread_mutex_lock(&n->coord->mu);
    {
        const mk_peer_t* p = mk_view_by_id(n->view, (uint32_t)id);
        if (p) {
            copy = *p;
            has_st = mk_nat_peer_status(n->nat, p->id, &st);
            found = 1;
        }
    }
    pthread_mutex_unlock(&n->coord->mu);
    if (!found)
        return JS_NULL;
    obj = JS_NewObject(ctx);
    if (JS_IsException(obj))
        return obj;
    (void)mesh_b64_encode(copy.pub, 32, b64, sizeof b64);
    if (JS_DefinePropertyValueStr(ctx, obj, "publicKey", JS_NewString(ctx, b64), JS_PROP_C_W_E) < 0)
        goto fail;
    if (has_st && st.state == MK_NAT_DIRECT) {
        char epbuf[80];
        if (mesh_fmt_ep(&st.best_ep, epbuf, sizeof epbuf) == 0) {
            if (JS_DefinePropertyValueStr(ctx, obj, "endpoint", JS_NewString(ctx, epbuf), JS_PROP_C_W_E) < 0)
                goto fail;
        }
    } else if (copy.nep > 0) {
        char epbuf[80];
        if (mesh_fmt_ep(&copy.ep[0], epbuf, sizeof epbuf) == 0) {
            if (JS_DefinePropertyValueStr(ctx, obj, "endpoint", JS_NewString(ctx, epbuf), JS_PROP_C_W_E) < 0)
                goto fail;
        }
    }
    mesh_fmt_ip4(copy.ip4, ip4);
    mesh_fmt_ip6(copy.ip6, ip6);
    snprintf(cidr4, sizeof cidr4, "%s/32", ip4);
    snprintf(cidr6, sizeof cidr6, "%s/128", ip6);
    allowed = JS_NewArray(ctx);
    if (JS_IsException(allowed))
        goto fail;
    if (JS_DefinePropertyValueUint32(ctx, allowed, 0, JS_NewString(ctx, cidr4), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueUint32(ctx, allowed, 1, JS_NewString(ctx, cidr6), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, allowed);
        goto fail;
    }
    if (JS_DefinePropertyValueStr(ctx, obj, "allowedIPs", allowed, JS_PROP_C_W_E) < 0)
        goto fail;
    return obj;
fail:
    JS_FreeValue(ctx, obj);
    return JS_EXCEPTION;
}

static JSValue mesh_node_ctor(JSContext* ctx, JSValueConst new_target, int argc, JSValueConst* argv)
{
    (void)new_target;
    (void)argc;
    (void)argv;
    return JS_ThrowTypeError(ctx, "MeshNode: use MeshNode.join()");
}

static const JSCFunctionListEntry mesh_coord_proto[] = {
    JS_CFUNC_DEF("createAuthKey", 1, mesh_coord_create_authkey),
    JS_CFUNC_DEF("revokeAuthKey", 1, mesh_coord_revoke_authkey),
    JS_CFUNC_DEF("setPolicy", 1, mesh_coord_set_policy),
    JS_CFUNC_DEF("peers", 0, mesh_coord_peers),
    JS_CFUNC_DEF("removeNode", 1, mesh_coord_remove_node),
    JS_CFUNC_DEF("resolve", 1, mesh_coord_resolve),
    JS_CFUNC_DEF("snapshot", 0, mesh_coord_snapshot),
    JS_CGETSET_MAGIC_DEF("publicKey", mesh_coord_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("fingerprint", mesh_coord_get_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("domain", mesh_coord_get_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("nodeCount", mesh_coord_get_prop, NULL, 3),
    JS_CGETSET_MAGIC_DEF("version", mesh_coord_get_prop, NULL, 4),
};

static const JSCFunctionListEntry mesh_coord_static[] = {
    JS_CFUNC_DEF("create", 1, mesh_coord_create),
    JS_CFUNC_DEF("restore", 2, mesh_coord_restore),
};

static const JSCFunctionListEntry mesh_node_proto[] = {
    JS_CFUNC_DEF("peers", 0, mesh_node_peers),
    JS_CFUNC_DEF("peer", 1, mesh_node_peer),
    JS_CFUNC_DEF("peerStatus", 1, mesh_node_peer_status),
    JS_CFUNC_DEF("resolve", 1, mesh_node_resolve),
    JS_CFUNC_DEF("setEndpoints", 1, mesh_node_set_endpoints),
    JS_CFUNC_DEF("tick", 1, mesh_node_tick),
    JS_CFUNC_DEF("send", 3, mesh_node_send),
    JS_CFUNC_DEF("recv", 0, mesh_node_recv),
    JS_CFUNC_DEF("sendMany", 3, mesh_node_send_many),
    JS_CFUNC_DEF("recvMany", 1, mesh_node_recv_many),
    JS_CFUNC_DEF("canSend", 2, mesh_node_can_send),
    JS_CFUNC_DEF("roam", 1, mesh_node_roam),
    JS_CFUNC_DEF("feedUdp", 2, mesh_node_feed_udp),
    JS_CFUNC_DEF("captureUdp", 1, mesh_node_capture_udp),
    JS_CFUNC_DEF("drainUdp", 1, mesh_node_drain_udp),
    JS_CFUNC_DEF("stats", 0, mesh_node_stats),
    JS_CFUNC_DEF("rotateKey", 0, mesh_node_rotate_key),
    JS_CFUNC_DEF("wireGuardPeerConfig", 1, mesh_node_wg_peer),
    JS_CGETSET_MAGIC_DEF("id", mesh_node_get_prop, NULL, 0),
    JS_CGETSET_MAGIC_DEF("name", mesh_node_get_prop, NULL, 1),
    JS_CGETSET_MAGIC_DEF("ipv4", mesh_node_get_prop, NULL, 2),
    JS_CGETSET_MAGIC_DEF("ipv6", mesh_node_get_prop, NULL, 3),
    JS_CGETSET_MAGIC_DEF("domain", mesh_node_get_prop, NULL, 4),
    JS_CGETSET_MAGIC_DEF("publicKey", mesh_node_get_prop, NULL, 5),
    JS_CGETSET_MAGIC_DEF("fingerprint", mesh_node_get_prop, NULL, 6),
    JS_CGETSET_MAGIC_DEF("netmapVersion", mesh_node_get_prop, NULL, 7),
};

static const JSCFunctionListEntry mesh_node_static[] = {
    JS_CFUNC_DEF("join", 1, mesh_node_join),
};

static int mesh_register(JSContext* ctx, JSModuleDef* m)
{
    if (dyn_register_class_static(ctx, m, &mesh_coord_class_id, &mesh_coord_class,
            mesh_coord_proto, countof(mesh_coord_proto), mesh_coord_static, countof(mesh_coord_static),
            mesh_coord_ctor, "MeshCoordinator"))
        return -1;
    return dyn_register_class_static(ctx, m, &mesh_node_class_id, &mesh_node_class,
        mesh_node_proto, countof(mesh_node_proto), mesh_node_static, countof(mesh_node_static),
        mesh_node_ctor, "MeshNode");
}

int js_nat_init_mesh(JSContext* ctx)
{
    JSModuleDef* m = JS_NewCModule(ctx, "dyna:mesh", mesh_register);
    if (!m)
        return -1;
    if (JS_AddModuleExport(ctx, m, "MeshCoordinator") || JS_AddModuleExport(ctx, m, "MeshNode"))
        return -1;
    return 0;
}

#endif
