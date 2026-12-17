#include "pty-int.h"

#define PTY_FIRST_CAP 4096u
#define PTY_CHUNK 65536u
#define PTY_PUMP_SPAN (256u * 1024u)
#define PTY_SHRINK_CAP (256u * 1024u)

static int pty_grow(uint8_t** buf, size_t* cap, size_t head, size_t len, size_t max, size_t need)
{
    size_t nc;
    uint8_t* nb;
    if (*cap - head - len >= need)
        return 0;
    if (head && len + need <= *cap) {
        memmove(*buf, *buf + head, len);
        return 1;
    }
    nc = *cap ? *cap : PTY_FIRST_CAP;
    while (nc < len + need && nc < max)
        nc *= 2;
    if (nc > max)
        nc = max;
    if (nc < len + need)
        return -1;
    if (head) {
        nb = (uint8_t*)malloc(nc);
        if (!nb)
            return -2;
        memcpy(nb, *buf + head, len);
        free(*buf);
    } else {
        nb = (uint8_t*)realloc(*buf, nc);
        if (!nb)
            return -2;
    }
    *buf = nb;
    *cap = nc;
    return 1;
}

static int pty_errno_is_hup(int e)
{
    return e == EIO || e == EPIPE || e == ECONNRESET || e == EBADF || e == ENXIO;
}

size_t dyn_pty_buffered(const dyn_pty_t* p)
{
    return p->rlen;
}

size_t dyn_pty_room(const dyn_pty_t* p)
{
    return p->rmax - p->rlen;
}

int dyn_pty_eof(const dyn_pty_t* p)
{
    return p->hup;
}

size_t dyn_pty_queued(const dyn_pty_t* p)
{
    return p->wlen;
}

uint64_t dyn_pty_accepted(const dyn_pty_t* p)
{
    return p->accepted;
}

uint64_t dyn_pty_delivered(const dyn_pty_t* p)
{
    return p->delivered;
}

int dyn_pty_pump(dyn_pty_t* p)
{
    size_t span = 0, chunk = PTY_FIRST_CAP;
    while (!p->hup && p->mfd >= 0 && span < PTY_PUMP_SPAN) {
        size_t room = p->rmax - p->rlen, want;
        ssize_t r;
        int g;
        if (room == 0)
            return 0;
        want = room < chunk ? room : chunk;
        g = pty_grow(&p->rbuf, &p->rcap, p->rhead, p->rlen, p->rmax, want);
        if (g < 0)
            return g == -2 ? -ENOMEM : 0;
        if (g == 1)
            p->rhead = 0;
        r = read(p->mfd, p->rbuf + p->rhead + p->rlen, want);
        if (r > 0) {
            p->rlen += (size_t)r;
            span += (size_t)r;
            if ((size_t)r == want && chunk < PTY_CHUNK)
                chunk *= 2;
            continue;
        }
        if (r == 0) {
            p->hup = 1;
            return 1;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return 0;
        if (pty_errno_is_hup(errno)) {
            p->hup = 1;
            return 1;
        }
        return -errno;
    }
    return p->hup ? 1 : 0;
}

ptrdiff_t dyn_pty_read(dyn_pty_t* p, void* dst, size_t n)
{
    if (n == 0)
        return 0;
    if (p->rlen) {
        size_t k = n < p->rlen ? n : p->rlen;
        memcpy(dst, p->rbuf + p->rhead, k);
        p->rhead += k;
        p->rlen -= k;
        if (p->rlen == 0) {
            p->rhead = 0;
            if (p->rcap > PTY_SHRINK_CAP) {
                free(p->rbuf);
                p->rbuf = NULL;
                p->rcap = 0;
            }
        }
        return (ptrdiff_t)k;
    }
    if (p->hup || p->mfd < 0)
        return 0;
    for (;;) {
        ssize_t r = read(p->mfd, dst, n);
        if (r > 0)
            return (ptrdiff_t)r;
        if (r == 0) {
            p->hup = 1;
            return 0;
        }
        if (errno == EINTR)
            continue;
        if (errno == EAGAIN || errno == EWOULDBLOCK)
            return -EAGAIN;
        if (pty_errno_is_hup(errno)) {
            p->hup = 1;
            return 0;
        }
        return -errno;
    }
}

static int pty_queue(dyn_pty_t* p, const uint8_t* src, size_t n)
{
    int g;
    if (n == 0)
        return 0;
    g = pty_grow(&p->wbuf, &p->wcap, p->whead, p->wlen, p->wmax, n);
    if (g < 0)
        return g == -2 ? -ENOMEM : -ENOBUFS;
    if (g == 1 && p->whead)
        p->whead = 0;
    memcpy(p->wbuf + p->whead + p->wlen, src, n);
    p->wlen += n;
    return 0;
}

ptrdiff_t dyn_pty_flush(dyn_pty_t* p)
{
    while (p->wlen) {
        ssize_t r;
        if (p->mfd < 0 || p->hup)
            return -EIO;
        r = write(p->mfd, p->wbuf + p->whead, p->wlen);
        if (r > 0) {
            p->whead += (size_t)r;
            p->wlen -= (size_t)r;
            p->delivered += (uint64_t)r;
            if (p->wlen == 0)
                p->whead = 0;
            continue;
        }
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
            break;
        if (r < 0 && pty_errno_is_hup(errno)) {
            p->hup = 1;
            return -EIO;
        }
        return r < 0 ? -errno : -EIO;
    }
    return (ptrdiff_t)p->wlen;
}

int dyn_pty_write(dyn_pty_t* p, const void* src, size_t n)
{
    const uint8_t* s = (const uint8_t*)src;
    ptrdiff_t q;
    if (p->mfd < 0 || p->hup)
        return -EIO;
    if (n > p->wmax || p->wlen > p->wmax - n)
        return -ENOBUFS;
    if (n == 0)
        return 0;
    if (p->wlen == 0) {
        while (n) {
            ssize_t r = write(p->mfd, s, n);
            if (r > 0) {
                s += r;
                n -= (size_t)r;
                p->accepted += (uint64_t)r;
                p->delivered += (uint64_t)r;
                continue;
            }
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK))
                break;
            if (r < 0 && pty_errno_is_hup(errno)) {
                p->hup = 1;
                return -EIO;
            }
            return r < 0 ? -errno : -EIO;
        }
        if (n == 0)
            return 0;
    }
    {
        int e = pty_queue(p, s, n);
        if (e < 0)
            return e;
        p->accepted += (uint64_t)n;
    }
    q = dyn_pty_flush(p);
    return q < 0 ? (int)q : 0;
}
