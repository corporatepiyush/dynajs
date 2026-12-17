#include "pr-int.h"

void* pr_mem(const pr_cfg_t* c, void* p, size_t n)
{
    if (c && c->alloc)
        return c->alloc(p, n);
    if (!n) {
        free(p);
        return NULL;
    }
    return realloc(p, n);
}

int pr_grow(const pr_cfg_t* c, void** p, size_t* cap, size_t need, size_t esz)
{
    size_t nc;
    void* np;
    if (need <= *cap)
        return 0;
    nc = *cap ? *cap : 16;
    while (nc < need) {
        if (nc > SIZE_MAX / 2)
            return PR_E_NOMEM;
        nc *= 2;
    }
    if (nc > SIZE_MAX / esz)
        return PR_E_NOMEM;
    if (*p && *cap * esz >= PR_COPY_GROW) {
        np = pr_mem(c, NULL, nc * esz);
        if (!np)
            return PR_E_NOMEM;
        memcpy(np, *p, *cap * esz);
        (void)pr_mem(c, *p, 0);
    } else {
        np = pr_mem(c, *p, nc * esz);
        if (!np)
            return PR_E_NOMEM;
    }
    *p = np;
    *cap = nc;
    return 0;
}

uint32_t pr_fold(uint32_t cp)
{
    if (cp < 0x80)
        return cp >= 'A' && cp <= 'Z' ? cp + 32 : cp;
    if (cp >= 0xC0 && cp <= 0xDE && cp != 0xD7)
        return cp + 32;
    if (cp >= 0x391 && cp <= 0x3A9 && cp != 0x3A2)
        return cp + 32;
    if (cp >= 0x410 && cp <= 0x42F)
        return cp + 32;
    if (cp >= 0x400 && cp <= 0x40F)
        return cp + 80;
    return cp;
}

int pr_class(uint32_t cp)
{
    if (cp < 0x80) {
        if (cp == ' ' || cp == '\t')
            return PR_K_WS;
        if (cp == '/' || cp == '\\')
            return PR_K_PATH;
        if (cp == '_' || cp == '-' || cp == '.' || cp == ':' || cp == ',' || cp == ';' || cp == '|')
            return PR_K_DELIM;
        if (cp >= 'a' && cp <= 'z')
            return PR_K_LOWER;
        if (cp >= 'A' && cp <= 'Z')
            return PR_K_UPPER;
        if (cp >= '0' && cp <= '9')
            return PR_K_DIGIT;
        return PR_K_OTHER;
    }
    return pr_fold(cp) != cp ? PR_K_UPPER : PR_K_LOWER;
}

static const int8_t bon_tab[8][7] = {
    { 8, 0, 0, 0, 8, 8, 8 },
    { 0, 0, 0, 0, 0, 0, 0 },
    { 8, 0, 0, 0, 8, 8, 8 },
    { 8, 0, 0, 0, 8, 8, 8 },
    { 7, 0, 0, 0, 7, 7, 7 },
    { 0, 0, 0, 0, 0, 6, 5 },
    { 0, 0, 0, 0, 0, 0, 5 },
    { 0, 0, 0, 0, 0, 0, 0 },
};


int pr_fz_new(pr_fz_t** out, const pr_cfg_t* cfg, const uint8_t* q, size_t n)
{
    pr_fz_t* fz;
    size_t i = 0, k = 0;
    int sens = 0;
    uint32_t cp;
    uint32_t tmp[PR_FZ_QMAX];
    *out = NULL;
    while (i < n) {
        size_t l;
        if (q[i] < 0x80) {
            cp = q[i];
            l = 1;
        } else {
            cp = uw_decode(q + i, n - i, &l);
        }
        if (k == PR_FZ_QMAX)
            return PR_E_BIG;
        tmp[k++] = cp;
        if (pr_fold(cp) != cp)
            sens = 1;
        i += l;
    }
    fz = (pr_fz_t*)pr_mem(cfg, NULL, sizeof *fz);
    if (!fz)
        return PR_E_NOMEM;
    memset(fz, 0, sizeof *fz);
    if (cfg)
        fz->c = *cfg;
    fz->qn = k;
    fz->sensitive = sens;
    for (i = 0; i < k; i++)
        fz->q[i] = sens ? tmp[i] : pr_fold(tmp[i]);
    *out = fz;
    return 0;
}

void pr_fz_free(pr_fz_t* fz)
{
    if (!fz)
        return;
    (void)pr_mem(&fz->c, fz->tab, 0);
    (void)pr_mem(&fz->c, fz, 0);
}

size_t pr_fz_len(const pr_fz_t* fz)
{
    return fz->qn;
}

static const uint8_t k_ascii[128] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 3, 3, 3, 2,
    6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 3, 3, 0, 0, 0, 0,
    0, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5,
    5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 5, 0, 2, 0, 0, 3,
    0, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 4, 0, 3, 0, 0, 0,
};

static const uint8_t k_fold[128] = {
    0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15,
    16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 27, 28, 29, 30, 31,
    32, 33, 34, 35, 36, 37, 38, 39, 40, 41, 42, 43, 44, 45, 46, 47,
    48, 49, 50, 51, 52, 53, 54, 55, 56, 57, 58, 59, 60, 61, 62, 63,
    64, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 91, 92, 93, 94, 95,
    96, 97, 98, 99, 100, 101, 102, 103, 104, 105, 106, 107, 108, 109, 110, 111,
    112, 113, 114, 115, 116, 117, 118, 119, 120, 121, 122, 123, 124, 125, 126, 127,
};

static size_t decode(pr_fz_t* fz, const uint8_t* s, size_t n, uint32_t* total)
{
    size_t i = 0, k = 0;
    uint32_t cnt = 0;
    int pk = -1;
    while (i < n) {
        uint8_t b = s[i];
        if (b < 0x80) {
            if (k < PR_FZ_SMAX) {
                int ck = k_ascii[b];
                fz->cps[k] = fz->sensitive ? b : k_fold[b];
                fz->bon[k] = bon_tab[pk + 1][ck];
                pk = ck;
                k++;
            }
            cnt++;
            i++;
        } else {
            uint32_t cp;
            size_t l;
            cp = uw_decode(s + i, n - i, &l);
            if (k < PR_FZ_SMAX) {
                int ck = pr_class(cp);
                fz->cps[k] = fz->sensitive ? cp : pr_fold(cp);
                fz->bon[k] = bon_tab[pk + 1][ck];
                pk = ck;
                k++;
            }
            cnt++;
            i += l;
        }
    }
    *total = cnt;
    return k;
}

static int subseq(const pr_fz_t* fz, size_t k)
{
    size_t i = 0, j;
    for (j = 0; j < k && i < fz->qn; j++)
        if (fz->cps[j] == fz->q[i])
            i++;
    return i == fz->qn;
}

static int32_t imax(int32_t a, int32_t b)
{
    return a > b ? a : b;
}

static void dp_row0(const pr_fz_t* fz, size_t k, int32_t* cur)
{
    uint32_t c0 = fz->q[0];
    size_t j;
    for (j = 0; j < k; j++)
        cur[j] = fz->cps[j] == c0 ? PR_FZ_BASE + fz->bon[j] : PR_NEG;
}

static void dp_row(const pr_fz_t* fz, size_t i, size_t k, const int32_t* prev, int32_t* cur)
{
    int32_t r = PR_NEG;
    size_t j;
    if (i == 0) {
        dp_row0(fz, k, cur);
        return;
    }
    for (j = 0; j < k; j++) {
        int32_t v = PR_NEG;
        if (j >= 2 && prev[j - 2] > PR_NEG)
            r = imax(r, prev[j - 2] + (int32_t)(j - 2));
        if (fz->cps[j] == fz->q[i]) {
            int32_t base = PR_FZ_BASE + fz->bon[j];
            int32_t best = PR_NEG;
            if (j >= 1 && prev[j - 1] > PR_NEG)
                best = prev[j - 1] + PR_FZ_CONSEC;
            if (r > PR_NEG)
                best = imax(best, r - (int32_t)j - 1);
            if (best > PR_NEG)
                v = base + best;
        }
        cur[j] = v;
    }
}

static int run(pr_fz_t* fz, const uint8_t* s, size_t n, int32_t* score, uint32_t* ncp, size_t* kk)
{
    size_t k, i;
    uint32_t total;
    int32_t* a;
    int32_t* b;
    int32_t best = PR_NEG;
    k = decode(fz, s, n, &total);
    if (ncp)
        *ncp = total;
    *kk = k;
    if (!fz->qn) {
        *score = 0;
        return 1;
    }
    if (fz->qn > k)
        return 0;
    if (fz->qn == 1) {
        uint32_t c0 = fz->q[0];
        for (i = 0; i < k; i++)
            if (fz->cps[i] == c0 && PR_FZ_BASE + fz->bon[i] > best)
                best = PR_FZ_BASE + fz->bon[i];
        if (best <= PR_NEG)
            return 0;
        *score = best;
        return 1;
    }
    if (!subseq(fz, k))
        return 0;
    a = fz->prev;
    b = fz->cur;
    for (i = 0; i < fz->qn; i++) {
        int32_t* t;
        dp_row(fz, i, k, a, b);
        t = a;
        a = b;
        b = t;
    }
    for (i = 0; i < k; i++)
        best = imax(best, a[i]);
    if (best <= PR_NEG)
        return 0;
    *score = best;
    return 1;
}

int pr_fz_score(pr_fz_t* fz, const uint8_t* s, size_t n, int32_t* score, uint32_t* ncp)
{
    size_t k;
    return run(fz, s, n, score, ncp, &k);
}

int pr_fz_match(pr_fz_t* fz, const uint8_t* s, size_t n, int32_t* score, uint32_t* pos, size_t cap, size_t* npos)
{
    size_t k, i, j, need;
    int32_t* t;
    int r;
    int32_t best = PR_NEG;
    size_t bj = 0;
    *npos = 0;
    if (cap < fz->qn)
        return PR_E_ARG;
    r = run(fz, s, n, score, NULL, &k);
    if (r <= 0 || !fz->qn)
        return r;
    need = fz->qn * k;
    if (need > fz->tabcap) {
        void* np = pr_mem(&fz->c, fz->tab, need * sizeof *fz->tab);
        if (!np)
            return PR_E_NOMEM;
        fz->tab = (int32_t*)np;
        fz->tabcap = need;
    }
    t = fz->tab;
    for (i = 0; i < fz->qn; i++)
        dp_row(fz, i, k, i ? t + (i - 1) * k : fz->prev, t + i * k);
    for (j = 0; j < k; j++)
        if (t[(fz->qn - 1) * k + j] > best) {
            best = t[(fz->qn - 1) * k + j];
            bj = j;
        }
    pos[fz->qn - 1] = (uint32_t)bj;
    for (i = fz->qn - 1; i > 0; i--) {
        const int32_t* pr = t + (i - 1) * k;
        int32_t target = t[i * k + bj] - (PR_FZ_BASE + fz->bon[bj]);
        size_t kj = bj;
        if (bj >= 1 && pr[bj - 1] > PR_NEG && pr[bj - 1] + PR_FZ_CONSEC == target) {
            kj = bj - 1;
        } else {
            size_t m = bj >= 2 ? bj - 2 : 0;
            int found = 0;
            if (bj >= 2) {
                for (;; m--) {
                    if (pr[m] > PR_NEG && pr[m] - (int32_t)(bj - m + 1) == target) {
                        kj = m;
                        found = 1;
                        break;
                    }
                    if (!m)
                        break;
                }
            }
            if (!found)
                return PR_E_ARG;
        }
        bj = kj;
        pos[i - 1] = (uint32_t)bj;
    }
    *npos = fz->qn;
    return 1;
}

uint32_t pr_fz_key(int32_t score, uint32_t ncp)
{
    int32_t cl = score < -32768 ? -32768 : score > 32767 ? 32767 : score;
    uint32_t sk = (uint32_t)(cl + 32768);
    return ((65535u - sk) << 16) | (ncp > 65535u ? 65535u : ncp);
}
