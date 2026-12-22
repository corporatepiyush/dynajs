#include "kv.h"
#include "../dyn-common.h"

#include <stdlib.h>

void kv_batch_init(kv_batch_t* b)
{
    memset(b, 0, sizeof *b);
}

void kv_batch_free(kv_batch_t* b)
{
    free(b->p);
    memset(b, 0, sizeof *b);
}

void kv_batch_clear(kv_batch_t* b)
{
    b->len = 0;
    b->count = 0;
}

static int kv_batch_add(kv_batch_t* b, int type, const void* key, size_t klen, const void* val, size_t vlen)
{
    size_t head = (type == KV_OP_PUT || type == KV_OP_DELRANGE) ? 7u : 3u, need;
    uint8_t* o;
    if (klen > KV_KEY_MAX || (!key && klen) || (!val && vlen))
        return KV_EINVAL;
    if (type == KV_OP_DELRANGE) {
        if (vlen > KV_KEY_MAX)
            return KV_EINVAL;
    } else if (vlen > KV_VAL_MAX) {
        return KV_EINVAL;
    }
    need = head + klen + vlen;
    if (need > KV_BATCH_MAX - 4u - b->len)
        return KV_EINVAL;
    if (need > b->cap - b->len) {
        size_t cap = b->cap ? b->cap : 64;
        uint8_t* p;
        while (cap - b->len < need)
            cap *= 2;
        p = (uint8_t*)realloc(b->p, cap);
        if (!p)
            return KV_ENOMEM;
        b->p = p;
        b->cap = cap;
    }
    o = b->p + b->len;
    o[0] = (uint8_t)type;
    dyn_st16le(o + 1, (uint16_t)klen);
    if (head == 7u)
        dyn_st32le(o + 3, (uint32_t)vlen);
    if (klen)
        memcpy(o + head, key, klen);
    if (vlen)
        memcpy(o + head + klen, val, vlen);
    b->len += need;
    b->count++;
    return KV_OK;
}

int kv_batch_put(kv_batch_t* b, const void* key, size_t klen, const void* val, size_t vlen)
{
    return kv_batch_add(b, KV_OP_PUT, key, klen, val, vlen);
}

int kv_batch_del(kv_batch_t* b, const void* key, size_t klen)
{
    return kv_batch_add(b, KV_OP_DEL, key, klen, NULL, 0);
}

int kv_batch_del_range(kv_batch_t* b, const void* start, size_t slen, const void* end, size_t elen)
{
    return kv_batch_add(b, KV_OP_DELRANGE, start, slen, end, elen);
}

int kv_batch_next(const uint8_t* ops, size_t n, size_t* at, kv_op_t* op)
{
    size_t i = *at, klen, vlen = 0;
    int type;
    if (i >= n)
        return i == n ? 0 : -1;
    if (n - i < 3)
        return -1;
    type = ops[i];
    klen = dyn_ld16le(ops + i + 1);
    i += 3;
    if (type == KV_OP_PUT || type == KV_OP_DELRANGE) {
        if (n - i < 4)
            return -1;
        vlen = dyn_ld32le(ops + i);
        i += 4;
        if (type == KV_OP_DELRANGE && vlen > KV_KEY_MAX)
            return -1;
    } else if (type != KV_OP_DEL) {
        return -1;
    }
    if (vlen > KV_VAL_MAX || klen > n - i || vlen > n - i - klen)
        return -1;
    op->type = type;
    op->key = ops + i;
    op->klen = klen;
    op->val = ops + i + klen;
    op->vlen = vlen;
    *at = i + klen + vlen;
    return 1;
}
