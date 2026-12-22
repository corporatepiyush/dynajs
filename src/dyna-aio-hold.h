#ifndef DYNAJS_AIO_HOLD_H
#define DYNAJS_AIO_HOLD_H

#include <errno.h>
#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/types.h>
#ifdef CONFIG_TLS
#include <openssl/crypto.h>
#endif
#include "dyna-aio.h"

#define DYN_AIO_HOLD_MAX 65536u

typedef struct dyn_aio_hold_cb {
    dyn_aio_cb cb;
    void* udata;
    size_t len;
} dyn_aio_hold_cb_t;

typedef struct dyn_aio_hold {
    uint8_t* buf;
    dyn_aio_hold_cb_t* cbs;
    size_t len, cap;
    uint32_t ncb, cbcap;
    int next;
    uint8_t listed;
} dyn_aio_hold_t;

typedef dyn_aio_hold_t* (*dyn_aio_hold_get_fn)(dyn_aio_t* a, int fd, uint32_t life);
typedef int (*dyn_aio_hold_queue_fn)(dyn_aio_t* a, int fd, const void* buf, size_t len,
    int flags, dyn_aio_cb cb, void* udata);

#define DYN_AIO_HOLD_POOL_N 32
#define DYN_AIO_HOLD_POOL_CAP (256u * 1024u)

typedef struct dyn_aio_hold_spare {
    uint8_t* buf;
    dyn_aio_hold_cb_t* cbs;
    size_t cap;
    uint32_t cbcap;
} dyn_aio_hold_spare_t;

static _Thread_local dyn_aio_hold_spare_t dyn_aio_hold_pool[DYN_AIO_HOLD_POOL_N];
static _Thread_local unsigned dyn_aio_hold_pool_n;

static inline void dyn_aio_hold_recycle(uint8_t* buf, size_t cap, dyn_aio_hold_cb_t* cbs, uint32_t cbcap)
{
    if (buf && cbs && cap <= DYN_AIO_HOLD_POOL_CAP && dyn_aio_hold_pool_n < DYN_AIO_HOLD_POOL_N) {
        dyn_aio_hold_spare_t* s = &dyn_aio_hold_pool[dyn_aio_hold_pool_n++];
        s->buf = buf;
        s->cap = cap;
        s->cbs = cbs;
        s->cbcap = cbcap;
        return;
    }
    free(buf);
    free(cbs);
}

static inline void dyn_aio_hold_pool_drain(void)
{
    while (dyn_aio_hold_pool_n) {
        dyn_aio_hold_spare_t* s = &dyn_aio_hold_pool[--dyn_aio_hold_pool_n];
        free(s->buf);
        free(s->cbs);
    }
}

static inline void dyn_aio_hold_wipe(void* p, size_t n)
{
    if (!p || !n)
        return;
#ifdef CONFIG_TLS
    OPENSSL_cleanse(p, n);
#else
    {
        volatile uint8_t* vp = (volatile uint8_t*)p;
        size_t i;
        for (i = 0; i < n; i++)
            vp[i] = 0;
    }
#endif
}

// owns the remaining callbacks for a coalesced EAGAIN tail; freed in dyn_aio_hold_tail_cb
typedef struct dyn_aio_hold_tail {
    uint32_t ncb;
    dyn_aio_hold_cb_t cbs[];
} dyn_aio_hold_tail_t;

static void dyn_aio_hold_tail_cb(dyn_aio_t* a, int res, const uint8_t* buf,
    unsigned buf_len, void* udata)
{
    dyn_aio_hold_tail_t* t = (dyn_aio_hold_tail_t*)udata;
    uint32_t i;
    (void)buf;
    (void)buf_len;
    for (i = 0; i < t->ncb; i++)
        if (t->cbs[i].cb)
            t->cbs[i].cb(a, res < 0 ? res : (int)t->cbs[i].len, NULL, 0, t->cbs[i].udata);
    free(t);
}

static inline int dyn_aio_hold_room(dyn_aio_hold_t* h, size_t len)
{
    if (len > SIZE_MAX - h->len)
        return -1;
    if (!h->buf && !h->cbs && dyn_aio_hold_pool_n) {
        dyn_aio_hold_spare_t* s = &dyn_aio_hold_pool[--dyn_aio_hold_pool_n];
        h->buf = s->buf;
        h->cap = s->cap;
        h->cbs = s->cbs;
        h->cbcap = s->cbcap;
    }
    {
        size_t need = h->len + len;
        if (need > h->cap) {
            size_t nc = h->cap ? h->cap : 4096;
            uint8_t* nb;
            while (nc < need) {
                if (nc > SIZE_MAX / 2) {
                    nc = need;
                    break;
                }
                nc *= 2;
            }
            nb = (uint8_t*)realloc(h->buf, nc);
            if (!nb)
                return -1;
            h->buf = nb;
            h->cap = nc;
        }
    }
    if (h->ncb == h->cbcap) {
        size_t nc;
        dyn_aio_hold_cb_t* ncb;
        if (h->cbcap > UINT32_MAX / 2)
            return -1;
        nc = h->cbcap ? (size_t)h->cbcap * 2u : 8u;
        if (nc > SIZE_MAX / sizeof(*ncb))
            return -1;
        ncb = (dyn_aio_hold_cb_t*)realloc(h->cbs, nc * sizeof(*ncb));
        if (!ncb)
            return -1;
        h->cbs = ncb;
        h->cbcap = (uint32_t)nc;
    }
    return 0;
}

static inline int dyn_aio_hold_append(dyn_aio_hold_t* h, const void* buf, size_t len,
    dyn_aio_cb cb, void* udata)
{
    if (dyn_aio_hold_room(h, len) < 0)
        return -1;
    if (len)
        memcpy(h->buf + h->len, buf, len);
    h->len += len;
    h->cbs[h->ncb].cb = cb;
    h->cbs[h->ncb].udata = udata;
    h->cbs[h->ncb].len = len;
    h->ncb++;
    return 0;
}

static inline int dyn_aio_hold_append2(dyn_aio_hold_t* h, const void* b1, size_t n1,
    const void* b2, size_t n2, dyn_aio_cb cb, void* udata)
{
    size_t len;
    if (n1 > SIZE_MAX - n2)
        return -1;
    len = n1 + n2;
    if (dyn_aio_hold_room(h, len) < 0)
        return -1;
    if (n1)
        memcpy(h->buf + h->len, b1, n1);
    if (n2)
        memcpy(h->buf + h->len + n1, b2, n2);
    h->len += len;
    h->cbs[h->ncb].cb = cb;
    h->cbs[h->ncb].udata = udata;
    h->cbs[h->ncb].len = len;
    h->ncb++;
    return 0;
}

static inline int dyn_aio_send2_concat(dyn_aio_t* a, int fd, const void* head, size_t head_len,
    const void* body, size_t body_len, int flags, dyn_aio_cb cb, void* udata)
{
    size_t total;
    uint8_t* tmp;
    int rc;
    if (head_len > SIZE_MAX - body_len || head_len + body_len > (size_t)INT_MAX) {
        errno = EMSGSIZE;
        return -1;
    }
    total = head_len + body_len;
    tmp = (uint8_t*)malloc(total ? total : 1);
    if (!tmp)
        return -1;
    if (head_len)
        memcpy(tmp, head, head_len);
    if (body_len)
        memcpy(tmp + head_len, body, body_len);
    rc = dyn_aio_send(a, fd, tmp, total, flags, cb, udata);
    dyn_aio_hold_wipe(tmp, total);
    free(tmp);
    return rc;
}

static inline void dyn_aio_hold_release(dyn_aio_hold_t* h)
{
    dyn_aio_hold_wipe(h->buf, h->len);
    dyn_aio_hold_recycle(h->buf, h->cap, h->cbs, h->cbcap);
    h->buf = NULL;
    h->cbs = NULL;
    h->len = h->cap = 0;
    h->ncb = h->cbcap = 0;
}

static inline void dyn_aio_hold_flush(dyn_aio_t* a, int fd, uint32_t life,
    int send_flags, dyn_aio_hold_get_fn get, dyn_aio_hold_queue_fn queue)
{
    dyn_aio_hold_t* h = get(a, fd, life);
    dyn_aio_hold_cb_t* cbs;
    uint8_t* buf;
    size_t len, cap, off = 0, pos = 0;
    uint32_t ncb, cbcap, i;
    int err = 0;

    if (!h || !h->ncb)
        return;
    buf = h->buf;
    len = h->len;
    cap = h->cap;
    cbs = h->cbs;
    ncb = h->ncb;
    cbcap = h->cbcap;
    h->buf = NULL;
    h->cbs = NULL;
    h->len = h->cap = 0;
    h->ncb = h->cbcap = 0;
    while (off < len) {
        ssize_t n = send(fd, buf + off, len - off, send_flags);
        if (n > 0) {
            off += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR)
            continue;
        if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        err = n < 0 ? -errno : -EIO;
        break;
    }
    if (!err && off < len) {
        uint32_t rem_cb = 0, first_idx = 0;
        pos = 0;
        for (i = 0; i < ncb; i++) {
            size_t en = pos + cbs[i].len;
            pos = en;
            if (en <= off)
                continue;
            if (cbs[i].cb) {
                if (rem_cb == 0)
                    first_idx = i;
                rem_cb++;
            }
        }
        if (rem_cb == 0) {
            if (queue(a, fd, buf + off, len - off, DYN_AIO_NOSEND, NULL, NULL) < 0)
                err = errno ? -errno : -ENOMEM;
        } else if (rem_cb == 1 && len - off == cbs[first_idx].len) {
            if (queue(a, fd, buf + off, len - off, DYN_AIO_NOSEND,
                    cbs[first_idx].cb, cbs[first_idx].udata)
                < 0)
                err = errno ? -errno : -ENOMEM;
            else
                cbs[first_idx].cb = NULL;
        } else {
            dyn_aio_hold_tail_t* tail = (dyn_aio_hold_tail_t*)malloc(
                sizeof(*tail) + (size_t)rem_cb * sizeof(tail->cbs[0]));
            if (!tail) {
                err = -ENOMEM;
            } else {
                uint32_t k = 0;
                pos = 0;
                tail->ncb = rem_cb;
                for (i = 0; i < ncb; i++) {
                    size_t en = pos + cbs[i].len;
                    pos = en;
                    if (en <= off || !cbs[i].cb)
                        continue;
                    tail->cbs[k++] = cbs[i];
                }
                if (queue(a, fd, buf + off, len - off, DYN_AIO_NOSEND,
                        dyn_aio_hold_tail_cb, tail)
                    < 0) {
                    free(tail);
                    err = errno ? -errno : -ENOMEM;
                } else {
                    pos = 0;
                    for (i = 0; i < ncb; i++) {
                        size_t en = pos + cbs[i].len;
                        pos = en;
                        if (en > off)
                            cbs[i].cb = NULL;
                    }
                }
            }
        }
    }
    pos = 0;
    for (i = 0; i < ncb; i++) {
        size_t en = pos + cbs[i].len;
        pos = en;
        if (cbs[i].cb)
            cbs[i].cb(a, (err && (off == 0 || en > off)) ? err : (int)cbs[i].len, NULL, 0, cbs[i].udata);
    }
    dyn_aio_hold_wipe(buf, len);
    dyn_aio_hold_recycle(buf, cap, cbs, cbcap);
}

#endif
