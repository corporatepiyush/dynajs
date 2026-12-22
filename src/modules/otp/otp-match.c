#include "otp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_OTP)

static const char* const hotp_match_keys[] = { "digits", "algo", "lookAhead" };
static const char* const totp_match_keys[] = { "atSec", "period", "digits", "algo", "window", "drift", "lastCounter" };
static const char* const throttle_keys[] = { "atSec", "stepSec", "lockoutAfter" };

int dyn_otp_secret(JSContext* ctx, JSValueConst v, const uint8_t** pdata,
    size_t* plen, const char** powned)
{
    return dyn_arg_bytes(ctx, v, DYN_ARG_BYTESINPUT, "dyna:otp", "secret", pdata, plen, powned);
}

int dyn_otp_int(JSContext* ctx, JSValueConst v, const char* fn, const char* name,
    double lo, double hi, int64_t* out)
{
    double d;
    if (!JS_IsNumber(v)) {
        JS_ThrowTypeError(ctx, "%s: %s must be a number", fn, name);
        return -1;
    }
    if (JS_ToFloat64(ctx, &d, v))
        return -1;
    if (!(d >= lo && d <= hi) || d != floor(d)) {
        JS_ThrowRangeError(ctx, "%s: %s must be an integer in [%.17g, %.17g]", fn, name, lo, hi);
        return -1;
    }
    *out = (int64_t)d;
    return 0;
}

int dyn_otp_counter(JSContext* ctx, JSValueConst v, const char* fn,
    uint64_t max_big, uint64_t* out, int* is_big)
{
    int64_t s = 0;
    JSValue back;
    int same;
    *is_big = JS_IsBigInt(ctx, v);
    if (!*is_big) {
        if (dyn_otp_int(ctx, v, fn, "counter", 0, DYN_OTP_MAX_SAFE, &s) < 0)
            return -1;
        *out = (uint64_t)s;
        return 0;
    }
    if (JS_ToBigInt64(ctx, &s, v))
        return -1;
    *out = (uint64_t)s;
    back = JS_NewBigUint64(ctx, *out);
    if (JS_IsException(back))
        return -1;
    same = JS_StrictEq(ctx, back, v);
    JS_FreeValue(ctx, back);
    if (!same || *out > max_big) {
        JS_ThrowRangeError(ctx, "%s: a bigint counter must be in [0, 2^64-%d]", fn, max_big == UINT64_MAX ? 1 : 2);
        return -1;
    }
    return 0;
}

int dyn_otp_opts(JSContext* ctx, int argc, JSValueConst* argv, int idx,
    const char* const* keys, int nkeys, const char* fn)
{
    if (argc > idx && JS_IsNull(argv[idx])) {
        JS_ThrowTypeError(ctx, "%s: options must be an object", fn);
        return -1;
    }
    return dyn_opts_bag(ctx, argc, argv, idx, keys, nkeys, fn);
}

int dyn_otp_opt_int(JSContext* ctx, JSValueConst o, const char* fn, const char* name,
    double lo, double hi, int64_t* out)
{
    JSValue v;
    int r;
    if (!JS_IsObject(o))
        return 0;
    v = JS_GetPropertyStr(ctx, o, name);
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    r = dyn_otp_int(ctx, v, fn, name, lo, hi, out);
    JS_FreeValue(ctx, v);
    return r < 0 ? -1 : 1;
}

int dyn_otp_opt_algo(JSContext* ctx, JSValueConst o, const char* fn, const char** out)
{
    JSValue v;
    const char* s;
    *out = "sha1";
    if (!JS_IsObject(o))
        return 0;
    v = JS_GetPropertyStr(ctx, o, "algo");
    if (JS_IsException(v))
        return -1;
    if (JS_IsUndefined(v))
        return 0;
    if (!JS_IsString(v)) {
        JS_FreeValue(ctx, v);
        JS_ThrowTypeError(ctx, "%s: algo must be \"sha1\", \"sha256\" or \"sha512\"", fn);
        return -1;
    }
    s = dyn_nat_cstring_nonul(ctx, v, "algo");
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    *out = !strcmp(s, "sha1") ? "sha1" : !strcmp(s, "sha256") ? "sha256" : !strcmp(s, "sha512") ? "sha512" : NULL;
    JS_FreeCString(ctx, s);
    if (!*out) {
        JS_ThrowTypeError(ctx, "%s: algo must be \"sha1\", \"sha256\" or \"sha512\"", fn);
        return -1;
    }
    return 1;
}

static const char b32_alpha[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";

size_t dyn_otp_b32_encode(const uint8_t* in, size_t n, char* out)
{
    size_t i, o = 0;
    uint32_t acc = 0;
    int bits = 0;
    for (i = 0; i < n; i++) {
        acc = (acc << 8) | in[i];
        bits += 8;
        while (bits >= 5) {
            out[o++] = b32_alpha[(acc >> (bits - 5)) & 31];
            bits -= 5;
        }
    }
    if (bits > 0)
        out[o++] = b32_alpha[(acc << (5 - bits)) & 31];
    out[o] = 0;
    return o;
}

int dyn_otp_b32_decode(const char* s, size_t n, uint8_t* out, size_t* outn)
{
    size_t i, o = 0, pad = 0, rem;
    uint32_t acc = 0;
    int bits = 0;
    while (n > 0 && s[n - 1] == '=') {
        n--;
        pad++;
    }
    rem = n % 8;
    if (n == 0 || rem == 1 || rem == 3 || rem == 6)
        return -1;
    if (pad && (n + pad) % 8)
        return -1;
    for (i = 0; i < n; i++) {
        int c = (unsigned char)s[i], v;
        if (c >= 'A' && c <= 'Z')
            v = c - 'A';
        else if (c >= 'a' && c <= 'z')
            v = c - 'a';
        else if (c >= '2' && c <= '7')
            v = c - '2' + 26;
        else
            return -1;
        acc = (acc << 5) | (uint32_t)v;
        bits += 5;
        if (bits >= 8) {
            out[o++] = (uint8_t)(acc >> (bits - 8));
            bits -= 8;
        }
    }
    if (bits && (acc & ((1u << bits) - 1)))
        return -1;
    *outn = o;
    return 0;
}

JSValue dyn_otp_u8(JSContext* ctx, const uint8_t* data, size_t len)
{
    JSValue ab, out;
    JSValueConst a[3];
    ab = JS_NewArrayBufferCopy(ctx, data, len);
    if (JS_IsException(ab))
        return ab;
    a[0] = ab;
    a[1] = JS_UNDEFINED;
    a[2] = JS_UNDEFINED;
    out = JS_NewTypedArray(ctx, 3, a, JS_TYPED_ARRAY_UINT8);
    JS_FreeValue(ctx, ab);
    return out;
}

DYN_MUST_USE static int otp_scan(const char* algo, const uint8_t* key, size_t keylen, int digits,
    const char* code, uint64_t lo, uint64_t hi, uint64_t center, uint64_t* found)
{
    char out[16];
    uint64_t c, d, bestd = 0;
    int have = 0;
    for (c = lo; lo <= hi; c++) {
        if (dyn_otp_compute(algo, key, keylen, c, digits, out, sizeof out) < 0)
            return -1;
        if (dyn_ct_equal((const uint8_t*)out, (const uint8_t*)code, (size_t)digits) == 1) {
            d = c >= center ? c - center : center - c;
            if (!have || d < bestd) {
                *found = c;
                bestd = d;
                have = 1;
            }
        }
        if (c == hi)
            break;
    }
    dyn_wipe(out, sizeof out);
    return have;
}

static JSValue otp_result(JSContext* ctx, const char* k1, int64_t v1, const char* k2, int64_t v2)
{
    JSValue o = JS_NewObject(ctx);
    if (JS_IsException(o))
        return o;
    if (JS_DefinePropertyValueStr(ctx, o, k1, JS_NewInt64(ctx, v1), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o, k2, JS_NewInt64(ctx, v2), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o);
        return JS_EXCEPTION;
    }
    return o;
}

DYN_MUST_USE static int otp_digits(JSContext* ctx, JSValueConst o, const char* fn, int* digits)
{
    int64_t d = 6;
    if (dyn_otp_opt_int(ctx, o, fn, "digits", 6, 8, &d) < 0)
        return -1;
    *digits = (int)d;
    return 0;
}

static JSValue otp_match_finish(JSContext* ctx, JSValueConst secret, JSValueConst codev,
    const char* fn, const char* algo, int digits, uint64_t lo, uint64_t hi, uint64_t center,
    uint64_t* found)
{
    const uint8_t* key;
    size_t keylen, codelen;
    const char *kown, *code;
    int r = 0;
    if (!JS_IsString(codev))
        return JS_ThrowTypeError(ctx, "%s: code must be a string", fn);
    code = JS_ToCStringLen(ctx, &codelen, codev);
    if (!code)
        return JS_EXCEPTION;
    if (dyn_otp_secret(ctx, secret, &key, &keylen, &kown)) {
        JS_FreeCString(ctx, code);
        return JS_EXCEPTION;
    }
    if (dyn_otp_wellformed(code, codelen, digits))
        r = otp_scan(algo, key, keylen, digits, code, lo, hi, center, found);
    JS_FreeCString(ctx, code);
    if (kown)
        JS_FreeCString(ctx, kown);
    if (r < 0)
        return JS_ThrowTypeError(ctx, "%s: algo must be \"sha1\", \"sha256\" or \"sha512\"", fn);
    return r ? JS_TRUE : JS_NULL;
}

JSValue dyn_otp_hotp_match(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    static const char fn[] = "HOTPMatch";
    JSValueConst o = argc > 3 ? argv[3] : JS_UNDEFINED;
    int64_t ahead = 0;
    uint64_t counter = 0, found = 0, max, hi;
    int is_big = 0;
    const char* algo;
    int digits;
    JSValue r, o2;
    (void)this_val;
    if (argc < 3)
        return JS_ThrowTypeError(ctx, "HOTPMatch(secret, counter, code[, opts])");
    if (dyn_otp_opts(ctx, argc, argv, 3, hotp_match_keys, countof(hotp_match_keys), fn) < 0
        || dyn_otp_counter(ctx, argv[1], fn, UINT64_MAX - 1, &counter, &is_big) < 0
        || otp_digits(ctx, o, fn, &digits) < 0
        || dyn_otp_opt_algo(ctx, o, fn, &algo) < 0
        || dyn_otp_opt_int(ctx, o, fn, "lookAhead", 0, DYN_OTP_MAX_WINDOW, &ahead) < 0)
        return JS_EXCEPTION;
    max = is_big ? UINT64_MAX - 1 : (uint64_t)DYN_OTP_MAX_SAFE;
    hi = max - counter < (uint64_t)ahead ? max : counter + (uint64_t)ahead;
    r = otp_match_finish(ctx, argv[0], argv[2], fn, algo, digits, counter, hi, counter, &found);
    if (!JS_IsBool(r))
        return r;
    if (!is_big)
        return otp_result(ctx, "counter", (int64_t)found, "next", (int64_t)found + 1);
    o2 = JS_NewObject(ctx);
    if (JS_IsException(o2))
        return o2;
    if (JS_DefinePropertyValueStr(ctx, o2, "counter", JS_NewBigUint64(ctx, found), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, o2, "next", JS_NewBigUint64(ctx, found + 1), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, o2);
        return JS_EXCEPTION;
    }
    return o2;
}

JSValue dyn_otp_totp_match(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    static const char fn[] = "TOTPMatch";
    JSValueConst o = argc > 2 ? argv[2] : JS_UNDEFINED;
    int64_t at = (int64_t)time(NULL), period = 30, window = 0, drift = 0, last = -1, base, center, lo, hi;
    uint64_t found = 0;
    const char* algo;
    int digits;
    JSValue r;
    (void)this_val;
    if (argc < 2)
        return JS_ThrowTypeError(ctx, "TOTPMatch(secret, code[, opts])");
    if (dyn_otp_opts(ctx, argc, argv, 2, totp_match_keys, countof(totp_match_keys), fn) < 0
        || dyn_otp_opt_int(ctx, o, fn, "atSec", 0, DYN_OTP_MAX_SAFE, &at) < 0
        || dyn_otp_opt_int(ctx, o, fn, "period", 1, DYN_OTP_MAX_SAFE, &period) < 0
        || otp_digits(ctx, o, fn, &digits) < 0
        || dyn_otp_opt_algo(ctx, o, fn, &algo) < 0
        || dyn_otp_opt_int(ctx, o, fn, "window", 0, DYN_OTP_MAX_WINDOW, &window) < 0
        || dyn_otp_opt_int(ctx, o, fn, "drift", -DYN_OTP_MAX_SAFE, DYN_OTP_MAX_SAFE, &drift) < 0
        || dyn_otp_opt_int(ctx, o, fn, "lastCounter", 0, DYN_OTP_MAX_SAFE, &last) < 0)
        return JS_EXCEPTION;
    base = at / period;
    center = base + drift;
    lo = center - window > last + 1 ? center - window : last + 1;
    lo = lo > 0 ? lo : 0;
    hi = center + window < (int64_t)DYN_OTP_MAX_SAFE ? center + window : (int64_t)DYN_OTP_MAX_SAFE;
    if (hi < lo) {
        lo = 1;
        hi = 0;
    }
    r = otp_match_finish(ctx, argv[0], argv[1], fn, algo, digits, (uint64_t)lo, (uint64_t)hi,
        center > 0 ? (uint64_t)center : 0, &found);
    if (!JS_IsBool(r))
        return r;
    return otp_result(ctx, "counter", (int64_t)found, "drift", (int64_t)found - base);
}

JSValue dyn_otp_throttle(JSContext* ctx, JSValueConst this_val,
    int argc, JSValueConst* argv)
{
    static const char fn[] = "Throttle";
    JSValueConst o = argc > 2 ? argv[2] : JS_UNDEFINED;
    int64_t failures, lastf = 0, at = (int64_t)time(NULL), step = 5, lockout = 10;
    double retry;
    int locked;
    JSValue r;
    (void)this_val;
    if (argc < 1)
        return JS_ThrowTypeError(ctx, "Throttle(failures, lastFailureSec[, opts])");
    if (dyn_otp_int(ctx, argv[0], fn, "failures", 0, DYN_OTP_MAX_SAFE, &failures) < 0
        || dyn_otp_opts(ctx, argc, argv, 2, throttle_keys, countof(throttle_keys), fn) < 0
        || dyn_otp_opt_int(ctx, o, fn, "atSec", 0, DYN_OTP_MAX_SAFE, &at) < 0
        || dyn_otp_opt_int(ctx, o, fn, "stepSec", 0, 86400, &step) < 0
        || dyn_otp_opt_int(ctx, o, fn, "lockoutAfter", 0, DYN_OTP_MAX_SAFE, &lockout) < 0)
        return JS_EXCEPTION;
    if (failures > 0) {
        if (argc < 2 || JS_IsUndefined(argv[1]))
            return JS_ThrowTypeError(ctx, "Throttle: lastFailureSec is required when failures > 0");
        if (dyn_otp_int(ctx, argv[1], fn, "lastFailureSec", 0, DYN_OTP_MAX_SAFE, &lastf) < 0)
            return JS_EXCEPTION;
    }
    locked = lockout > 0 && failures >= lockout;
    retry = locked ? HUGE_VAL : failures ? (double)lastf + (double)step * (double)failures : 0.0;
    r = JS_NewObject(ctx);
    if (JS_IsException(r))
        return r;
    if (JS_DefinePropertyValueStr(ctx, r, "allowed", JS_NewBool(ctx, !locked && (double)at >= retry), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, r, "locked", JS_NewBool(ctx, locked), JS_PROP_C_W_E) < 0
        || JS_DefinePropertyValueStr(ctx, r, "retryAtSec", JS_NewFloat64(ctx, retry), JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, r);
        return JS_EXCEPTION;
    }
    return r;
}

#endif
