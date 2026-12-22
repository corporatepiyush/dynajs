#include "core/dyn-meshk.h"

#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_mesh_coord: oracle failed at line %d\n", line);
    abort();
}

typedef struct {
    const uint8_t* p;
    size_t n, i;
} in_t;

static unsigned take(in_t* in)
{
    return in->i < in->n ? in->p[in->i++] : 0;
}

static unsigned below(in_t* in, unsigned m)
{
    return m ? take(in) % m : 0;
}

enum { MAXN = 24, MAXH = 256, MAXK = 8, MAXC = 6 };

typedef struct {
    int alive, tagged, user, online, nep;
    uint32_t id;
    uint8_t pub[32], fp[32];
    rtc_addr ep[3];
} mnode_t;

typedef struct {
    uint8_t key[32];
    int user, tagged, reusable, used, revoked;
} mkey_t;

typedef struct {
    mk_view_t* v;
    mk_cursor_t cur;
    uint32_t id;
} client_t;

static const char* const USERS[] = { "alice", "bob", "carol" };
static const char* const NAMES[] = { "Host One", "host-one", "", "A", "a", "x_y", "very-long-name-very-long-name-very-long-name-very-long-name-xxxxxxxx", "Ünï" };

static void pubfor(uint8_t pub[32], unsigned n)
{
    memset(pub, 0, 32);
    pub[0] = (uint8_t)n;
    pub[3] = 1;
    pub[1] = (uint8_t)(n >> 8);
    pub[2] = 0x55;
    pub[31] = 0x40;
}

/* what a verified session would report; bad 1 claims another post-quantum key, bad 2 is not proven at all */
static mk_auth_t who_is(const uint8_t pub[32], const uint8_t fp[32], unsigned bad)
{
    mk_auth_t a;
    memcpy(a.x_pub, pub, 32);
    memcpy(a.fp, fp, 32);
    if (bad == 1)
        a.fp[31] ^= 1;
    a.ok = bad != 2;
    return a;
}

static void fpfor(uint8_t fp[32], const uint8_t pub[32])
{
    int i;
    for (i = 0; i < 32; i++)
        fp[i] = (uint8_t)(pub[i] ^ 0xa5);
}

static int model_visible(int pol, const mnode_t* a, const mnode_t* b)
{
    switch (pol) {
    case 0:
        return 1;
    case 1:
        return 0;
    case 2:
        return !a->tagged && !b->tagged && ((a->user == 0 && b->user == 1) || (a->user == 1 && b->user == 0));
    default:
        return a->tagged != b->tagged;
    }
}

static mk_policy_t* preset(int pol)
{
    mk_policy_t* p = mk_policy_new();
    const char* own[] = { "alice", "bob", "carol" };
    const char* s2[] = { "alice" }, *d2[] = { "bob:*" }, *s3[] = { "autogroup:tagged" }, *d3[] = { "autogroup:member:*" };
    if (!p)
        return NULL;
    mk_policy_tag_owner(p, "tag:t", own, 3);
    if (pol == 2)
        mk_policy_rule(p, NULL, s2, 1, d2, 1);
    if (pol == 3)
        mk_policy_rule(p, NULL, s3, 1, d3, 1);
    mk_policy_prepare(p);
    return p;
}

static void sync_client(mk_coord_t* c, client_t* cl)
{
    uint8_t buf[8192];
    int n, guard = 0;
    while ((n = mk_coord_netmap(c, cl->id, &cl->cur, buf, sizeof buf)) != 0) {
        if (n < 0 || guard++ > 100000)
            fz_die(__LINE__);
        if (mk_view_apply(cl->v, buf, (size_t)n))
            fz_die(__LINE__);
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    in_t in = { data, size, 0 };
    mk_coord_cfg_t cfg = { "mesh", MAXN, 0, 0, 0x6d65736821ULL };
    mk_coord_t* c = mk_coord_new(&cfg);
    mk_policy_t* pols[4] = { NULL, NULL, NULL, NULL };
    mnode_t nodes[MAXH];
    mkey_t keys[MAXK];
    client_t cl[MAXC];
    int nk = 0, nn = 0, ncl = 0, pol = 0, i, j, steps = 0, pubctr = 1;
    uint64_t now = 1000;
    memset(nodes, 0, sizeof nodes);
    memset(cl, 0, sizeof cl);
    if (!c)
        return 0;
    for (i = 1; i < 4; i++)
        pols[i] = preset(i);
    while (in.i < size && steps++ < 200) {
        unsigned op = below(&in, 10);
        now += 10;
        if (op == 0 && nk < MAXK) {
            mkey_t* k = &keys[nk];
            memset(k, 0, sizeof *k);
            k->key[0] = (uint8_t)(0xA0 + nk);
            k->key[7] = (uint8_t)(nk + 1);
            k->user = (int)below(&in, 3);
            k->tagged = below(&in, 3) == 0;
            k->reusable = (int)below(&in, 2);
            {
                const char* tg[] = { "tag:t" };
                int rc = mk_coord_authkey_add(c, k->key, USERS[k->user], k->tagged ? tg : NULL, (size_t)k->tagged, k->reusable, 0, 0);
                if (rc)
                    fz_die(__LINE__);
            }
            nk++;
        } else if (op == 1 && nk && nn < MAXH) {
            int ki = (int)below(&in, (unsigned)nk), want, code = 0, rc;
            mk_register_t reg;
            mk_registered_t out;
            memset(&reg, 0, sizeof reg);
            memcpy(reg.authkey, keys[ki].key, 32);
            {
                const char* nm = NAMES[below(&in, 8)];
                reg.name_n = (uint8_t)(strlen(nm) > 63 || strpbrk(nm, "\xc3") ? 0 : strlen(nm));
                memcpy(reg.name, nm, reg.name_n);
            }
            if (below(&in, 2)) {
                reg.nep = 1;
                reg.ep[0].fam = 4;
                reg.ep[0].port = (uint16_t)(1 + below(&in, 60000));
                reg.ep[0].ip[0] = 10;
            }
            {
                uint8_t pub[32], fp[32];
                mk_auth_t who;
                pubfor(pub, (unsigned)pubctr++);
                fpfor(fp, pub);
                who = who_is(pub, fp, 0);
                want = !keys[ki].revoked && (keys[ki].reusable || !keys[ki].used);
                {
                    int live = 0;
                    for (j = 0; j < nn; j++)
                        live += nodes[j].alive;
                    if (live >= MAXN)
                        want = 0;
                }
                rc = mk_coord_register(c, &who, &reg, now, &out, &code);
                if ((rc == 0) != want)
                    fz_die(__LINE__);
                if (rc == 0) {
                    mnode_t* m;
                    m = &nodes[nn++];
                    memset(m, 0, sizeof *m);
                    m->alive = 1;
                    m->online = 1;
                    m->id = out.id;
                    memcpy(m->pub, pub, 32);
                    memcpy(m->fp, fp, 32);
                    m->tagged = keys[ki].tagged;
                    m->user = keys[ki].user;
                    keys[ki].used = 1;
                    if (mk_coord_find_pub(c, pub) != out.id)
                        fz_die(__LINE__);
                }
            }
        } else if (op == 2 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            mk_register_t reg;
            mk_registered_t out;
            int code = 0, rc;
            unsigned bad = below(&in, 3);
            mk_auth_t who = who_is(m->pub, m->fp, bad);
            memset(&reg, 0, sizeof reg);
            rc = mk_coord_register(c, &who, &reg, now, &out, &code);
            if (m->alive && !bad ? (rc != 0 || out.id != m->id) : rc == 0)
                fz_die(__LINE__);
            if (m->alive && !bad)
                m->online = 1;
        } else if (op == 3 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            int rc = mk_coord_remove(c, m->id);
            if ((rc == 0) != m->alive)
                fz_die(__LINE__);
            m->alive = 0;
        } else if (op == 4 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            rtc_addr ep[2];
            unsigned n = below(&in, 3);
            memset(ep, 0, sizeof ep);
            for (j = 0; j < 2; j++) {
                ep[j].fam = 4;
                ep[j].port = (uint16_t)(1 + below(&in, 60000));
                ep[j].ip[0] = 192;
            }
            if ((mk_coord_set_eps(c, m->id, ep, n) == 0) != m->alive)
                fz_die(__LINE__);
        } else if (op == 5 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            int on = (int)below(&in, 2);
            if ((mk_coord_set_online(c, m->id, on, now) == 0) != m->alive)
                fz_die(__LINE__);
            if (m->alive)
                m->online = on;
        } else if (op == 6 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            uint8_t np[32], nf[32];
            unsigned bad = below(&in, 6);
            mk_auth_t old = who_is(m->pub, m->fp, bad < 3 ? bad : 0), fresh;
            pubfor(np, (unsigned)pubctr++);
            fpfor(nf, np);
            fresh = who_is(np, nf, bad == 3 ? 2u : 0u);
            if ((mk_coord_rotate(c, &old, &fresh) == 0) != (m->alive && bad != 1 && bad != 2 && bad != 3))
                fz_die(__LINE__);
            if (m->alive && bad != 1 && bad != 2 && bad != 3) {
                if (mk_coord_find_pub(c, m->pub) != 0 || mk_coord_find_pub(c, np) != m->id)
                    fz_die(__LINE__);
                memcpy(m->pub, np, 32);
                memcpy(m->fp, nf, 32);
            }
        } else if (op == 7) {
            pol = (int)below(&in, 4);
            mk_coord_set_policy(c, pols[pol]);
        } else if (op == 8 && nn) {
            mnode_t* m = &nodes[below(&in, (unsigned)nn)];
            client_t* k = NULL;
            for (i = 0; i < ncl; i++)
                if (cl[i].id == m->id)
                    k = &cl[i];
            if (!m->alive)
                continue;
            if (!k && ncl < MAXC) {
                k = &cl[ncl++];
                k->v = mk_view_new(NULL, NULL);
                k->id = m->id;
                mk_cursor_init(&k->cur);
            }
            if (k) {
                size_t it = 0;
                const mk_peer_t* pp;
                int cnt = 0, want = 0;
                sync_client(c, k);
                for (j = 0; j < nn; j++) {
                    mk_peer_t truth;
                    const mk_peer_t* got;
                    if (!nodes[j].alive || nodes[j].id == m->id || !model_visible(pol, m, &nodes[j]))
                        continue;
                    want++;
                    got = mk_view_by_id(k->v, nodes[j].id);
                    if (!got || mk_coord_get(c, nodes[j].id, &truth) || !mk_peer_eq(got, &truth) || !mk_view_by_pub(k->v, nodes[j].pub))
                        fz_die(__LINE__);
                }
                while ((pp = mk_view_next(k->v, &it)) != NULL)
                    cnt++;
                if (cnt != want || (int)mk_view_count(k->v) != want)
                    fz_die(__LINE__);
            }
        } else if (op == 9) {
            int live = 0;
            for (j = 0; j < nn; j++)
                live += nodes[j].alive;
            if ((int)mk_coord_count(c) != live)
                fz_die(__LINE__);
            for (i = 0; i < nn; i++) {
                mk_peer_t a;
                if (!nodes[i].alive)
                    continue;
                if (mk_coord_get(c, nodes[i].id, &a) || memcmp(a.pub, nodes[i].pub, 32) || memcmp(a.fp, nodes[i].fp, 32) || !!(a.flags & MK_PF_ONLINE) != nodes[i].online)
                    fz_die(__LINE__);
                for (j = i + 1; j < nn; j++) {
                    mk_peer_t b;
                    if (!nodes[j].alive || mk_coord_get(c, nodes[j].id, &b))
                        continue;
                    if (!strcmp(a.name, b.name) || !memcmp(a.ip4, b.ip4, 4) || !memcmp(a.ip6, b.ip6, 16) || a.id == b.id)
                        fz_die(__LINE__);
                }
                {
                    uint32_t j2 = nodes[i].id;
                    uint8_t q[512], o[512];
                    size_t qn = 0;
                    int an;
                    memset(q, 0, 12);
                    q[5] = 1;
                    qn = 12;
                    q[qn++] = (uint8_t)a.name_n;
                    memcpy(q + qn, a.name, a.name_n);
                    qn += a.name_n;
                    q[qn++] = 0;
                    q[qn++] = 0;
                    q[qn++] = 1;
                    q[qn++] = 0;
                    q[qn++] = 1;
                    an = mk_coord_dns(c, q, qn, o, sizeof o);
                    if (an < 12 + 5 || (o[3] & 15) != 3 - 3 || o[7] != 1 || memcmp(o + an - 4, a.ip4, 4))
                        fz_die(__LINE__);
                    (void)j2;
                }
            }
        }
    }
    for (i = 0; i < ncl; i++)
        mk_view_free(cl[i].v);
    mk_coord_free(c);
    for (i = 1; i < 4; i++)
        mk_policy_free(pols[i]);
    return 0;
}
