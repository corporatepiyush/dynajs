#include "core/dyn-meshk.h"

#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_mesh_wire: oracle failed at line %d\n", line);
    abort();
}

static void same(const uint8_t* a, size_t an, const uint8_t* b, size_t bn)
{
    if (an != bn || memcmp(a, b, an))
        fz_die(__LINE__);
}

static void netmap(const uint8_t* d, size_t n)
{
    mk_netmap_t m;
    static uint8_t buf[MK_MSG_MAX + 16];
    mk_w_t w;
    mk_peer_t p;
    uint32_t id;
    if (mk_dec_netmap(d, n, &m))
        return;
    mk_w_init(&w, buf, sizeof buf);
    mk_netmap_begin(&w, m.flags, m.version);
    while (m.nup)
        if (mk_netmap_next_peer(&m, &p) || mk_netmap_add_peer(&w, &p))
            fz_die(__LINE__);
    while (m.nrm)
        if (mk_netmap_next_removed(&m, &id) || mk_netmap_add_removed(&w, id))
            fz_die(__LINE__);
    if (!mk_netmap_done(&m) || mk_netmap_end(&w) < 0)
        fz_die(__LINE__);
    same(d, n, buf, w.n);
}

static void filter_blob(const uint8_t* d, size_t n)
{
    static uint8_t buf[70000];
    mk_filter_t* f;
    int k;
    if (mk_filter_decode(d, n, &f))
        return;
    k = mk_filter_encode(f, buf, sizeof buf);
    if (k < 0)
        fz_die(__LINE__);
    same(d, n, buf, (size_t)k);
    mk_filter_free(f);
}

int LLVMFuzzerTestOneInput(const uint8_t* d, size_t n)
{
    static uint8_t buf[MK_MSG_MAX + 16];
    mk_w_t w;
    int t, k = -1, dec = 0;
    if (n == 0 || n > MK_MSG_MAX)
        return 0;
    t = d[0];
    mk_w_init(&w, buf, sizeof buf);
    switch (t) {
    case MK_M_REGISTER: {
        mk_register_t m;
        if (mk_dec_register(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_register(&w, &m);
        break;
    }
    case MK_M_REGISTERED: {
        mk_registered_t m;
        if (mk_dec_registered(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_registered(&w, &m);
        break;
    }
    case MK_M_ERROR: {
        mk_error_t m;
        if (mk_dec_error(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_error(&w, m.code, m.msg);
        break;
    }
    case MK_M_ENDPOINTS: {
        rtc_addr ep[MK_MAX_EPS];
        uint8_t ne;
        if (mk_dec_endpoints(d, n, ep, &ne) == 0 && (dec = 1))
            k = mk_enc_endpoints(&w, ep, ne);
        break;
    }
    case MK_M_NETMAP:
        netmap(d, n);
        return 0;
    case MK_M_FILTER: {
        mk_filter_msg_t m;
        if (mk_dec_filter(d, n, &m) == 0 && (dec = 1)) {
            k = mk_enc_filter(&w, m.version, m.blob, m.blob_n);
            filter_blob(m.blob, m.blob_n);
        }
        break;
    }
    case MK_M_SIGNAL: {
        mk_signal_t m;
        if (mk_dec_signal(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_signal(&w, m.peer, m.blob, m.blob_n);
        break;
    }
    case MK_M_ROTATE: {
        mk_rotate_t m;
        if (mk_dec_rotate(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_rotate(&w, m.step, m.data, m.n);
        break;
    }
    case MK_M_KEYREQ: {
        uint32_t peer;
        if (mk_dec_keyreq(d, n, &peer) == 0 && (dec = 1))
            k = mk_enc_keyreq(&w, peer);
        break;
    }
    case MK_M_KEY: {
        mk_key_msg_t m;
        if (mk_dec_key(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_key(&w, m.peer, m.kem_pub, m.dsa_pub);
        break;
    }
    case MK_M_ROTATED: {
        mk_rotated_t m;
        if (mk_dec_rotated(d, n, &m) == 0 && (dec = 1))
            k = mk_enc_rotated(&w, m.status, m.version);
        break;
    }
    case MK_M_PING:
    case MK_M_PONG: {
        uint64_t v;
        if (mk_dec_u64(d, n, t, &v) == 0 && (dec = 1))
            k = mk_enc_u64(&w, t, v);
        break;
    }
    case MK_M_KEEPALIVE:
        if (mk_dec_empty(d, n, t) == 0 && (dec = 1))
            k = mk_enc_empty(&w, t);
        break;
    case MK_M_RELAY_SEND:
    case MK_M_RELAY_RECV:
    case MK_M_RELAY_GONE: {
        mk_relay_t m;
        if (mk_dec_relay(d, n, t, &m) == 0 && (dec = 1))
            k = mk_enc_relay(&w, t, m.peer, m.data, m.n);
        break;
    }
    case 0xF0:
        filter_blob(d + 1, n - 1);
        return 0;
    default:
        return 0;
    }
    if (dec && k < 0)
        fz_die(__LINE__);
    if (k >= 0)
        same(d, n, buf, (size_t)k);
    return 0;
}
