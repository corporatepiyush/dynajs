#include "core/pty/pty-int.h"

#include <signal.h>
#include <stdio.h>
#include <sys/socket.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define FZ_MAXBYTES (1u << 18)
#define FZ_MAXOPS 4096u

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_pty: oracle failed at line %d\n", line);
    abort();
}

#define FZ_CHECK(c)    \
    do {               \
        if (!(c))      \
            fz_die(__LINE__); \
    } while (0)

static uint8_t fz_byte(uint64_t stream, uint64_t i)
{
    uint64_t z = (i + stream) * 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 29)) * 0xBF58476D1CE4E5B9ULL;
    return (uint8_t)(z >> 33);
}

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_rd_t;

static unsigned fz_u8(fz_rd_t* r)
{
    return r->i < r->n ? r->p[r->i++] : 0;
}

static unsigned fz_u16(fz_rd_t* r)
{
    unsigned a = fz_u8(r);
    return a | fz_u8(r) << 8;
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_rd_t r = { data, size, 0 };
    int sv[2];
    dyn_pty_t* p;
    uint8_t buf[8192];
    uint64_t peer_sent = 0, consumed = 0, out_acc = 0, peer_got = 0;
    int peer_closed = 0, saw_eof = 0;
    unsigned ops;
    int sb;
    static int once;
    if (!once) {
        signal(SIGPIPE, SIG_IGN);
        once = 1;
    }
    if (size < 6)
        return 0;
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, sv) < 0)
        return 0;
    fcntl(sv[0], F_SETFL, fcntl(sv[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(sv[1], F_SETFL, fcntl(sv[1], F_GETFL, 0) | O_NONBLOCK);
    sb = 2048 + (int)(fz_u8(&r) % 4) * 2048;
    setsockopt(sv[0], SOL_SOCKET, SO_SNDBUF, &sb, sizeof sb);
    setsockopt(sv[1], SOL_SOCKET, SO_SNDBUF, &sb, sizeof sb);
    p = (dyn_pty_t*)calloc(1, sizeof *p);
    if (!p) {
        close(sv[0]);
        close(sv[1]);
        return 0;
    }
    p->mfd = sv[0];
    p->efd = -1;
    p->slot = -1;
    p->gen = dyn_pty_generation();
    p->rmax = 1 + (size_t)fz_u16(&r) % 20000;
    p->wmax = 1 + (size_t)fz_u16(&r) % 20000;
    for (ops = 0; ops < FZ_MAXOPS && r.i < r.n; ops++) {
        unsigned op = fz_u8(&r) % 8, k = fz_u16(&r) % 9000;
        switch (op) {
        case 0:
        case 1:
            if (peer_closed || peer_sent >= FZ_MAXBYTES)
                break;
            {
                uint8_t tmp[9000];
                unsigned i;
                ssize_t w;
                for (i = 0; i < k; i++)
                    tmp[i] = fz_byte(1, peer_sent + i);
                w = k ? write(sv[1], tmp, k) : 0;
                if (w > 0)
                    peer_sent += (uint64_t)w;
            }
            break;
        case 2: {
            int e = dyn_pty_pump(p);
            FZ_CHECK(e >= 0);
            FZ_CHECK(p->rlen <= p->rmax);
            FZ_CHECK(p->rcap >= p->rhead + p->rlen);
            break;
        }
        case 3:
        case 4: {
            ptrdiff_t n = dyn_pty_read(p, buf, k < sizeof buf ? k : sizeof buf);
            unsigned want = k < sizeof buf ? k : (unsigned)sizeof buf;
            if (want == 0) {
                FZ_CHECK(n == 0);
                break;
            }
            if (n > 0) {
                ptrdiff_t i;
                FZ_CHECK((size_t)n <= want);
                for (i = 0; i < n; i++)
                    FZ_CHECK(buf[i] == fz_byte(1, consumed + (uint64_t)i));
                consumed += (uint64_t)n;
                FZ_CHECK(consumed <= peer_sent);
            } else if (n == 0) {
                FZ_CHECK(peer_closed && consumed == peer_sent);
                saw_eof = 1;
            } else {
                FZ_CHECK(n == -EAGAIN);
                FZ_CHECK(p->rlen == 0);
            }
            break;
        }
        case 5: {
            uint8_t tmp[9000];
            unsigned i;
            uint64_t acc0 = p->accepted;
            size_t q0 = p->wlen;
            int e;
            if (out_acc >= FZ_MAXBYTES)
                break;
            for (i = 0; i < k; i++)
                tmp[i] = fz_byte(2, out_acc + i);
            e = dyn_pty_write(p, tmp, k);
            if (e == 0) {
                out_acc += k;
                FZ_CHECK(p->accepted == out_acc);
            } else if (e == -ENOBUFS) {
                FZ_CHECK(k > p->wmax || q0 > p->wmax - k);
                FZ_CHECK(p->accepted == acc0 && p->wlen == q0);
            } else {
                FZ_CHECK(e == -EIO && peer_closed);
                FZ_CHECK(p->accepted == acc0 || p->accepted <= acc0 + k);
                out_acc = p->accepted;
            }
            FZ_CHECK(p->wlen <= p->wmax);
            break;
        }
        case 6: {
            ptrdiff_t q = dyn_pty_flush(p);
            if (q >= 0)
                FZ_CHECK((size_t)q == p->wlen);
            else
                FZ_CHECK(peer_closed);
            break;
        }
        default: {
            ssize_t n = read(sv[1], buf, k < sizeof buf ? k : sizeof buf);
            if (n > 0) {
                ssize_t i;
                for (i = 0; i < n; i++)
                    FZ_CHECK(buf[i] == fz_byte(2, peer_got + (uint64_t)i));
                peer_got += (uint64_t)n;
                FZ_CHECK(peer_got <= p->delivered);
            }
            if (op == 7 && k % 7 == 0 && !peer_closed) {
                shutdown(sv[1], SHUT_WR);
                peer_closed = 1;
            }
            break;
        }
        }
        FZ_CHECK(p->accepted == p->delivered + p->wlen || peer_closed);
        FZ_CHECK(p->delivered >= peer_got);
    }
    if (!peer_closed) {
        int guard;
        for (guard = 0; guard < 1 << 16 && (p->wlen || peer_got < p->delivered); guard++) {
            ssize_t n;
            dyn_pty_flush(p);
            n = read(sv[1], buf, sizeof buf);
            if (n > 0) {
                ssize_t i;
                for (i = 0; i < n; i++)
                    FZ_CHECK(buf[i] == fz_byte(2, peer_got + (uint64_t)i));
                peer_got += (uint64_t)n;
            }
        }
        FZ_CHECK(p->wlen == 0 && p->delivered == p->accepted && peer_got == p->accepted);
    }
    {
        int guard;
        for (guard = 0; guard < 1 << 16 && consumed < peer_sent; guard++) {
            ptrdiff_t n;
            if (guard & 1)
                dyn_pty_pump(p);
            n = dyn_pty_read(p, buf, sizeof buf);
            if (n > 0) {
                ptrdiff_t i;
                for (i = 0; i < n; i++)
                    FZ_CHECK(buf[i] == fz_byte(1, consumed + (uint64_t)i));
                consumed += (uint64_t)n;
            }
        }
        FZ_CHECK(consumed == peer_sent);
    }
    (void)saw_eof;
    dyn_pty_free(p);
    close(sv[1]);
    return 0;
}
