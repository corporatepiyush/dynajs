#ifndef TEXTK_BPE_MODEL_H
#define TEXTK_BPE_MODEL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef struct {
    uint32_t a;
    uint32_t b;
    uint32_t nid;
} rmerge_t;

typedef struct {
    char name[16];
    uint32_t id;
} rtok_t;

typedef struct {
    rtok_t tok[96];
    size_t ntok;
    rmerge_t mg[96];
    size_t nmg;
    char prefix[4];
    char suffix[8];
    int has_unk;
    int fuse;
    int byte_fb;
} rmodel_t;

static int r_find(const rmodel_t* m, const char* s, size_t n, uint32_t* id)
{
    size_t i;
    int hit = 0;
    for (i = 0; i < m->ntok; i++)
        if (strlen(m->tok[i].name) == n && memcmp(m->tok[i].name, s, n) == 0) {
            *id = m->tok[i].id;
            hit = 1;
        }
    return hit;
}

static int r_merge(const rmodel_t* m, uint32_t a, uint32_t b, uint32_t* rank, uint32_t* nid)
{
    size_t i;
    int hit = 0;
    for (i = 0; i < m->nmg; i++)
        if (m->mg[i].a == a && m->mg[i].b == b) {
            *rank = (uint32_t)i;
            *nid = m->mg[i].nid;
            hit = 1;
        }
    return hit;
}

typedef struct {
    uint32_t id;
    long prev;
    long next;
    size_t len;
} rsym_t;

static size_t r_word(const rmodel_t* m, const char* w, uint32_t* ids, size_t* lens)
{
    rsym_t sy[128];
    struct {
        uint32_t rank, pos, nid;
        int live;
    } q[512];
    size_t nq = 0, ns = 0, i, n = strlen(w), pending = 0, k, out = 0;
    int in_unk = 0;
    uint32_t unk_id = 99, tid;
    r_find(m, "[UNK]", 5, &unk_id);
    for (i = 0; i < n; i++) {
        char buf[32];
        size_t l = 0;
        int first = i == 0, last = i + 1 == n;
        if (!first) {
            memcpy(buf, m->prefix, strlen(m->prefix));
            l = strlen(m->prefix);
        }
        buf[l++] = w[i];
        if (last) {
            memcpy(buf + l, m->suffix, strlen(m->suffix));
            l += strlen(m->suffix);
        }
        if (r_find(m, buf, l, &tid)) {
            if (in_unk) {
                sy[ns].id = unk_id;
                sy[ns].len = pending;
                ns++;
                in_unk = 0;
            }
            sy[ns].id = tid;
            sy[ns].len = 1;
            ns++;
            continue;
        }
        if (m->byte_fb) {
            static const char HEX[] = "0123456789ABCDEF";
            uint32_t by[16];
            for (k = 0; k < l; k++) {
                char code[6] = { '<', '0', 'x', HEX[(uint8_t)buf[k] >> 4], HEX[(uint8_t)buf[k] & 15], '>' };
                if (!r_find(m, code, 6, &by[k]))
                    break;
            }
            if (k == l) {
                for (k = 0; k < l; k++) {
                    sy[ns].id = by[k];
                    sy[ns].len = 1;
                    ns++;
                }
                continue;
            }
        }
        if (m->has_unk) {
            if (in_unk && m->fuse) {
                pending += 1;
            } else {
                if (in_unk) {
                    sy[ns].id = unk_id;
                    sy[ns].len = pending;
                    ns++;
                }
                in_unk = 1;
                pending = 1;
            }
        }
    }
    if (in_unk) {
        sy[ns].id = unk_id;
        sy[ns].len = pending;
        ns++;
    }
    for (i = 0; i < ns; i++) {
        sy[i].prev = (long)i - 1;
        sy[i].next = i + 1 < ns ? (long)i + 1 : -1;
    }
    for (i = 0; i + 1 < ns; i++) {
        uint32_t rk, nd;
        if (r_merge(m, sy[i].id, sy[i + 1].id, &rk, &nd)) {
            q[nq].rank = rk;
            q[nq].pos = (uint32_t)i;
            q[nq].nid = nd;
            q[nq].live = 1;
            nq++;
        }
    }
    for (;;) {
        size_t best = (size_t)-1;
        uint32_t rk, nd;
        long np;
        for (i = 0; i < nq; i++)
            if (q[i].live && (best == (size_t)-1 || q[i].rank < q[best].rank || (q[i].rank == q[best].rank && q[i].pos < q[best].pos)))
                best = i;
        if (best == (size_t)-1)
            break;
        q[best].live = 0;
        {
            uint32_t pos = q[best].pos, qn = q[best].nid;
            if (sy[pos].len == 0 || sy[pos].next == -1)
                continue;
            np = sy[pos].next;
            if (!r_merge(m, sy[pos].id, sy[np].id, &rk, &nd) || nd != qn)
                continue;
            sy[pos].id = qn;
            sy[pos].len += sy[np].len;
            sy[pos].next = sy[np].next;
            sy[np].len = 0;
            if (sy[np].next > -1 && (size_t)sy[np].next < ns)
                sy[sy[np].next].prev = (long)pos;
            if (sy[pos].prev >= 0 && r_merge(m, sy[sy[pos].prev].id, sy[pos].id, &rk, &nd)) {
                q[nq].rank = rk;
                q[nq].pos = (uint32_t)sy[pos].prev;
                q[nq].nid = nd;
                q[nq].live = 1;
                nq++;
            }
            if (sy[pos].next >= 0 && r_merge(m, sy[pos].id, sy[sy[pos].next].id, &rk, &nd)) {
                q[nq].rank = rk;
                q[nq].pos = pos;
                q[nq].nid = nd;
                q[nq].live = 1;
                nq++;
            }
        }
    }
    for (k = 0; k < ns; k++)
        if (sy[k].len) {
            ids[out] = sy[k].id;
            lens[out] = sy[k].len;
            out++;
        }
    return out;
}

#endif
