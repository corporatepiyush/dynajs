#include "s3-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_S3) && defined(CONFIG_NATIVE_MODULE_HTTP)

static int s3_part_field(JSContext* ctx, JSValueConst part, const char* name, const char* tag, dyn_sb_t* xml, int required)
{
    JSValue v;
    size_t n = 0;
    char* s;
    if (dyn_get(ctx, part, name, &v))
        return -1;
    if (JS_IsUndefined(v)) {
        if (!required)
            return 0;
        JS_ThrowTypeError(ctx, "completeMultipartUpload: every part needs %s", name);
        return -1;
    }
    s = s3_dup_string(ctx, v, "completeMultipartUpload: part field", &n);
    JS_FreeValue(ctx, v);
    if (!s)
        return -1;
    if (!n || !httpk_value_ok(s, n)) {
        free(s);
        JS_ThrowTypeError(ctx, "completeMultipartUpload: part %s must be non-empty text without control bytes", name);
        return -1;
    }
    s3k_xml_elem(xml, tag, s, n);
    free(s);
    return 0;
}

int s3_parts_xml(JSContext* ctx, JSValueConst parts, dyn_sb_t* xml)
{
    int64_t n = 0, i;
    JSValue len;
    if (!JS_IsArray(ctx, parts)) {
        JS_ThrowTypeError(ctx, "completeMultipartUpload: parts must be an array");
        return -1;
    }
    len = JS_GetPropertyStr(ctx, parts, "length");
    if (JS_IsException(len) || JS_ToInt64(ctx, &n, len)) {
        JS_FreeValue(ctx, len);
        return -1;
    }
    JS_FreeValue(ctx, len);
    if (n < 1 || n > S3_PARTS_MAX) {
        JS_ThrowRangeError(ctx, "completeMultipartUpload: parts must hold 1..10000 entries");
        return -1;
    }
    dyn_sb_puts(xml, "<CompleteMultipartUpload xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\">");
    for (i = 0; i < n; i++) {
        JSValue part = JS_GetPropertyUint32(ctx, parts, (uint32_t)i), num;
        int number = 0, a, bad;
        char text[16];
        if (JS_IsException(part))
            return -1;
        if (!JS_IsObject(part)) {
            JS_FreeValue(ctx, part);
            JS_ThrowTypeError(ctx, "completeMultipartUpload: every part is { partNumber, etag }");
            return -1;
        }
        if (dyn_get(ctx, part, "partNumber", &num)) {
            JS_FreeValue(ctx, part);
            return -1;
        }
        bad = s3_part_number(ctx, num, &number);
        JS_FreeValue(ctx, num);
        if (!bad) {
            dyn_sb_puts(xml, "<Part>");
            bad = s3_part_field(ctx, part, "etag", "ETag", xml, 1);
            for (a = 1; !bad && a < S3K_SUM_COUNT; a++) {
                char name[24];
                snprintf(name, sizeof name, "checksum%s", s3k_sum_name(a));
                bad = s3_part_field(ctx, part, name, s3k_sum_xml(a), xml, 0);
            }
            snprintf(text, sizeof text, "%d", number);
            s3k_xml_elem(xml, "PartNumber", text, strlen(text));
            dyn_sb_puts(xml, "</Part>");
        }
        JS_FreeValue(ctx, part);
        if (bad)
            return -1;
    }
    dyn_sb_puts(xml, "</CompleteMultipartUpload>");
    if (xml->oom) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

int s3_delete_xml(JSContext* ctx, JSValueConst list, int quiet, dyn_sb_t* xml)
{
    int64_t n = 0, i;
    JSValue len;
    if (!JS_IsArray(ctx, list)) {
        JS_ThrowTypeError(ctx, "deleteObjects: objects must be an array");
        return -1;
    }
    len = JS_GetPropertyStr(ctx, list, "length");
    if (JS_IsException(len) || JS_ToInt64(ctx, &n, len)) {
        JS_FreeValue(ctx, len);
        return -1;
    }
    JS_FreeValue(ctx, len);
    if (n < 1 || n > 1000) {
        JS_ThrowRangeError(ctx, "deleteObjects: one call deletes 1..1000 objects");
        return -1;
    }
    dyn_sb_puts(xml, "<Delete xmlns=\"http://s3.amazonaws.com/doc/2006-03-01/\">");
    for (i = 0; i < n; i++) {
        JSValue item = JS_GetPropertyUint32(ctx, list, (uint32_t)i), key = JS_UNDEFINED, ver = JS_UNDEFINED, kv = JS_UNDEFINED;
        char *k = NULL, *v = NULL;
        size_t kn = 0, vn = 0;
        int bad = 1;
        if (JS_IsException(item))
            return -1;
        if (JS_IsString(item)) {
            kv = item;
        } else if (!JS_IsObject(item)) {
            JS_ThrowTypeError(ctx, "deleteObjects: each entry is a key or { key, versionId? }");
            goto next;
        } else if (dyn_get(ctx, item, "key", &key) || dyn_get(ctx, item, "versionId", &ver)) {
            goto next;
        } else {
            kv = key;
        }
        k = s3_name_arg(ctx, kv, "S3: key", S3_KEY_MAX, &kn);
        if (!k)
            goto next;
        if (!JS_IsUndefined(ver) && !(v = s3_name_arg(ctx, ver, "S3: versionId", S3_KEY_MAX, &vn)))
            goto next;
        dyn_sb_puts(xml, "<Object>");
        s3k_xml_elem(xml, "Key", k, kn);
        if (v)
            s3k_xml_elem(xml, "VersionId", v, vn);
        dyn_sb_puts(xml, "</Object>");
        bad = 0;
    next:
        free(k);
        free(v);
        JS_FreeValue(ctx, key);
        JS_FreeValue(ctx, ver);
        JS_FreeValue(ctx, item);
        if (bad)
            return -1;
    }
    if (quiet)
        dyn_sb_puts(xml, "<Quiet>true</Quiet>");
    dyn_sb_puts(xml, "</Delete>");
    if (xml->oom) {
        JS_ThrowOutOfMemory(ctx);
        return -1;
    }
    return 0;
}

#endif
