#include "../core/ds/ds-ast.h"
#include "../core/ds/ds-alloc.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FZ_MAX 96u

static void fz_fail(const char* m)
{
    fprintf(stderr, "fuzz_ast: %s\n", m);
    abort();
}

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in;

static uint32_t fz_u8(fz_in* s)
{
    return s->i < s->n ? s->p[s->i++] : 0;
}

static uint32_t fz_u16(fz_in* s)
{
    return fz_u8(s) | (fz_u8(s) << 8);
}

static int fz_model(uint32_t n, const uint32_t* parent, const uint32_t* order, uint32_t* orig, uint32_t* end, uint32_t* depth)
{
    uint32_t stk[FZ_MAX + 1], pos[FZ_MAX + 1], next = 0, sp = 0;
    stk[sp] = n;
    pos[sp++] = 0;
    while (sp) {
        uint32_t v = stk[sp - 1], best = UINT32_MAX, c;
        for (c = 0; c < n; c++) {
            uint32_t pc = parent[c] == DYN_AST_NONE ? n : parent[c];
            uint64_t key, lo, bk;
            if (pc != v)
                continue;
            key = ((uint64_t)(order ? order[c] : 0) << 32) | c;
            lo = pos[sp - 1] ? (((uint64_t)(order ? order[pos[sp - 1] - 1] : 0) << 32) | (pos[sp - 1] - 1)) : 0;
            if (pos[sp - 1] && key <= lo)
                continue;
            bk = best == UINT32_MAX ? UINT64_MAX : (((uint64_t)(order ? order[best] : 0) << 32) | best);
            if (key < bk)
                best = c;
        }
        if (best != UINT32_MAX) {
            if (next >= n)
                return -1;
            pos[sp - 1] = best + 1;
            orig[next] = best;
            depth[next] = sp - 1;
            next++;
            stk[sp] = best;
            pos[sp++] = 0;
        } else {
            if (v != n) {
                uint32_t k;
                for (k = 0; k < next; k++)
                    if (orig[k] == v)
                        end[k] = next;
            }
            sp--;
        }
    }
    return next == n ? 0 : -1;
}

static void fz_check_tree(const dyn_ast_t* t)
{
    uint32_t i, k, n = t->n, buf[FZ_MAX];
    for (i = 0; i < n; i++) {
        uint32_t p = t->parent[i], a;
        if (t->end[i] <= i || t->end[i] > n)
            fz_fail("end out of range");
        if (p != DYN_AST_NONE && !(p < i && t->end[i] <= t->end[p] && dyn_ast_is_ancestor(t, p, i)))
            fz_fail("parent does not contain child");
        if (p != DYN_AST_NONE)
            for (a = p + 1; a < i; a++)
                if (t->end[a] > i)
                    fz_fail("parent is not the nearest container");
        if ((p == DYN_AST_NONE ? 0 : t->depth[p] + 1) != t->depth[i])
            fz_fail("depth");
    }
    for (k = 0; k < t->nkinds && k < 8; k++) {
        uint32_t cnt, j = 0, root = n ? (k * 7) % n : DYN_AST_NONE;
        const uint32_t* ids = dyn_ast_of_kind(t, DYN_AST_NONE, k, &cnt);
        for (i = 0; i < n; i++)
            if (t->kind[i] == k && (j >= cnt || ids[j++] != i))
                fz_fail("of_kind whole tree");
        if (j != cnt)
            fz_fail("of_kind count");
        if (root != DYN_AST_NONE) {
            ids = dyn_ast_of_kind(t, root, k, &cnt);
            j = 0;
            for (i = root; i < t->end[root]; i++)
                if (t->kind[i] == k && (j >= cnt || ids[j++] != i))
                    fz_fail("of_kind subtree");
            if (j != cnt)
                fz_fail("of_kind subtree count");
            for (i = 0; i < n; i++) {
                uint32_t want = t->parent[i];
                while (want != DYN_AST_NONE && t->kind[want] != k)
                    want = t->parent[want];
                if (dyn_ast_ancestor_of_kind(t, i, k) != want)
                    fz_fail("ancestor_of_kind");
            }
        }
    }
    for (i = 0; i <= n; i++) {
        uint32_t v = i == n ? DYN_AST_NONE : i, cnt = dyn_ast_children(t, v, buf, FZ_MAX), m = 0, c;
        for (c = 0; c < n; c++)
            if (t->parent[c] == v && (m >= cnt || buf[m++] != c))
                fz_fail("children");
        if (m != cnt)
            fz_fail("children count");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in s = { data, size, 0 };
    uint32_t n, nk, mode, i, parent[FZ_MAX], order[FZ_MAX], orig[FZ_MAX], end[FZ_MAX], depth[FZ_MAX], tok[FZ_MAX], tok_end[FZ_MAX];
    uint16_t kind[FZ_MAX];
    uint8_t role[FZ_MAX];
    dyn_ast_input in;
    dyn_ast_t *t = NULL, *u = NULL, *c = NULL;
    int rc, mrc;
    mode = fz_u8(&s);
    n = fz_u16(&s) % (FZ_MAX + 1);
    nk = 1 + fz_u8(&s) % 9;
    for (i = 0; i < n; i++) {
        uint32_t b = fz_u8(&s);
        parent[i] = (mode & 1) ? (b == 255 ? DYN_AST_NONE : (b * (uint32_t)n) >> 8) : (b < 32 || i == 0 ? DYN_AST_NONE : (b * i) >> 8);
        kind[i] = (uint16_t)(fz_u8(&s) % (nk + ((mode & 8) ? 1 : 0)));
        order[i] = (mode & 2) ? fz_u16(&s) * ((mode & 16) ? 65537u : 1u) : 0;
        role[i] = (uint8_t)(fz_u8(&s) % 3);
        tok[i] = fz_u8(&s);
        tok_end[i] = tok[i] + ((mode & 32) ? fz_u8(&s) : 0) - ((mode & 64) && (i & 1) ? 1 : 0);
    }
    memset(&in, 0, sizeof(in));
    in.n = n;
    in.nkinds = nk;
    in.nroles = 3;
    in.parent = parent;
    in.kind = kind;
    in.role = (mode & 4) ? role : NULL;
    in.order = (mode & 2) ? order : NULL;
    in.tok = tok;
    in.tok_end = tok_end;
    rc = dyn_ast_from_parents(&in, &t);
    {
        int bad_kind = 0, bad_span = 0;
        for (i = 0; i < n; i++) {
            bad_kind |= kind[i] >= nk;
            bad_span |= tok[i] > tok_end[i];
        }
        if (bad_kind || bad_span) {
            if (rc == DYN_AST_OK)
                fz_fail("accepted bad kind or span");
            goto out;
        }
    }
    mrc = fz_model(n, parent, in.order, orig, end, depth);
    if (rc == DYN_AST_ENOMEM)
        goto out;
    if ((rc == DYN_AST_OK) != (mrc == 0))
        fz_fail("cycle verdict differs from model");
    if (rc != DYN_AST_OK)
        goto out;
    for (i = 0; i < n; i++)
        if (t->orig[i] != orig[i] || t->end[i] != end[i] || t->depth[i] != depth[i] || t->kind[i] != kind[orig[i]])
            fz_fail("preorder differs from model");
    fz_check_tree(t);
    c = dyn_ast_clone(t);
    if (c && !dyn_ast_equals(c, t))
        fz_fail("clone differs");
    memcpy(end, t->end, sizeof(uint32_t) * n);
    memcpy(orig, t->orig, sizeof(uint32_t) * n);
    if (mode & 128) {
        uint32_t flips = fz_u8(&s) % 4;
        for (i = 0; i < flips && n; i++) {
            uint32_t at = fz_u16(&s) % n;
            if (fz_u8(&s) & 1)
                end[at] = fz_u16(&s) % (n + 2);
            else
                orig[at] = fz_u16(&s) % (n + 1);
        }
    }
    memset(&in, 0, sizeof(in));
    in.n = n;
    in.nkinds = nk;
    in.nroles = t->nroles;
    in.kind = t->kind;
    in.role = t->role;
    in.tok = t->tok;
    in.tok_end = t->tok_end;
    rc = dyn_ast_from_preorder(&in, end, orig, &u);
    if (rc == DYN_AST_OK) {
        fz_check_tree(u);
        if (!(mode & 128) && !dyn_ast_equals(u, t))
            fz_fail("preorder round trip differs");
    } else if (!(mode & 128) && rc != DYN_AST_ENOMEM)
        fz_fail("valid preorder rejected");
out:
    dyn_ast_free(t);
    dyn_ast_free(u);
    dyn_ast_free(c);
    return 0;
}
