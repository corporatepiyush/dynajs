#include "core/dyn-meshk.h"
#include "core/dyn-dns.h"
#include "core/meshk/mk-names.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define IDS 40
#define DOMAIN "mesh.internal"

typedef struct {
    int used;
    char name[16];
} model_t;

typedef struct {
    const uint8_t* p;
    size_t n;
} in_t;

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_mesh_names: oracle failed at line %d\n", line);
    abort();
}

#define CHECK(c) ((c) ? (void)0 : fz_die(__LINE__))

static uint8_t take(in_t* in)
{
    if (!in->n)
        return 0;
    in->n--;
    return *in->p++;
}

static size_t take_name(in_t* in, char out[16])
{
    static const char al[] = "abcz09-AB._ ";
    size_t n = take(in) % 9, i;
    for (i = 0; i < n; i++)
        out[i] = al[take(in) % (sizeof al - 1)];
    out[n] = 0;
    return n;
}

static int label_ok(const char* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++)
        if (!((s[i] >= 'a' && s[i] <= 'z') || (s[i] >= '0' && s[i] <= '9') || s[i] == '-'))
            return 0;
    return n && s[0] != '-' && s[n - 1] != '-';
}

static void addr(uint32_t id, uint8_t ip4[4], uint8_t ip6[16])
{
    ip4[0] = 100;
    ip4[1] = 64;
    ip4[2] = 0;
    ip4[3] = (uint8_t)id;
    memset(ip6, 0, 16);
    ip6[0] = 0xfd;
    ip6[15] = (uint8_t)id;
}

static int owner_of(const model_t* m, const char* name)
{
    uint32_t i;
    for (i = 0; i < IDS; i++)
        if (m[i].used && !strcmp(m[i].name, name))
            return (int)i;
    return -1;
}

static void lower(char* s)
{
    for (; *s; s++)
        if (*s >= 'A' && *s <= 'Z')
            *s = (char)(*s + 32);
}

// The response keeps the query id, is marked as an answer and stays inside cap
static unsigned answered(const mk_names_t* t, const uint8_t* q, size_t qn, size_t cap, uint8_t* out, int* len)
{
    uint8_t* o = (uint8_t*)malloc(cap ? cap : 1);
    int r;
    CHECK(o != NULL);
    r = mk_names_answer(t, q, qn, o, cap);
    CHECK(r >= 0 && (size_t)r <= cap);
    *len = r;
    if (r) {
        CHECK(r >= 12 && o[0] == q[0] && o[1] == q[1] && (o[2] & 0x84) == 0x84);
        memcpy(out, o, (size_t)r < 512 ? (size_t)r : 512);
    }
    free(o);
    return r ? (unsigned)(out[6] << 8 | out[7]) : 0;
}

static size_t query(uint8_t* q, size_t cap, const char* name, unsigned type)
{
    int n = dyn_dns_build_query(0x1234, name, (uint16_t)type, q, cap);
    return n > 0 ? (size_t)n : 0;
}

static void op_set(mk_names_t* t, model_t* m, in_t* in)
{
    char name[16];
    uint8_t ip4[4], ip6[16];
    uint32_t id = take(in) % IDS;
    size_t n = take_name(in, name);
    int want = label_ok(name, n) && (owner_of(m, name) < 0 || owner_of(m, name) == (int)id), rc;
    addr(id, ip4, ip6);
    rc = mk_names_set(t, id, name, ip4, ip6);
    CHECK(want ? rc == 0 : rc != 0);
    if (want) {
        m[id].used = 1;
        memcpy(m[id].name, name, n + 1);
    }
}

static void op_ask(mk_names_t* t, const model_t* m, in_t* in)
{
    char name[16], fq[64];
    uint8_t q[320], out[512], ip4[4], ip6[16], got4[4], got6[16];
    uint32_t id = 0;
    int k, len;
    unsigned an, type, sel = take(in);
    size_t qn;
    take_name(in, name);
    snprintf(fq, sizeof fq, "%s%s", name, sel & 1 ? "." DOMAIN : "");
    k = mk_names_find(t, fq, strlen(fq), &id, got4, got6);
    {
        char low[16];
        int own;
        memcpy(low, name, sizeof low);
        lower(low);
        // one trailing dot is the root label of an unqualified name
        if (!(sel & 1) && low[0] && low[strlen(low) - 1] == '.')
            low[strlen(low) - 1] = 0;
        own = strchr(low, '.') || !low[0] ? -1 : owner_of(m, low);
        CHECK((k == 0) == (own >= 0));
        if (own >= 0) {
            addr((uint32_t)own, ip4, ip6);
            CHECK(id == (uint32_t)own && !memcmp(got4, ip4, 4) && !memcmp(got6, ip6, 16));
        }
    }
    type = sel & 2 ? DYN_DNS_T_AAAA : DYN_DNS_T_A;
    if (!(qn = query(q, sizeof q, fq, type)))
        return;
    an = answered(t, q, qn, sel & 4 ? take(in) : 512, out, &len);
    if (!(sel & 4)) {
        CHECK(len > 0 && an == (k == 0 ? 1u : 0u));
        if (an)
            CHECK(!memcmp(out + len - (type == DYN_DNS_T_A ? 4 : 16), type == DYN_DNS_T_A ? got4 : got6, type == DYN_DNS_T_A ? 4 : 16));
    }
}

static void op_reverse(mk_names_t* t, const model_t* m, in_t* in)
{
    char fq[96];
    uint8_t q[320], out[512];
    uint32_t id = take(in) % IDS;
    unsigned sel = take(in), an;
    size_t qn, i, o = 0;
    int len;
    if (sel & 1) {
        uint8_t ip4[4], ip6[16];
        addr(id, ip4, ip6);
        for (i = 16; i-- > 0;) {
            int w = snprintf(fq + o, sizeof fq - o, "%x.%x.", ip6[i] & 15, ip6[i] >> 4);
            CHECK(w > 0 && (size_t)w < sizeof fq - o);
            o += (size_t)w;
        }
        snprintf(fq + o, sizeof fq - o, "ip6.arpa");
    } else
        snprintf(fq, sizeof fq, "%u.0.64.100.in-addr.arpa", id);
    CHECK((qn = query(q, sizeof q, fq, DYN_DNS_T_PTR)) != 0);
    an = answered(t, q, qn, sel & 2 ? take(in) : 512, out, &len);
    if (!(sel & 2))
        CHECK(len > 0 && an == (m[id].used ? 1u : 0u) && (out[3] & 15) == (m[id].used ? 0 : 3));
}

static void op_raw(mk_names_t* t, in_t* in)
{
    uint8_t out[512];
    size_t cap = (size_t)take(in) * 2, qn = take(in);
    uint8_t* q;
    int len;
    if (qn > in->n)
        qn = in->n;
    q = (uint8_t*)malloc(qn ? qn : 1);
    CHECK(q != NULL);
    memcpy(q, in->p, qn);
    in->p += qn;
    in->n -= qn;
    answered(t, q, qn, cap, out, &len);
    free(q);
}

static void op_sanitize(in_t* in)
{
    char out[MK_NAME_MAX + 1], again[MK_NAME_MAX + 1];
    size_t n = take(in), o;
    char* s;
    if (n > in->n)
        n = in->n;
    s = (char*)malloc(n ? n : 1);
    CHECK(s != NULL);
    memcpy(s, in->p, n);
    in->p += n;
    in->n -= n;
    o = mk_name_sanitize(s, n, out);
    CHECK(o && o <= MK_NAME_MAX && out[o] == 0 && label_ok(out, o));
    CHECK(mk_name_sanitize(out, o, again) == o && !memcmp(out, again, o));
    free(s);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    in_t in = { data, size };
    model_t m[IDS];
    mk_names_t* t = mk_names_new(DOMAIN);
    size_t live = 0, i;
    CHECK(t != NULL);
    memset(m, 0, sizeof m);
    while (in.n) {
        switch (take(&in) % 6) {
        case 0:
            op_set(t, m, &in);
            break;
        case 1: {
            uint32_t id = take(&in) % IDS;
            CHECK((mk_names_del(t, id) == 0) == (m[id].used != 0));
            m[id].used = 0;
            break;
        }
        case 2:
            op_ask(t, m, &in);
            break;
        case 3:
            op_reverse(t, m, &in);
            break;
        case 4:
            op_raw(t, &in);
            break;
        default:
            op_sanitize(&in);
        }
    }
    for (i = 0; i < IDS; i++)
        live += m[i].used != 0;
    CHECK(mk_names_count(t) == live);
    mk_names_free(t);
    return 0;
}
