#include "webauthn-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_WEBAUTHN)

#include <time.h>

static const char* const REG_KEYS[] = { "challenge", "origin", "rpId", "topOrigin", "allowCrossOrigin", "userVerification",
    "userPresence", "algorithms", "backupEligible", "verifyAt", "relatedOrigins", "formats", "roots", "rootsByAaguid",
    "requireTrustedAttestation", "requireHardwareKey" };
static const char* const AUTH_KEYS[] = { "challenge", "origin", "rpId", "topOrigin", "allowCrossOrigin", "userVerification",
    "userPresence", "algorithms", "backupEligible", "verifyAt", "relatedOrigins", "credential", "allowSignCountRegression" };
static const struct {
    const char* name;
    unsigned bit;
} FMT_NAMES[] = { { "none", WAK_FMT_NONE }, { "packed", WAK_FMT_PACKED }, { "tpm", WAK_FMT_TPM }, { "android-key", WAK_FMT_ANDROID_KEY },
    { "apple", WAK_FMT_APPLE }, { "fido-u2f", WAK_FMT_FIDO_U2F } };

void wa_job_free(wa_job_t* j)
{
    size_t i;
    for (i = 0; i < j->nheld; i++)
        free(j->held[i]);
    j->nheld = 0;
}

void* wa_hold(JSContext* ctx, wa_job_t* j, size_t n)
{
    void* p;
    if (j->nheld >= WA_HELD_MAX) {
        JS_ThrowRangeError(ctx, "webauthn: too many option entries");
        return NULL;
    }
    p = calloc(1, n ? n : 1);
    if (!p) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    j->held[j->nheld++] = p;
    return p;
}

int wa_bytes(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, size_t minlen, size_t maxlen, uint8_t** out, size_t* n)
{
    const uint8_t* d;
    size_t len;
    const char* own;
    uint8_t* p;
    if (dyn_arg_bytes(ctx, v, DYN_ARG_BYTEVIEW, fn, name, &d, &len, &own))
        return -1;
    if (len < minlen || len > maxlen) {
        JS_ThrowRangeError(ctx, "%s: %s must be %zu..%zu bytes", fn, name, minlen, maxlen);
        return -1;
    }
    p = (uint8_t*)wa_hold(ctx, j, len);
    if (!p)
        return -1;
    if (len)
        memcpy(p, d, len);
    *out = p;
    *n = len;
    return 0;
}

int wa_string(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, size_t maxlen, char** out)
{
    const char* s;
    size_t n;
    char* p;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a string", fn, name);
        return -1;
    }
    s = dyn_arg_cstr_nonul(ctx, v, fn, name);
    if (!s)
        return -1;
    n = strlen(s);
    if (n > maxlen) {
        JS_FreeCString(ctx, s);
        JS_ThrowRangeError(ctx, "%s: %s is longer than %zu bytes", fn, name, maxlen);
        return -1;
    }
    p = (char*)wa_hold(ctx, j, n + 1);
    if (p)
        memcpy(p, s, n);
    JS_FreeCString(ctx, s);
    if (!p)
        return -1;
    *out = p;
    return 0;
}

int wa_prop(JSContext* ctx, JSValueConst o, const char* key, JSValue* out)
{
    *out = JS_GetPropertyStr(ctx, o, key);
    if (JS_IsException(*out))
        return -1;
    return 0;
}

int wa_bool(JSContext* ctx, JSValueConst v, const char* fn, const char* name, int* out)
{
    int b;
    if (!JS_IsBool(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a boolean", fn, name);
        return -1;
    }
    b = JS_ToBool(ctx, v);
    if (b < 0)
        return -1;
    *out = b;
    return 0;
}

int wa_put(JSContext* ctx, JSValueConst o, const char* key, JSValue v)
{
    if (JS_IsException(v))
        return -1;
    return JS_DefinePropertyValueStr(ctx, o, key, v, JS_PROP_C_W_E) < 0 ? -1 : 0;
}

JSValue wa_throw(JSContext* ctx, int code)
{
    JSValue e;
    char msg[96];
    if (code == WAK_E_NOMEM)
        return JS_ThrowOutOfMemory(ctx);
    if (code == WAK_E_ARG)
        return JS_ThrowTypeError(ctx, "webauthn: invalid verification arguments");
    e = JS_NewError(ctx);
    if (JS_IsException(e))
        return e;
    snprintf(msg, sizeof msg, "webauthn verification failed: %s", wak_err_name(code));
    if (wa_put(ctx, e, "name", JS_NewString(ctx, "WebAuthnError")) || wa_put(ctx, e, "message", JS_NewString(ctx, msg))
        || wa_put(ctx, e, "code", JS_NewString(ctx, wak_err_name(code)))) {
        JS_FreeValue(ctx, e);
        return JS_EXCEPTION;
    }
    return JS_Throw(ctx, e);
}

int wa_opts_object(JSContext* ctx, JSValueConst o, const char* fn, const char* name, const char* const* keys, size_t nkeys)
{
    JSPropertyEnum* tab;
    uint32_t len, i;
    size_t k;
    int rc = 0;
    if (!JS_IsObject(o) || JS_IsFunction(ctx, o)) {
        JS_ThrowTypeError(ctx, "%s: %s must be an object", fn, name);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, o, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (i = 0; i < len && !rc; i++) {
        const char* s = dyn_nat_atom_key(ctx, tab[i].atom);
        int known = 0;
        if (!s) {
            rc = -1;
            break;
        }
        for (k = 0; k < nkeys; k++) {
            if (strcmp(s, keys[k]) == 0)
                known = 1;
        }
        if (!known) {
            JS_ThrowTypeError(ctx, "%s: unknown %s key \"%s\"", fn, name, s);
            rc = -1;
        }
        JS_FreeCString(ctx, s);
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return rc;
}

static int array_len(JSContext* ctx, JSValueConst v, const char* fn, const char* name, uint32_t max, uint32_t* n)
{
    if (JS_IsArray(ctx, v) != 1) {
        JS_ThrowTypeError(ctx, "%s: %s must be an array", fn, name);
        return -1;
    }
    if (dyn_js_len_u32(ctx, v, n))
        return -1;
    if (*n > max) {
        JS_ThrowRangeError(ctx, "%s: %s has more than %u entries", fn, name, max);
        return -1;
    }
    return 0;
}

static int origin_list(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, int allow_empty, const char* const** out, size_t* n)
{
    uint32_t cnt = 1, i;
    char** list;
    if (JS_IsString(v)) {
        list = (char**)wa_hold(ctx, j, sizeof(char*));
        if (!list || wa_string(ctx, j, v, fn, name, 255, &list[0]))
            return -1;
    } else {
        if (array_len(ctx, v, fn, name, WA_ORIGINS_MAX, &cnt))
            return -1;
        if (cnt == 0 && !allow_empty) {
            JS_ThrowRangeError(ctx, "%s: %s must not be empty", fn, name);
            return -1;
        }
        list = (char**)wa_hold(ctx, j, (cnt ? cnt : 1) * sizeof(char*));
        if (!list)
            return -1;
        for (i = 0; i < cnt; i++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, i);
            int rc;
            if (JS_IsException(e))
                return -1;
            rc = wa_string(ctx, j, e, fn, name, 255, &list[i]);
            JS_FreeValue(ctx, e);
            if (rc)
                return -1;
        }
    }
    for (i = 0; i < cnt; i++) {
        if (!wak_origin_valid(list[i], strlen(list[i]))) {
            JS_ThrowRangeError(ctx, "%s: %s entry is not a serialized origin (https://host[:port], http://localhost, android:apk-key-hash:...)", fn, name);
            return -1;
        }
    }
    *out = (const char* const*)list;
    *n = cnt;
    return 0;
}

static int cert_list(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn, const char* name, wak_roots_t* set)
{
    uint32_t cnt, i;
    const uint8_t** der;
    size_t* len;
    if (array_len(ctx, v, fn, name, WA_ROOTS_MAX, &cnt))
        return -1;
    if (j->total_roots + cnt > WA_ROOTS_MAX) {
        JS_ThrowRangeError(ctx, "%s: more than %d trust anchors in total", fn, WA_ROOTS_MAX);
        return -1;
    }
    der = (const uint8_t**)wa_hold(ctx, j, (cnt ? cnt : 1) * sizeof(*der));
    len = (size_t*)wa_hold(ctx, j, (cnt ? cnt : 1) * sizeof(*len));
    if (!der || !len)
        return -1;
    for (i = 0; i < cnt; i++) {
        JSValue e = JS_GetPropertyUint32(ctx, v, i);
        uint8_t* p;
        int rc;
        if (JS_IsException(e))
            return -1;
        rc = wa_bytes(ctx, j, e, fn, name, 1, WAK_CERT_MAX, &p, &len[i]);
        JS_FreeValue(ctx, e);
        if (rc)
            return -1;
        der[i] = p;
    }
    j->total_roots += cnt;
    set->der = der;
    set->len = len;
    set->n = cnt;
    return 0;
}

static int parse_uuid(const char* s, uint8_t* out)
{
    size_t i, o = 0;
    if (strlen(s) != 36)
        return 0;
    for (i = 0; i < 36; i++) {
        if (i == 8 || i == 13 || i == 18 || i == 23) {
            if (s[i] != '-')
                return 0;
        } else {
            int hi = (s[i] >= '0' && s[i] <= '9') ? s[i] - '0' : ((s[i] >= 'a' && s[i] <= 'f') ? s[i] - 'a' + 10 : -1), lo;
            char c = s[i + 1];
            if (hi < 0)
                return 0;
            lo = (c >= '0' && c <= '9') ? c - '0' : ((c >= 'a' && c <= 'f') ? c - 'a' + 10 : -1);
            if (lo < 0)
                return 0;
            out[o++] = (uint8_t)(hi * 16 + lo);
            i++;
        }
    }
    return 1;
}

static int roots_by_aaguid(JSContext* ctx, wa_job_t* j, JSValueConst v, const char* fn)
{
    JSPropertyEnum* tab;
    uint32_t len, i;
    int rc = 0;
    if (!JS_IsObject(v) || JS_IsArray(ctx, v) == 1) {
        JS_ThrowTypeError(ctx, "%s: rootsByAaguid must be an object of AAGUID text to certificate arrays", fn);
        return -1;
    }
    if (JS_GetOwnPropertyNames(ctx, &tab, &len, v, JS_GPN_STRING_MASK | JS_GPN_ENUM_ONLY) < 0)
        return -1;
    for (i = 0; i < len && !rc; i++) {
        const char* s = dyn_nat_atom_key(ctx, tab[i].atom);
        JSValue e;
        wak_roots_t* set;
        if (!s) {
            rc = -1;
            break;
        }
        if (j->nsets >= WA_ROOT_SETS_MAX + 1) {
            JS_ThrowRangeError(ctx, "%s: more than %d AAGUID trust sets", fn, WA_ROOT_SETS_MAX);
            rc = -1;
        } else {
            set = &j->sets[j->nsets];
            if (!parse_uuid(s, set->aaguid)) {
                JS_ThrowRangeError(ctx, "%s: rootsByAaguid key must be a lowercase AAGUID like 00000000-0000-0000-0000-000000000000", fn);
                rc = -1;
            } else {
                set->has_aaguid = 1;
                e = JS_GetPropertyStr(ctx, v, s);
                if (JS_IsException(e)) {
                    rc = -1;
                } else {
                    rc = cert_list(ctx, j, e, fn, "rootsByAaguid entry", set);
                    JS_FreeValue(ctx, e);
                    if (!rc)
                        j->nsets++;
                }
            }
        }
        JS_FreeCString(ctx, s);
    }
    JS_FreePropertyEnum(ctx, tab, len);
    return rc;
}

static int string_enum(JSContext* ctx, JSValueConst v, const char* fn, const char* name, const char* const* allowed, size_t n, int* which)
{
    const char* s;
    size_t i;
    if (!JS_IsString(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a string", fn, name);
        return -1;
    }
    s = dyn_arg_cstr_nonul(ctx, v, fn, name);
    if (!s)
        return -1;
    for (i = 0; i < n; i++) {
        if (strcmp(s, allowed[i]) == 0) {
            *which = (int)i;
            JS_FreeCString(ctx, s);
            return 0;
        }
    }
    JS_FreeCString(ctx, s);
    JS_ThrowRangeError(ctx, "%s: %s is not a recognised value", fn, name);
    return -1;
}

static int read_flag(JSContext* ctx, JSValueConst opts, const char* fn, const char* name, unsigned bit, unsigned* policy, int invert)
{
    JSValue v;
    int b = 0, rc = 0;
    if (wa_prop(ctx, opts, name, &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        rc = wa_bool(ctx, v, fn, name, &b);
        if (!rc && (invert ? !b : b))
            *policy |= bit;
    }
    JS_FreeValue(ctx, v);
    return rc;
}

int wa_common(JSContext* ctx, wa_job_t* j, JSValueConst opts, const char* fn, int registration)
{
    wak_policy_t* pol = &j->pol;
    JSValue v = JS_UNDEFINED;
    int rc = -1, which = 0;
    unsigned related = 0;
    size_t i;
    static const char* const UV[] = { "required", "preferred", "discouraged" };
    static const char* const BE[] = { "required", "forbidden" };
    uint8_t* chal;
    size_t chal_n;
    char* rp;
    int64_t at = 0;
    if (registration ? wa_opts_object(ctx, opts, fn, "options", REG_KEYS, countof(REG_KEYS)) : wa_opts_object(ctx, opts, fn, "options", AUTH_KEYS, countof(AUTH_KEYS)))
        return -1;
    pol->ops = &wa_ossl_ops;
    pol->formats = WAK_FMT_ALL;
    pol->now_sec = (int64_t)time(NULL);
    if (wa_prop(ctx, opts, "challenge", &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "%s: options.challenge is required", fn);
        goto out;
    }
    if (wa_bytes(ctx, j, v, fn, "challenge", 16, 1024, &chal, &chal_n))
        goto out;
    pol->challenge = chal;
    pol->challenge_n = chal_n;
    JS_FreeValue(ctx, v);
    if (wa_prop(ctx, opts, "rpId", &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "%s: options.rpId is required", fn);
        goto out;
    }
    if (wa_string(ctx, j, v, fn, "rpId", 253, &rp))
        goto out;
    if (!wak_rpid_valid(rp, strlen(rp))) {
        JS_ThrowRangeError(ctx, "%s: rpId must be a lowercase ASCII domain name (not an IP address)", fn);
        goto out;
    }
    pol->rp_id = rp;
    JS_FreeValue(ctx, v);
    if (read_flag(ctx, opts, fn, "relatedOrigins", 1, &related, 0))
        return -1;
    if (wa_prop(ctx, opts, "origin", &v))
        return -1;
    if (JS_IsUndefined(v)) {
        JS_ThrowTypeError(ctx, "%s: options.origin is required", fn);
        goto out;
    }
    if (origin_list(ctx, j, v, fn, "origin", 0, &pol->origins, &pol->norigins))
        goto out;
    JS_FreeValue(ctx, v);
    for (i = 0; i < pol->norigins && !related; i++) {
        if (!wak_origin_in_rp(pol->origins[i], pol->rp_id)) {
            JS_ThrowRangeError(ctx, "%s: origin %s is not under rpId (set relatedOrigins for related origin requests)", fn, pol->origins[i]);
            return -1;
        }
    }
    if (wa_prop(ctx, opts, "topOrigin", &v))
        return -1;
    if (!JS_IsUndefined(v) && origin_list(ctx, j, v, fn, "topOrigin", 1, &pol->top_origins, &pol->ntop))
        goto out;
    JS_FreeValue(ctx, v);
    if (read_flag(ctx, opts, fn, "allowCrossOrigin", WAK_POL_ALLOW_CROSS, &pol->policy, 0) || read_flag(ctx, opts, fn, "userPresence", WAK_POL_NO_UP, &pol->policy, 1)
        || (!registration && read_flag(ctx, opts, fn, "allowSignCountRegression", WAK_POL_ALLOW_REGRESSION, &pol->policy, 0)))
        return -1;
    if (wa_prop(ctx, opts, "userVerification", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (string_enum(ctx, v, fn, "userVerification", UV, 3, &which))
            goto out;
        if (which == 0)
            pol->policy |= WAK_POL_REQUIRE_UV;
    }
    JS_FreeValue(ctx, v);
    if (wa_prop(ctx, opts, "backupEligible", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (string_enum(ctx, v, fn, "backupEligible", BE, 2, &which))
            goto out;
        pol->policy |= which == 0 ? WAK_POL_REQUIRE_BE : WAK_POL_FORBID_BE;
    }
    JS_FreeValue(ctx, v);
    if (wa_prop(ctx, opts, "verifyAt", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (dyn_arg_int(ctx, v, fn, "verifyAt", 0, 8640000000000000LL, &at))
            goto out;
        pol->now_sec = at / 1000;
    }
    JS_FreeValue(ctx, v);
    if (wa_prop(ctx, opts, "algorithms", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        uint32_t cnt, k;
        int32_t* algs;
        if (array_len(ctx, v, fn, "algorithms", 32, &cnt))
            goto out;
        algs = (int32_t*)wa_hold(ctx, j, (cnt ? cnt : 1) * sizeof(int32_t));
        if (!algs)
            goto out;
        for (k = 0; k < cnt; k++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, k);
            int64_t a;
            int r2;
            if (JS_IsException(e))
                goto out;
            r2 = dyn_arg_int(ctx, e, fn, "algorithms entry", -65535, 65535, &a);
            JS_FreeValue(ctx, e);
            if (r2)
                goto out;
            if (!wak_alg_lookup(a)) {
                JS_ThrowRangeError(ctx, "%s: unsupported COSE algorithm %d", fn, (int)a);
                goto out;
            }
            algs[k] = (int32_t)a;
        }
        if (cnt == 0) {
            JS_ThrowRangeError(ctx, "%s: algorithms must not be empty", fn);
            goto out;
        }
        pol->algs = algs;
        pol->nalgs = cnt;
    }
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
    if (!registration)
        return 0;
    if (read_flag(ctx, opts, fn, "requireTrustedAttestation", WAK_POL_REQUIRE_TRUSTED, &pol->policy, 0)
        || read_flag(ctx, opts, fn, "requireHardwareKey", WAK_POL_REQUIRE_HW_KEY, &pol->policy, 0))
        return -1;
    if (wa_prop(ctx, opts, "formats", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        uint32_t cnt, k;
        if (array_len(ctx, v, fn, "formats", 8, &cnt))
            goto out;
        pol->formats = 0;
        for (k = 0; k < cnt; k++) {
            JSValue e = JS_GetPropertyUint32(ctx, v, k);
            char* name;
            int r2;
            if (JS_IsException(e))
                goto out;
            r2 = wa_string(ctx, j, e, fn, "formats entry", 32, &name);
            JS_FreeValue(ctx, e);
            if (r2)
                goto out;
            for (i = 0; i < countof(FMT_NAMES); i++) {
                if (strcmp(name, FMT_NAMES[i].name) == 0) {
                    pol->formats |= FMT_NAMES[i].bit;
                    break;
                }
            }
            if (i == countof(FMT_NAMES)) {
                JS_ThrowRangeError(ctx, "%s: unknown attestation format \"%s\"", fn, name);
                goto out;
            }
        }
    }
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
    if (wa_prop(ctx, opts, "roots", &v))
        return -1;
    if (!JS_IsUndefined(v)) {
        if (cert_list(ctx, j, v, fn, "roots", &j->sets[j->nsets]))
            goto out;
        if (j->sets[j->nsets].n)
            j->nsets++;
    }
    JS_FreeValue(ctx, v);
    v = JS_UNDEFINED;
    if (wa_prop(ctx, opts, "rootsByAaguid", &v))
        return -1;
    if (!JS_IsUndefined(v) && roots_by_aaguid(ctx, j, v, fn))
        goto out;
    pol->roots = j->sets;
    pol->nroots = j->nsets;
    rc = 0;
out:
    JS_FreeValue(ctx, v);
    return rc;
}

#endif
