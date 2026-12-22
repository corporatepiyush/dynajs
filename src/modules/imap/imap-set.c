#include "imap-set.h"
#include "core/dyn-imapk.h"

#include <stdlib.h>
#include <string.h>

int imap_set_expand(const char* s, size_t n, uint32_t** out, size_t* cnt, size_t cap)
{
    size_t nr = 0, i, k = 0;
    uint64_t total = 0;
    imapk_range_t one, *rg;
    uint32_t* v;
    *out = NULL;
    *cnt = 0;
    if (imapk_seqset_parse(s, n, 0, &one, 1, &nr) != IMAPK_OK)
        return -1;
    rg = (imapk_range_t*)malloc(nr * sizeof *rg);
    if (!rg)
        return -2;
    imapk_seqset_parse(s, n, 0, rg, nr, &nr);
    for (i = 0; i < nr; i++)
        total += (uint64_t)(rg[i].hi > rg[i].lo ? rg[i].hi - rg[i].lo : rg[i].lo - rg[i].hi) + 1u;
    if (total > cap) {
        free(rg);
        return -3;
    }
    v = (uint32_t*)malloc((total ? total : 1) * sizeof *v);
    if (!v) {
        free(rg);
        return -2;
    }
    for (i = 0; i < nr; i++) {
        uint32_t lo = rg[i].lo < rg[i].hi ? rg[i].lo : rg[i].hi, hi = rg[i].lo < rg[i].hi ? rg[i].hi : rg[i].lo, x;
        for (x = lo;; x++) {
            v[k++] = x;
            if (x == hi)
                break;
        }
    }
    free(rg);
    *out = v;
    *cnt = k;
    return 0;
}

int imap_u32_append(uint32_t** v, size_t* n, size_t* capn, const uint32_t* add, size_t k, size_t cap)
{
    size_t need;
    if (k > cap || *n > cap - k)
        return -3;
    need = *n + k;
    if (need > *capn) {
        size_t nc = *capn ? *capn : 16;
        uint32_t* q;
        while (nc < need)
            nc = nc > cap / 2 ? cap : nc * 2;
        q = (uint32_t*)realloc(*v, (nc ? nc : 1) * sizeof *q);
        if (!q)
            return -2;
        *v = q;
        *capn = nc;
    }
    if (k)
        memcpy(*v + *n, add, k * sizeof *add);
    *n = need;
    return 0;
}
