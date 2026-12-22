#include "ftsk-internal.h"

typedef enum {
    Q_TERM = 0,
    Q_AND,
    Q_OR,
    Q_NOT
} ftsk_qkind_t;

typedef enum {
    Q_MATCH_EXACT = 0,
    Q_MATCH_PREFIX,
    Q_MATCH_FUZZY
} ftsk_qmatch_t;

typedef struct {
    uint32_t field_idx;
    char* term;
    size_t term_len;
    double term_w;
    double avgdl;
    uint32_t global_df;
} ftsk_leaf_t;

typedef struct {
    ftsk_qkind_t kind;
    int32_t left;
    int32_t right;
    uint32_t leaf_start;
    uint32_t leaf_count;
} ftsk_qnode_t;

typedef struct {
    const ftsk_index_t* idx;
    const char* s;
    size_t len;
    size_t pos;
    uint32_t depth;
    ftsk_qnode_t* nodes;
    uint32_t n_nodes;
    uint32_t node_cap;
    int default_and;
    uint64_t field_mask;
    uint32_t max_expansions;
    double k1;
    double b;
    uint32_t total_live;
    double avgdl[FTSK_MAX_FIELDS];
    ftsk_leaf_t* leaves;
    uint32_t n_leaves;
    uint32_t leaf_cap;
    int err;
} ftsk_qparser_t;

static double ftsk_bm25(double term_w, uint32_t tf, uint32_t dl, double avgdl, double k1, double b)
{
    double denom = (double)tf + k1 * (1.0 - b + b * ((double)dl / avgdl));
    if (denom <= 0.0)
        return 0.0;
    return term_w * ((double)tf * (k1 + 1.0)) / denom;
}

static double ftsk_idf(uint32_t df, uint32_t n_live)
{
    uint32_t eff = df < n_live ? df : n_live;
    return log(1.0 + ((double)n_live - (double)eff + 0.5) / ((double)eff + 0.5));
}

static void ftsk_qparser_free(ftsk_qparser_t* p)
{
    uint32_t i;
    for (i = 0; i < p->n_leaves; i++)
        free(p->leaves[i].term);
    free(p->leaves);
    free(p->nodes);
    p->leaves = NULL;
    p->nodes = NULL;
    p->n_leaves = 0;
    p->leaf_cap = 0;
    p->n_nodes = 0;
    p->node_cap = 0;
}

static int32_t ftsk_qnode_new(ftsk_qparser_t* p, ftsk_qkind_t kind)
{
    int32_t id;
    if (p->n_nodes >= FTSK_MAX_QUERY_TERMS * 4u) {
        p->err = FTSK_E_QUERY;
        return -1;
    }
    if (p->n_nodes == p->node_cap) {
        uint32_t ncap = p->node_cap ? p->node_cap * 2u : 16u;
        ftsk_qnode_t* nn = realloc(p->nodes, (size_t)ncap * sizeof *nn);
        if (!nn) {
            p->err = FTSK_E_NOMEM;
            return -1;
        }
        p->nodes = nn;
        p->node_cap = ncap;
    }
    id = (int32_t)p->n_nodes++;
    p->nodes[id].kind = kind;
    p->nodes[id].left = -1;
    p->nodes[id].right = -1;
    p->nodes[id].leaf_start = 0;
    p->nodes[id].leaf_count = 0;
    return id;
}

static uint32_t ftsk_global_df(const ftsk_index_t* idx, uint32_t field_idx, const char* term, size_t term_len)
{
    uint32_t s, df = 0;
    for (s = 0; s < idx->n_segs; s++) {
        uint64_t val = 0;
        if (fstk_get(&idx->segs[s]->fields[field_idx].fst, (const uint8_t*)term, term_len, &val) == 1)
            df += (uint32_t)(val >> 32);
    }
    return df;
}

static int ftsk_add_leaf(ftsk_qparser_t* p, uint32_t field_idx, const char* term, size_t term_len, uint32_t start_idx)
{
    uint32_t i, df;
    char* copy;
    for (i = start_idx; i < p->n_leaves; i++) {
        if (p->leaves[i].field_idx == field_idx && p->leaves[i].term_len == term_len
            && memcmp(p->leaves[i].term, term, term_len) == 0)
            return FTSK_OK;
    }
    if (p->n_leaves >= FTSK_MAX_QUERY_TERMS * 64u)
        return FTSK_E_LIMIT;
    df = ftsk_global_df(p->idx, field_idx, term, term_len);
    if (!df)
        return FTSK_OK;
    if (p->n_leaves == p->leaf_cap) {
        uint32_t ncap = p->leaf_cap ? p->leaf_cap * 2u : 16u;
        ftsk_leaf_t* nl = realloc(p->leaves, (size_t)ncap * sizeof *nl);
        if (!nl)
            return FTSK_E_NOMEM;
        p->leaves = nl;
        p->leaf_cap = ncap;
    }
    copy = malloc(term_len + 1u);
    if (!copy)
        return FTSK_E_NOMEM;
    memcpy(copy, term, term_len);
    copy[term_len] = '\0';
    p->leaves[p->n_leaves].field_idx = field_idx;
    p->leaves[p->n_leaves].term = copy;
    p->leaves[p->n_leaves].term_len = term_len;
    p->leaves[p->n_leaves].global_df = df;
    p->leaves[p->n_leaves].term_w = p->idx->fields[field_idx].weight * ftsk_idf(df, p->total_live);
    p->leaves[p->n_leaves].avgdl = p->avgdl[field_idx];
    p->n_leaves++;
    return FTSK_OK;
}

static int ftsk_expand_term(ftsk_qparser_t* p, uint64_t fmask, const char* term, size_t term_len,
    ftsk_qmatch_t mode, unsigned edits, uint32_t* out_start, uint32_t* out_count)
{
    uint32_t start = p->n_leaves;
    uint32_t f, s;
    int rc = FTSK_OK;

    for (f = 0; f < p->idx->n_fields; f++) {
        if (!(fmask & ((uint64_t)1 << f)))
            continue;
        if (mode == Q_MATCH_EXACT) {
            rc = ftsk_add_leaf(p, f, term, term_len, start);
            if (rc)
                return rc;
        } else {
            uint32_t expanded = 0;
            for (s = 0; s < p->idx->n_segs && expanded < p->max_expansions; s++) {
                fstk_iter_t* it = NULL;
                fstk_hit_t hit;
                int frc;
                if (mode == Q_MATCH_PREFIX)
                    frc = fstk_prefix(&p->idx->segs[s]->fields[f].fst, (const uint8_t*)term, term_len, &it);
                else
                    frc = fstk_fuzzy(&p->idx->segs[s]->fields[f].fst, (const uint8_t*)term, term_len, edits, 1, &it);
                if (frc)
                    return frc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_QUERY;
                while (expanded < p->max_expansions) {
                    uint32_t prev_n = p->n_leaves;
                    frc = fstk_iter_next(it, 0, &hit);
                    if (frc == FSTK_DONE)
                        break;
                    if (frc != FSTK_HIT) {
                        fstk_iter_free(it);
                        return frc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_QUERY;
                    }
                    rc = ftsk_add_leaf(p, f, (const char*)hit.term, hit.len, start);
                    if (rc) {
                        fstk_iter_free(it);
                        return rc;
                    }
                    if (p->n_leaves > prev_n)
                        expanded++;
                }
                fstk_iter_free(it);
            }
        }
    }
    *out_start = start;
    *out_count = p->n_leaves - start;
    return FTSK_OK;
}

static void ftsk_skip_ws(ftsk_qparser_t* p)
{
    while (p->pos < p->len) {
        uint8_t c = (uint8_t)p->s[p->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n')
            p->pos++;
        else
            break;
    }
}

static int ftsk_is_kw(const ftsk_qparser_t* p, const char* kw, size_t kw_len)
{
    if (p->pos + kw_len > p->len)
        return 0;
    if (memcmp(p->s + p->pos, kw, kw_len) != 0)
        return 0;
    if (p->pos + kw_len == p->len)
        return 1;
    {
        uint8_t c = (uint8_t)p->s[p->pos + kw_len];
        return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' || c == '"';
    }
}

static int ftsk_is_qterm_char(uint8_t c)
{
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '(' || c == ')' || c == '"' || c == ':')
        return 0;
    return 1;
}

static int32_t ftsk_parse_or(ftsk_qparser_t* p);

typedef struct {
    ftsk_qparser_t* p;
    uint64_t fmask;
    int32_t root;
} ftsk_phrase_ctx_t;

static int ftsk_phrase_tok(void* ud, const char* tok, size_t len)
{
    ftsk_phrase_ctx_t* pc = ud;
    int32_t leaf = ftsk_qnode_new(pc->p, Q_TERM);
    int rc;
    if (leaf < 0)
        return pc->p->err;
    rc = ftsk_expand_term(pc->p, pc->fmask, tok, len, Q_MATCH_EXACT, 0,
        &pc->p->nodes[leaf].leaf_start, &pc->p->nodes[leaf].leaf_count);
    if (rc) {
        pc->p->err = rc;
        return rc;
    }
    if (pc->root < 0) {
        pc->root = leaf;
    } else {
        int32_t conj = ftsk_qnode_new(pc->p, Q_AND);
        if (conj < 0)
            return pc->p->err;
        pc->p->nodes[conj].left = pc->root;
        pc->p->nodes[conj].right = leaf;
        pc->root = conj;
    }
    return FTSK_OK;
}

static int ftsk_find_field(const ftsk_index_t* idx, const char* name, size_t len, uint32_t* out_f)
{
    uint32_t f;
    for (f = 0; f < idx->n_fields; f++) {
        if (idx->fields[f].name_len == len && memcmp(idx->fields[f].name, name, len) == 0) {
            *out_f = f;
            return 1;
        }
    }
    return 0;
}

typedef struct {
    char tok[FTSK_MAX_TOK];
    size_t len;
    int count;
} ftsk_single_tok_t;

static int ftsk_single_tok_cb(void* ud, const char* tok, size_t len)
{
    ftsk_single_tok_t* st = ud;
    if (st->count == 0) {
        memcpy(st->tok, tok, len);
        st->len = len;
    }
    st->count++;
    return FTSK_OK;
}

static int32_t ftsk_parse_primary(ftsk_qparser_t* p)
{
    uint64_t fmask = p->field_mask;
    ftsk_skip_ws(p);
    if (p->pos >= p->len) {
        p->err = FTSK_E_QUERY;
        return -1;
    }
    if (p->s[p->pos] == '(') {
        int32_t inner;
        if (p->depth >= FTSK_MAX_QUERY_DEPTH) {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        p->pos++;
        p->depth++;
        inner = ftsk_parse_or(p);
        p->depth--;
        if (inner < 0)
            return -1;
        ftsk_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] != ')') {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        p->pos++;
        return inner;
    }
    if (p->s[p->pos] == '"') {
        size_t start;
        ftsk_phrase_ctx_t pc;
        p->pos++;
        start = p->pos;
        while (p->pos < p->len && p->s[p->pos] != '"')
            p->pos++;
        if (p->pos >= p->len) {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        pc.p = p;
        pc.fmask = fmask;
        pc.root = -1;
        if (ftsk_tokenize(p->s + start, p->pos - start, ftsk_phrase_tok, &pc))
            return -1;
        p->pos++;
        if (pc.root < 0)
            return ftsk_qnode_new(p, Q_TERM);
        return pc.root;
    }
    {
        size_t start = p->pos, end;
        ftsk_qmatch_t mode = Q_MATCH_EXACT;
        unsigned edits = 0;

        while (p->pos < p->len && ftsk_is_qterm_char((uint8_t)p->s[p->pos]))
            p->pos++;
        end = p->pos;
        if (p->pos < p->len && p->s[p->pos] == ':') {
            uint32_t fidx = 0;
            if (end == start || !ftsk_find_field(p->idx, p->s + start, end - start, &fidx)) {
                p->err = FTSK_E_QUERY;
                return -1;
            }
            fmask = (uint64_t)1 << fidx;
            p->pos++;
            if (p->pos < p->len && p->s[p->pos] == '"') {
                size_t qstart;
                ftsk_phrase_ctx_t pc;
                p->pos++;
                qstart = p->pos;
                while (p->pos < p->len && p->s[p->pos] != '"')
                    p->pos++;
                if (p->pos >= p->len) {
                    p->err = FTSK_E_QUERY;
                    return -1;
                }
                pc.p = p;
                pc.fmask = fmask;
                pc.root = -1;
                if (ftsk_tokenize(p->s + qstart, p->pos - qstart, ftsk_phrase_tok, &pc))
                    return -1;
                p->pos++;
                if (pc.root < 0)
                    return ftsk_qnode_new(p, Q_TERM);
                return pc.root;
            }
            start = p->pos;
            while (p->pos < p->len && ftsk_is_qterm_char((uint8_t)p->s[p->pos]))
                p->pos++;
            end = p->pos;
        }
        if (end == start) {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        if (p->s[end - 1u] == '*') {
            mode = Q_MATCH_PREFIX;
            end--;
        } else if (end >= start + 1u && p->s[end - 1u] == '~') {
            mode = Q_MATCH_FUZZY;
            edits = 1u;
            end--;
        } else if (end >= start + 2u && p->s[end - 2u] == '~') {
            uint8_t d = (uint8_t)p->s[end - 1u];
            if (d == '1' || d == '2') {
                mode = Q_MATCH_FUZZY;
                edits = (unsigned)(d - '0');
                end -= 2u;
            } else {
                p->err = FTSK_E_QUERY;
                return -1;
            }
        }
        if (end == start) {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        if (mode == Q_MATCH_EXACT) {
            ftsk_phrase_ctx_t pc = { p, fmask, -1 };
            if (ftsk_tokenize(p->s + start, end - start, ftsk_phrase_tok, &pc))
                return -1;
            if (pc.root < 0)
                return ftsk_qnode_new(p, Q_TERM);
            return pc.root;
        } else {
            ftsk_single_tok_t st;
            int32_t leaf;
            int rc;
            memset(&st, 0, sizeof st);
            ftsk_tokenize(p->s + start, end - start, ftsk_single_tok_cb, &st);
            if (st.count != 1) {
                p->err = FTSK_E_QUERY;
                return -1;
            }
            leaf = ftsk_qnode_new(p, Q_TERM);
            if (leaf < 0)
                return -1;
            rc = ftsk_expand_term(p, fmask, st.tok, st.len, mode, edits,
                &p->nodes[leaf].leaf_start, &p->nodes[leaf].leaf_count);
            if (rc) {
                p->err = rc;
                return -1;
            }
            return leaf;
        }
    }
}

static int32_t ftsk_parse_unary(ftsk_qparser_t* p)
{
    ftsk_skip_ws(p);
    if (p->pos >= p->len) {
        p->err = FTSK_E_QUERY;
        return -1;
    }
    if (ftsk_is_kw(p, "NOT", 3u) || p->s[p->pos] == '-') {
        int32_t child, n;
        if (p->depth >= FTSK_MAX_QUERY_DEPTH) {
            p->err = FTSK_E_QUERY;
            return -1;
        }
        p->pos += (p->s[p->pos] == '-') ? 1u : 3u;
        p->depth++;
        child = ftsk_parse_unary(p);
        p->depth--;
        if (child < 0)
            return -1;
        n = ftsk_qnode_new(p, Q_NOT);
        if (n < 0)
            return -1;
        p->nodes[n].left = child;
        return n;
    }
    if (p->s[p->pos] == '+') {
        p->pos++;
        return ftsk_parse_primary(p);
    }
    return ftsk_parse_primary(p);
}

static int32_t ftsk_parse_and(ftsk_qparser_t* p)
{
    int32_t lhs = ftsk_parse_unary(p);
    if (lhs < 0)
        return -1;
    for (;;) {
        int is_and = 0;
        int32_t rhs, n;
        ftsk_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] == ')')
            break;
        if (ftsk_is_kw(p, "OR", 2u))
            break;
        if (ftsk_is_kw(p, "AND", 3u)) {
            p->pos += 3u;
            is_and = 1;
        } else if (p->default_and || p->s[p->pos] == '-' || p->s[p->pos] == '+' || ftsk_is_kw(p, "NOT", 3u)) {
            is_and = 1;
        }
        if (!is_and)
            break;
        rhs = ftsk_parse_unary(p);
        if (rhs < 0)
            return -1;
        n = ftsk_qnode_new(p, Q_AND);
        if (n < 0)
            return -1;
        p->nodes[n].left = lhs;
        p->nodes[n].right = rhs;
        lhs = n;
    }
    return lhs;
}

static int32_t ftsk_parse_or(ftsk_qparser_t* p)
{
    int32_t lhs = ftsk_parse_and(p);
    if (lhs < 0)
        return -1;
    for (;;) {
        int32_t rhs, n;
        ftsk_skip_ws(p);
        if (p->pos >= p->len || p->s[p->pos] == ')')
            break;
        if (ftsk_is_kw(p, "OR", 2u))
            p->pos += 2u;
        rhs = ftsk_parse_and(p);
        if (rhs < 0)
            return -1;
        n = ftsk_qnode_new(p, Q_OR);
        if (n < 0)
            return -1;
        p->nodes[n].left = lhs;
        p->nodes[n].right = rhs;
        lhs = n;
    }
    return lhs;
}

typedef struct {
    const ftsk_seg_t* seg;
    uint32_t field_idx;
    uint32_t leaf_id;
    const uint8_t* pbase;
    uint32_t rel;
    uint32_t df;
    uint32_t n_blocks;
    uint32_t total_data;
    size_t payload_off;
    double term_w;
    double avgdl;
    double k1;
    double b;
    double max_score;
    uint32_t cur_block;
    int blk_loaded;
    uint32_t blk_docs[FTSK_BLOCK_DOCS];
    uint32_t blk_tfs[FTSK_BLOCK_DOCS];
    uint32_t blk_count;
    uint32_t blk_idx;
    uint32_t cur_doc;
    uint32_t cur_tf;
} ftsk_plist_t;

static uint32_t ftsk_plist_blk_last(const ftsk_plist_t* pl, uint32_t blk)
{
    return ftsk_rd32(pl->pbase + pl->rel + 4u + (size_t)blk * FTSK_BLK_HDR);
}

static double ftsk_plist_blk_max(const ftsk_plist_t* pl, uint32_t blk)
{
    const uint8_t* hp = pl->pbase + pl->rel + 4u + (size_t)blk * FTSK_BLK_HDR;
    uint32_t max_tf = ftsk_rd32(hp + 4u);
    uint32_t min_len = ftsk_rd32(hp + 8u);
    return ftsk_bm25(pl->term_w, max_tf, min_len, pl->avgdl, pl->k1, pl->b);
}

static void ftsk_plist_load_block(ftsk_plist_t* pl, uint32_t blk)
{
    const uint8_t* hp = pl->pbase + pl->rel + 4u + (size_t)blk * FTSK_BLK_HDR;
    uint32_t data_off = ftsk_rd32(hp + 12u);
    uint32_t next_off = (blk + 1u < pl->n_blocks) ? ftsk_rd32(hp + FTSK_BLK_HDR + 12u) : pl->total_data;
    uint32_t count = (blk + 1u < pl->n_blocks) ? FTSK_BLOCK_DOCS : (pl->df - blk * FTSK_BLOCK_DOCS);
    uint32_t base_doc = blk == 0 ? 0u : ftsk_plist_blk_last(pl, blk - 1u) + 1u;

    ftsk_seg_decode_block(pl->pbase + pl->payload_off + data_off, next_off - data_off,
        count, base_doc, pl->blk_docs, pl->blk_tfs);
    pl->cur_block = blk;
    pl->blk_loaded = 1;
    pl->blk_count = count;
    pl->blk_idx = 0;
    pl->cur_doc = pl->blk_docs[0];
    pl->cur_tf = pl->blk_tfs[0];
}

static int ftsk_plist_init(ftsk_plist_t* pl, const ftsk_seg_t* seg, uint32_t leaf_id,
    const ftsk_leaf_t* leaf, double k1, double b)
{
    uint64_t val = 0;
    uint32_t blk;
    memset(pl, 0, sizeof *pl);
    pl->cur_doc = UINT32_MAX;
    if (fstk_get(&seg->fields[leaf->field_idx].fst, (const uint8_t*)leaf->term, leaf->term_len, &val) != 1)
        return 0;
    pl->seg = seg;
    pl->field_idx = leaf->field_idx;
    pl->leaf_id = leaf_id;
    pl->df = (uint32_t)(val >> 32);
    pl->rel = (uint32_t)(val & 0xFFFFFFFFull);
    pl->pbase = seg->image + seg->fields[leaf->field_idx].post_off;
    pl->n_blocks = (pl->df + FTSK_BLOCK_DOCS - 1u) / FTSK_BLOCK_DOCS;
    pl->total_data = ftsk_rd32(pl->pbase + pl->rel);
    pl->payload_off = (size_t)pl->rel + 4u + (size_t)pl->n_blocks * FTSK_BLK_HDR;
    pl->term_w = leaf->term_w;
    pl->avgdl = leaf->avgdl;
    pl->k1 = k1;
    pl->b = b;
    pl->max_score = 0.0;
    for (blk = 0; blk < pl->n_blocks; blk++) {
        double ms = ftsk_plist_blk_max(pl, blk);
        if (ms > pl->max_score)
            pl->max_score = ms;
    }
    ftsk_plist_load_block(pl, 0);
    return 1;
}

static void ftsk_plist_seek(ftsk_plist_t* pl, uint32_t target)
{
    uint32_t blk;
    if (pl->cur_doc >= target)
        return;
    blk = pl->cur_block;
    if (!pl->blk_loaded || target > ftsk_plist_blk_last(pl, blk)) {
        while (blk < pl->n_blocks && ftsk_plist_blk_last(pl, blk) < target)
            blk++;
        if (blk >= pl->n_blocks) {
            pl->cur_block = pl->n_blocks;
            pl->blk_loaded = 0;
            pl->cur_doc = UINT32_MAX;
            pl->cur_tf = 0;
            return;
        }
        ftsk_plist_load_block(pl, blk);
    }
    while (pl->blk_idx < pl->blk_count && pl->blk_docs[pl->blk_idx] < target)
        pl->blk_idx++;
    if (pl->blk_idx < pl->blk_count) {
        pl->cur_doc = pl->blk_docs[pl->blk_idx];
        pl->cur_tf = pl->blk_tfs[pl->blk_idx];
    } else if (pl->cur_block + 1u < pl->n_blocks) {
        ftsk_plist_load_block(pl, pl->cur_block + 1u);
    } else {
        pl->cur_block = pl->n_blocks;
        pl->blk_loaded = 0;
        pl->cur_doc = UINT32_MAX;
        pl->cur_tf = 0;
    }
}

static double ftsk_plist_block_max_at(const ftsk_plist_t* pl, uint32_t doc, uint32_t* out_last)
{
    uint32_t blk = pl->cur_block;
    while (blk < pl->n_blocks && ftsk_plist_blk_last(pl, blk) < doc)
        blk++;
    if (blk >= pl->n_blocks) {
        *out_last = UINT32_MAX;
        return 0.0;
    }
    *out_last = ftsk_plist_blk_last(pl, blk);
    return ftsk_plist_blk_max(pl, blk);
}

typedef struct {
    const ftsk_seg_t* seg;
    uint32_t doc_id;
    double score;
} ftsk_heap_item_t;

typedef struct {
    ftsk_heap_item_t* items;
    uint32_t n;
    uint32_t limit;
} ftsk_heap_t;

static int ftsk_item_better(const ftsk_heap_item_t* a, const ftsk_heap_item_t* b)
{
    if (a->score != b->score)
        return a->score > b->score;
    {
        size_t al = 0, bl = 0;
        const char* aid = ftsk_seg_doc_id(a->seg, a->doc_id, &al);
        const char* bid = ftsk_seg_doc_id(b->seg, b->doc_id, &bl);
        size_t ml = al < bl ? al : bl;
        int c = ml ? memcmp(aid, bid, ml) : 0;
        if (c == 0)
            c = (al > bl) - (al < bl);
        return c < 0;
    }
}

static void ftsk_heap_sift_down(ftsk_heap_t* h, uint32_t i)
{
    for (;;) {
        uint32_t l = 2u * i + 1u, r = l + 1u, worst = i;
        if (l < h->n && ftsk_item_better(&h->items[worst], &h->items[l]))
            worst = l;
        if (r < h->n && ftsk_item_better(&h->items[worst], &h->items[r]))
            worst = r;
        if (worst == i)
            break;
        {
            ftsk_heap_item_t tmp = h->items[i];
            h->items[i] = h->items[worst];
            h->items[worst] = tmp;
        }
        i = worst;
    }
}

static void ftsk_heap_sift_up(ftsk_heap_t* h, uint32_t i)
{
    while (i > 0) {
        uint32_t p = (i - 1u) / 2u;
        if (!ftsk_item_better(&h->items[p], &h->items[i]))
            break;
        {
            ftsk_heap_item_t tmp = h->items[i];
            h->items[i] = h->items[p];
            h->items[p] = tmp;
        }
        i = p;
    }
}

static void ftsk_heap_push(ftsk_heap_t* h, const ftsk_seg_t* seg, uint32_t doc_id, double score)
{
    ftsk_heap_item_t item;
    if (!h->limit)
        return;
    item.seg = seg;
    item.doc_id = doc_id;
    item.score = score;
    if (h->n < h->limit) {
        h->items[h->n] = item;
        ftsk_heap_sift_up(h, h->n);
        h->n++;
    } else if (ftsk_item_better(&item, &h->items[0])) {
        h->items[0] = item;
        ftsk_heap_sift_down(h, 0);
    }
}

static int ftsk_is_pure_or(const ftsk_qnode_t* nodes, int32_t nid)
{
    if (nid < 0)
        return 1;
    if (nodes[nid].kind == Q_TERM)
        return 1;
    if (nodes[nid].kind == Q_OR)
        return ftsk_is_pure_or(nodes, nodes[nid].left) && ftsk_is_pure_or(nodes, nodes[nid].right);
    return 0;
}

static int ftsk_search_seg_wand(const ftsk_seg_t* seg, ftsk_plist_t* plists, uint32_t m,
    ftsk_heap_t* heap, int (*check_int)(void*), void* int_ud)
{
    ftsk_plist_t** ord = NULL;
    uint32_t* matched = NULL;
    uint32_t active = m, i, steps = 0;

    if (!m)
        return FTSK_OK;
    ord = malloc((size_t)m * sizeof *ord);
    matched = malloc((size_t)m * sizeof *matched);
    if (!ord || !matched) {
        free(ord);
        free(matched);
        return FTSK_E_NOMEM;
    }
    for (i = 0; i < m; i++)
        ord[i] = &plists[i];

    while (active > 0) {
        uint32_t p, pivot_doc;
        double threshold, acc = 0.0;

        if (check_int && ((++steps & 255u) == 0) && check_int(int_ud)) {
            free(ord);
            free(matched);
            return FTSK_E_INTERRUPT;
        }
        {
            uint32_t na = 0;
            for (i = 0; i < active; i++)
                if (ord[i]->cur_doc != UINT32_MAX)
                    ord[na++] = ord[i];
            active = na;
            if (!active)
                break;
        }
        for (i = 1u; i < active; i++) {
            ftsk_plist_t* key = ord[i];
            uint32_t j = i;
            while (j > 0 && ord[j - 1u]->cur_doc > key->cur_doc) {
                ord[j] = ord[j - 1u];
                j--;
            }
            ord[j] = key;
        }

        threshold = (heap->n == heap->limit) ? heap->items[0].score : 0.0;
        p = active;
        for (i = 0; i < active; i++) {
            acc += ord[i]->max_score;
            if (heap->n < heap->limit || acc >= threshold - FTSK_EPS) {
                p = i;
                break;
            }
        }
        if (p == active)
            break;

        pivot_doc = ord[p]->cur_doc;
        while (p + 1u < active && ord[p + 1u]->cur_doc == pivot_doc)
            p++;

        if (heap->n == heap->limit) {
            double blk_upper = 0.0;
            uint32_t min_blk_end = UINT32_MAX;
            for (i = 0; i <= p; i++) {
                uint32_t bend = UINT32_MAX;
                blk_upper += ftsk_plist_block_max_at(ord[i], pivot_doc, &bend);
                if (bend < min_blk_end)
                    min_blk_end = bend;
            }
            if (blk_upper < threshold - FTSK_EPS) {
                uint32_t next_doc = (min_blk_end < UINT32_MAX) ? (min_blk_end + 1u) : UINT32_MAX;
                uint32_t pick = 0;
                if (p + 1u < active && ord[p + 1u]->cur_doc < next_doc)
                    next_doc = ord[p + 1u]->cur_doc;
                if (next_doc <= pivot_doc)
                    next_doc = pivot_doc + 1u;
                for (i = 1u; i <= p; i++)
                    if (ord[i]->max_score > ord[pick]->max_score)
                        pick = i;
                ftsk_plist_seek(ord[pick], next_doc);
                continue;
            }
        }

        if (ord[0]->cur_doc == pivot_doc) {
            if (ftsk_seg_is_live(seg, pivot_doc)) {
                uint32_t nm = 0;
                double score = 0.0;
                for (i = 0; i <= p; i++)
                    if (ord[i]->cur_doc == pivot_doc)
                        matched[nm++] = i;
                for (i = 1u; i < nm; i++) {
                    uint32_t key = matched[i];
                    uint32_t j = i;
                    while (j > 0 && ord[matched[j - 1u]]->leaf_id > ord[key]->leaf_id) {
                        matched[j] = matched[j - 1u];
                        j--;
                    }
                    matched[j] = key;
                }
                for (i = 0; i < nm; i++) {
                    const ftsk_plist_t* pl = ord[matched[i]];
                    uint32_t dl = ftsk_seg_field_len(seg, pl->field_idx, pivot_doc);
                    score += ftsk_bm25(pl->term_w, pl->cur_tf, dl, pl->avgdl, pl->k1, pl->b);
                }
                ftsk_heap_push(heap, seg, pivot_doc, score);
            }
            for (i = 0; i <= p; i++)
                if (ord[i]->cur_doc == pivot_doc)
                    ftsk_plist_seek(ord[i], pivot_doc + 1u);
        } else {
            uint32_t pick = 0;
            for (i = 1u; i < p; i++)
                if (ord[i]->cur_doc < pivot_doc && ord[i]->max_score > ord[pick]->max_score)
                    pick = i;
            ftsk_plist_seek(ord[pick], pivot_doc);
        }
    }

    free(ord);
    free(matched);
    return FTSK_OK;
}

typedef struct {
    int matched;
    int pos;
    double score;
} ftsk_eval_t;

static ftsk_eval_t ftsk_eval_ast_at(const ftsk_qnode_t* nodes, int32_t nid, const ftsk_seg_t* seg,
    ftsk_plist_t* plists, const int* has_pl, uint32_t doc_id)
{
    ftsk_eval_t r = { 0, 0, 0.0 };
    const ftsk_qnode_t* n;
    if (nid < 0)
        return r;
    n = &nodes[nid];
    switch (n->kind) {
    case Q_TERM: {
        uint32_t i;
        for (i = 0; i < n->leaf_count; i++) {
            uint32_t lid = n->leaf_start + i;
            if (!has_pl[lid])
                continue;
            ftsk_plist_seek(&plists[lid], doc_id);
            if (plists[lid].cur_doc == doc_id) {
                uint32_t dl = ftsk_seg_field_len(seg, plists[lid].field_idx, doc_id);
                r.matched = 1;
                r.pos = 1;
                r.score += ftsk_bm25(plists[lid].term_w, plists[lid].cur_tf, dl,
                    plists[lid].avgdl, plists[lid].k1, plists[lid].b);
            }
        }
        return r;
    }
    case Q_AND: {
        ftsk_eval_t a = ftsk_eval_ast_at(nodes, n->left, seg, plists, has_pl, doc_id);
        ftsk_eval_t b = ftsk_eval_ast_at(nodes, n->right, seg, plists, has_pl, doc_id);
        r.matched = a.matched && b.matched;
        r.pos = a.pos || b.pos;
        r.score = a.score + b.score;
        return r;
    }
    case Q_OR: {
        ftsk_eval_t a = ftsk_eval_ast_at(nodes, n->left, seg, plists, has_pl, doc_id);
        ftsk_eval_t b = ftsk_eval_ast_at(nodes, n->right, seg, plists, has_pl, doc_id);
        r.matched = a.matched || b.matched;
        r.pos = a.pos || b.pos;
        r.score = (a.matched ? a.score : 0.0) + (b.matched ? b.score : 0.0);
        return r;
    }
    case Q_NOT: {
        ftsk_eval_t a = ftsk_eval_ast_at(nodes, n->left, seg, plists, has_pl, doc_id);
        r.matched = !a.matched;
        r.pos = 0;
        r.score = 0.0;
        return r;
    }
    }
    return r;
}

static void ftsk_mark_positive_leaves(const ftsk_qnode_t* nodes, int32_t nid, int negated, int* pos_leaf)
{
    const ftsk_qnode_t* n;
    if (nid < 0)
        return;
    n = &nodes[nid];
    if (n->kind == Q_TERM) {
        if (!negated) {
            uint32_t i;
            for (i = 0; i < n->leaf_count; i++)
                pos_leaf[n->leaf_start + i] = 1;
        }
        return;
    }
    if (n->kind == Q_NOT) {
        ftsk_mark_positive_leaves(nodes, n->left, !negated, pos_leaf);
        return;
    }
    ftsk_mark_positive_leaves(nodes, n->left, negated, pos_leaf);
    ftsk_mark_positive_leaves(nodes, n->right, negated, pos_leaf);
}

static int ftsk_search_seg_bool(const ftsk_qnode_t* nodes, int32_t root, const ftsk_seg_t* seg,
    ftsk_plist_t* plists, const int* has_pl, const int* pos_leaf, uint32_t n_leaves,
    ftsk_heap_t* heap, int (*check_int)(void*), void* int_ud)
{
    uint32_t steps = 0;
    for (;;) {
        uint32_t min_doc = UINT32_MAX, i;
        if (check_int && ((++steps & 255u) == 0) && check_int(int_ud))
            return FTSK_E_INTERRUPT;
        for (i = 0; i < n_leaves; i++) {
            if (!pos_leaf[i] || !has_pl[i])
                continue;
            if (plists[i].cur_doc < min_doc)
                min_doc = plists[i].cur_doc;
        }
        if (min_doc == UINT32_MAX)
            break;
        if (ftsk_seg_is_live(seg, min_doc)) {
            ftsk_eval_t ev = ftsk_eval_ast_at(nodes, root, seg, plists, has_pl, min_doc);
            if (ev.matched && ev.pos)
                ftsk_heap_push(heap, seg, min_doc, ev.score);
        }
        for (i = 0; i < n_leaves; i++) {
            if (!pos_leaf[i] || !has_pl[i])
                continue;
            if (plists[i].cur_doc == min_doc)
                ftsk_plist_seek(&plists[i], min_doc + 1u);
        }
    }
    return FTSK_OK;
}

static int ftsk_finalize_results(ftsk_heap_t* heap, ftsk_search_result_t* out)
{
    uint32_t i, j;
    size_t arena_len = 0, off = 0;

    memset(out, 0, sizeof *out);
    if (!heap->n)
        return FTSK_OK;
    for (i = 1u; i < heap->n; i++) {
        ftsk_heap_item_t key = heap->items[i];
        j = i;
        while (j > 0 && ftsk_item_better(&key, &heap->items[j - 1u])) {
            heap->items[j] = heap->items[j - 1u];
            j--;
        }
        heap->items[j] = key;
    }
    for (i = 0; i < heap->n; i++) {
        size_t idl = 0;
        (void)ftsk_seg_doc_id(heap->items[i].seg, heap->items[i].doc_id, &idl);
        arena_len += idl + 1u;
    }
    out->hits = calloc(heap->n, sizeof *out->hits);
    out->id_arena = malloc(arena_len ? arena_len : 1u);
    if (!out->hits || !out->id_arena) {
        ftsk_search_result_free(out);
        return FTSK_E_NOMEM;
    }
    out->n_hits = heap->n;
    for (i = 0; i < heap->n; i++) {
        size_t idl = 0;
        const char* id = ftsk_seg_doc_id(heap->items[i].seg, heap->items[i].doc_id, &idl);
        memcpy(out->id_arena + off, id, idl);
        out->id_arena[off + idl] = '\0';
        out->hits[i].id = out->id_arena + off;
        out->hits[i].id_len = idl;
        out->hits[i].score = heap->items[i].score;
        off += idl + 1u;
    }
    return FTSK_OK;
}

static int ftsk_search_impl(const ftsk_index_t* idx, const char* query, size_t query_len,
    const ftsk_search_opts_t* opts, int exhaustive, ftsk_search_result_t* out)
{
    ftsk_qparser_t p;
    int32_t root = -1;
    ftsk_heap_t heap = { 0 };
    uint32_t limit = 10u, max_exp = 64u, f, s;
    double k1, b;
    int default_and = 0;
    uint64_t fmask = 0;
    int (*check_int)(void*) = NULL;
    void* int_ud = NULL;
    int rc = FTSK_OK;

    if (!idx || !out || (!query && query_len))
        return FTSK_E_ARG;
    memset(out, 0, sizeof *out);
    if (query_len && !ftsk_valid_utf8((const uint8_t*)query, query_len))
        return FTSK_E_UTF8;

    k1 = idx->k1;
    b = idx->b;
    for (f = 0; f < idx->n_fields; f++)
        fmask |= (uint64_t)1 << f;

    if (opts) {
        limit = opts->limit;
        default_and = opts->default_and;
        if (opts->k1 >= 0.0)
            k1 = opts->k1;
        if (opts->b >= 0.0)
            b = opts->b;
        if (opts->max_expansions > 0)
            max_exp = opts->max_expansions;
        if (opts->n_field_filter > 0) {
            if (!opts->field_mask_idx)
                return FTSK_E_ARG;
            fmask = 0;
            for (f = 0; f < opts->n_field_filter; f++) {
                if (opts->field_mask_idx[f] >= idx->n_fields)
                    return FTSK_E_ARG;
                fmask |= (uint64_t)1 << opts->field_mask_idx[f];
            }
        }
        check_int = opts->check_interrupt;
        int_ud = opts->interrupt_ud;
    }
    if (!isfinite(k1) || k1 < 0.0 || k1 > 100.0 || !isfinite(b) || b < 0.0 || b > 1.0)
        return FTSK_E_ARG;
    if (max_exp > FTSK_MAX_EXPANSIONS)
        return FTSK_E_LIMIT;

    memset(&p, 0, sizeof p);
    p.idx = idx;
    p.s = query ? query : "";
    p.len = query_len;
    p.default_and = default_and;
    p.field_mask = fmask;
    p.max_expansions = max_exp;
    p.k1 = k1;
    p.b = b;
    p.total_live = ftsk_index_doc_count(idx);

    for (f = 0; f < idx->n_fields; f++) {
        uint64_t live_len = 0;
        for (s = 0; s < idx->n_segs; s++)
            live_len += idx->segs[s]->fields[f].live_len;
        p.avgdl[f] = (p.total_live > 0 && live_len > 0) ? ((double)live_len / (double)p.total_live) : 1.0;
    }

    ftsk_skip_ws(&p);
    if (p.pos >= p.len)
        return FTSK_OK;
    root = ftsk_parse_or(&p);
    if (root < 0) {
        rc = p.err ? p.err : FTSK_E_QUERY;
        goto done;
    }
    ftsk_skip_ws(&p);
    if (p.pos < p.len) {
        rc = FTSK_E_QUERY;
        goto done;
    }
    if (!p.total_live || !limit || !p.n_leaves)
        goto done;

    heap.limit = limit;
    heap.items = calloc(limit, sizeof *heap.items);
    if (!heap.items) {
        rc = FTSK_E_NOMEM;
        goto done;
    }

    {
        ftsk_plist_t* plists = calloc(p.n_leaves, sizeof *plists);
        int* has_pl = calloc(p.n_leaves, sizeof *has_pl);
        int* pos_leaf = calloc(p.n_leaves, sizeof *pos_leaf);
        int pure_or = ftsk_is_pure_or(p.nodes, root);

        if (!plists || !has_pl || !pos_leaf) {
            free(plists);
            free(has_pl);
            free(pos_leaf);
            rc = FTSK_E_NOMEM;
            goto done;
        }
        ftsk_mark_positive_leaves(p.nodes, root, 0, pos_leaf);

        for (s = 0; s < idx->n_segs && !rc; s++) {
            const ftsk_seg_t* seg = idx->segs[s];
            uint32_t i, active_n = 0;
            if (!seg->live_docs)
                continue;
            if (exhaustive) {
                uint32_t d;
                for (i = 0; i < p.n_leaves; i++)
                    has_pl[i] = ftsk_plist_init(&plists[i], seg, i, &p.leaves[i], k1, b);
                for (d = 0; d < seg->n_docs; d++) {
                    if (check_int && ((d & 255u) == 0) && check_int(int_ud)) {
                        rc = FTSK_E_INTERRUPT;
                        break;
                    }
                    if (!ftsk_seg_is_live(seg, d))
                        continue;
                    {
                        ftsk_eval_t ev = ftsk_eval_ast_at(p.nodes, root, seg, plists, has_pl, d);
                        if (ev.matched && ev.pos)
                            ftsk_heap_push(&heap, seg, d, ev.score);
                    }
                }
            } else if (pure_or) {
                for (i = 0; i < p.n_leaves; i++) {
                    if (ftsk_plist_init(&plists[active_n], seg, i, &p.leaves[i], k1, b))
                        active_n++;
                }
                rc = ftsk_search_seg_wand(seg, plists, active_n, &heap, check_int, int_ud);
            } else {
                for (i = 0; i < p.n_leaves; i++)
                    has_pl[i] = ftsk_plist_init(&plists[i], seg, i, &p.leaves[i], k1, b);
                rc = ftsk_search_seg_bool(p.nodes, root, seg, plists, has_pl, pos_leaf, p.n_leaves, &heap, check_int, int_ud);
            }
        }
        free(plists);
        free(has_pl);
        free(pos_leaf);
    }

    if (!rc)
        rc = ftsk_finalize_results(&heap, out);

done:
    free(heap.items);
    ftsk_qparser_free(&p);
    return rc;
}

int ftsk_index_search(const ftsk_index_t* idx, const char* query, size_t query_len,
    const ftsk_search_opts_t* opts, ftsk_search_result_t* out)
{
    return ftsk_search_impl(idx, query, query_len, opts, 0, out);
}

int ftsk_index_search_exhaustive(const ftsk_index_t* idx, const char* query, size_t query_len,
    const ftsk_search_opts_t* opts, ftsk_search_result_t* out)
{
    return ftsk_search_impl(idx, query, query_len, opts, 1, out);
}

void ftsk_search_result_free(ftsk_search_result_t* r)
{
    if (!r)
        return;
    free(r->hits);
    free(r->id_arena);
    memset(r, 0, sizeof *r);
}
