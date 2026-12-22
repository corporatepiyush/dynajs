#include "ftsk-internal.h"
#include "../dyn-par.h"

typedef struct {
    uint8_t* data;
    size_t len;
    size_t cap;
} ftsk_buf_t;

static int ftsk_buf_reserve(ftsk_buf_t* b, size_t extra)
{
    size_t need, cap;
    uint8_t* p;
    if (extra > SIZE_MAX - b->len)
        return FTSK_E_NOMEM;
    need = b->len + extra;
    if (need <= b->cap)
        return FTSK_OK;
    cap = b->cap ? b->cap : 256u;
    while (cap < need) {
        if (cap > SIZE_MAX / 2u) {
            cap = need;
            break;
        }
        cap *= 2u;
    }
    p = b->data ? realloc(b->data, cap) : malloc(cap);
    if (!p)
        return FTSK_E_NOMEM;
    b->data = p;
    b->cap = cap;
    return FTSK_OK;
}

static int ftsk_buf_append(ftsk_buf_t* b, const void* src, size_t n)
{
    int rc;
    if (!n)
        return FTSK_OK;
    rc = ftsk_buf_reserve(b, n);
    if (rc)
        return rc;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    return FTSK_OK;
}

static int ftsk_buf_u32(ftsk_buf_t* b, uint32_t v)
{
    uint8_t tmp[4];
    ftsk_wr32(tmp, v);
    return ftsk_buf_append(b, tmp, 4u);
}

uint32_t ftsk_seg_crc32c(const uint8_t* image, size_t len)
{
    static const uint8_t zero4[4] = { 0, 0, 0, 0 };
    uint32_t crc;
    if (len < FTSK_SEG_HDR)
        return 0;
    crc = dyn_crc32c_update(0, image, 28u);
    crc = dyn_crc32c_update(crc, zero4, 4u);
    return dyn_crc32c_update(crc, image + 32u, len - 32u);
}

static int ftsk_valid_name(const char* s, size_t n, size_t max_len, int forbid_id)
{
    if (!s || !n || n > max_len)
        return 0;
    if (memchr(s, 0, n))
        return 0;
    if (!ftsk_valid_utf8((const uint8_t*)s, n))
        return 0;
    if (forbid_id && n == 2u && s[0] == 'i' && s[1] == 'd')
        return 0;
    return 1;
}

static uint32_t ftsk_next_pow2(uint32_t n)
{
    uint32_t p = 16u;
    while (p < n && p < (1u << 30))
        p <<= 1u;
    return p;
}

static int ftsk_ht_build_ids(ftsk_seg_t* seg)
{
    uint32_t cap, mask, d;
    if (!seg->n_docs)
        return FTSK_OK;
    if (seg->n_docs > (1u << 28))
        return FTSK_E_LIMIT;
    cap = ftsk_next_pow2(seg->n_docs * 2u);
    seg->id_ht = calloc(cap, sizeof *seg->id_ht);
    if (!seg->id_ht)
        return FTSK_E_NOMEM;
    mask = cap - 1u;
    seg->id_ht_mask = mask;
    for (d = 0; d < seg->n_docs; d++) {
        size_t len = 0;
        const char* id = ftsk_seg_doc_id(seg, d, &len);
        uint32_t slot = dyn_xxh32((const uint8_t*)id, len, 0x9E3779B9u) & mask;
        while (seg->id_ht[slot]) {
            uint32_t prev = seg->id_ht[slot] - 1u;
            size_t plen = 0;
            const char* pid = ftsk_seg_doc_id(seg, prev, &plen);
            if (plen == len && memcmp(pid, id, len) == 0)
                return FTSK_E_DUP;
            slot = (slot + 1u) & mask;
        }
        seg->id_ht[slot] = d + 1u;
    }
    return FTSK_OK;
}

int ftsk_seg_find_doc(const ftsk_seg_t* seg, const char* id, size_t id_len, uint32_t* out_doc)
{
    uint32_t slot;
    if (!seg || !seg->n_docs || !seg->id_ht)
        return 0;
    slot = dyn_xxh32((const uint8_t*)id, id_len, 0x9E3779B9u) & seg->id_ht_mask;
    while (seg->id_ht[slot]) {
        uint32_t d = seg->id_ht[slot] - 1u;
        size_t len = 0;
        const char* cur = ftsk_seg_doc_id(seg, d, &len);
        if (len == id_len && memcmp(cur, id, id_len) == 0) {
            *out_doc = d;
            return 1;
        }
        slot = (slot + 1u) & seg->id_ht_mask;
    }
    return 0;
}

int ftsk_seg_delete_doc(ftsk_seg_t* seg, uint32_t doc_id)
{
    uint32_t f;
    if (!seg || doc_id >= seg->n_docs)
        return 0;
    if (!ftsk_seg_is_live(seg, doc_id))
        return 0;
    seg->live_bits[doc_id >> 3] &= (uint8_t)~(1u << (doc_id & 7u));
    seg->live_docs--;
    for (f = 0; f < seg->n_fields; f++)
        seg->fields[f].live_len -= (uint64_t)ftsk_seg_field_len(seg, f, doc_id);
    return 1;
}

int ftsk_seg_decode_block(const uint8_t* data, size_t data_len, uint32_t count,
    uint32_t base_doc, uint32_t docs_out[FTSK_BLOCK_DOCS], uint32_t tfs_out[FTSK_BLOCK_DOCS])
{
    size_t pos = 0;
    uint32_t i, cur = base_doc;
    if (!count || count > FTSK_BLOCK_DOCS)
        return FTSK_E_FORMAT;
    for (i = 0; i < count; i++) {
        uint32_t delta = 0, tfm1 = 0;
        if (ftsk_varint_dec(data, data_len, &pos, &delta))
            return FTSK_E_FORMAT;
        if (i == 0) {
            if (delta > UINT32_MAX - cur)
                return FTSK_E_FORMAT;
            cur += delta;
        } else {
            if (cur == UINT32_MAX || delta > UINT32_MAX - cur - 1u)
                return FTSK_E_FORMAT;
            cur += 1u + delta;
        }
        if (ftsk_varint_dec(data, data_len, &pos, &tfm1))
            return FTSK_E_FORMAT;
        if (tfm1 == UINT32_MAX)
            return FTSK_E_FORMAT;
        docs_out[i] = cur;
        tfs_out[i] = tfm1 + 1u;
    }
    if (pos != data_len)
        return FTSK_E_FORMAT;
    return FTSK_OK;
}

typedef struct {
    uint32_t doc;
    uint32_t tf;
} ftsk_post_t;

static int ftsk_encode_postings(ftsk_buf_t* post_buf, const ftsk_post_t* posts, uint32_t df,
    const uint32_t* field_lens, uint32_t* out_rel_off)
{
    uint32_t n_blocks = (df + FTSK_BLOCK_DOCS - 1u) / FTSK_BLOCK_DOCS;
    size_t start_off = post_buf->len;
    size_t hdr_size = 4u + (size_t)n_blocks * FTSK_BLK_HDR;
    uint32_t b, prev_last = 0;
    size_t payload_start;
    int rc;

    if (start_off > UINT32_MAX)
        return FTSK_E_LIMIT;
    *out_rel_off = (uint32_t)start_off;
    rc = ftsk_buf_reserve(post_buf, hdr_size);
    if (rc)
        return rc;
    memset(post_buf->data + start_off, 0, hdr_size);
    post_buf->len += hdr_size;
    payload_start = post_buf->len;

    for (b = 0; b < n_blocks; b++) {
        uint32_t idx0 = b * FTSK_BLOCK_DOCS;
        uint32_t count = (b + 1u < n_blocks) ? FTSK_BLOCK_DOCS : (df - idx0);
        uint32_t base_doc = b == 0 ? 0u : prev_last + 1u;
        uint32_t max_tf = 0, min_len = UINT32_MAX, i;
        size_t blk_off = post_buf->len - payload_start;
        if (blk_off > UINT32_MAX)
            return FTSK_E_LIMIT;
        for (i = 0; i < count; i++) {
            uint32_t d = posts[idx0 + i].doc;
            uint32_t tf = posts[idx0 + i].tf;
            uint32_t dl = field_lens[d];
            uint32_t delta = (i == 0) ? (d - base_doc) : (d - posts[idx0 + i - 1u].doc - 1u);
            uint8_t tmp[10];
            size_t n1 = ftsk_varint_enc(delta, tmp);
            size_t n2 = ftsk_varint_enc(tf - 1u, tmp + n1);
            rc = ftsk_buf_append(post_buf, tmp, n1 + n2);
            if (rc)
                return rc;
            if (tf > max_tf)
                max_tf = tf;
            if (dl < min_len)
                min_len = dl;
        }
        prev_last = posts[idx0 + count - 1u].doc;
        {
            uint8_t* hp = post_buf->data + start_off + 4u + (size_t)b * FTSK_BLK_HDR;
            ftsk_wr32(hp, prev_last);
            ftsk_wr32(hp + 4u, max_tf);
            ftsk_wr32(hp + 8u, min_len);
            ftsk_wr32(hp + 12u, (uint32_t)blk_off);
        }
    }
    if (post_buf->len - payload_start > UINT32_MAX)
        return FTSK_E_LIMIT;
    ftsk_wr32(post_buf->data + start_off, (uint32_t)(post_buf->len - payload_start));
    return FTSK_OK;
}

typedef struct {
    uint32_t term_off;
    uint32_t term_len;
    uint32_t df;
    uint32_t last_doc;
    uint32_t last_post_idx;
} ftsk_bterm_t;

typedef struct {
    uint32_t term_idx;
    uint32_t doc;
    uint32_t tf;
} ftsk_raw_post_t;

typedef struct {
    ftsk_buf_t arena;
    ftsk_bterm_t* terms;
    uint32_t n_terms;
    uint32_t term_cap;
    uint32_t* ht;
    uint32_t ht_mask;
    ftsk_raw_post_t* posts;
    uint32_t n_posts;
    uint32_t post_cap;
    uint32_t cur_doc;
    uint32_t cur_len;
} ftsk_field_acc_t;

static void ftsk_field_acc_free(ftsk_field_acc_t* acc)
{
    free(acc->arena.data);
    free(acc->terms);
    free(acc->ht);
    free(acc->posts);
    memset(acc, 0, sizeof *acc);
}

static int ftsk_acc_grow_ht(ftsk_field_acc_t* acc)
{
    size_t new_cap;
    uint32_t* nht;
    uint32_t i, mask;
    if (acc->ht_mask >= (1u << 27))
        return FTSK_E_LIMIT;
    new_cap = acc->ht_mask ? ((size_t)acc->ht_mask + 1u) * 2u : 64u;
    if (new_cap > SIZE_MAX / sizeof *nht)
        return FTSK_E_NOMEM;
    mask = (uint32_t)(new_cap - 1u);
    nht = calloc(new_cap, sizeof *nht);
    if (!nht)
        return FTSK_E_NOMEM;
    for (i = 0; i < acc->n_terms; i++) {
        const uint8_t* s = acc->arena.data + acc->terms[i].term_off;
        uint32_t slot = dyn_xxh32(s, acc->terms[i].term_len, 0x517CC1B7u) & mask;
        while (nht[slot])
            slot = (slot + 1u) & mask;
        nht[slot] = i + 1u;
    }
    free(acc->ht);
    acc->ht = nht;
    acc->ht_mask = mask;
    return FTSK_OK;
}

static int ftsk_acc_tok(void* ud, const char* tok, size_t len)
{
    ftsk_field_acc_t* acc = ud;
    uint32_t h, slot, tidx;
    int rc;

    if (acc->cur_len == UINT32_MAX)
        return FTSK_E_LIMIT;
    acc->cur_len++;
    if (!acc->ht || (acc->n_terms + 1u) * 2u > acc->ht_mask + 1u) {
        rc = ftsk_acc_grow_ht(acc);
        if (rc)
            return rc;
    }
    h = dyn_xxh32((const uint8_t*)tok, len, 0x517CC1B7u);
    slot = h & acc->ht_mask;
    while (acc->ht[slot]) {
        uint32_t idx = acc->ht[slot] - 1u;
        if (acc->terms[idx].term_len == len
            && memcmp(acc->arena.data + acc->terms[idx].term_off, tok, len) == 0) {
            tidx = idx;
            goto found;
        }
        slot = (slot + 1u) & acc->ht_mask;
    }
    if (acc->n_terms == acc->term_cap) {
        uint32_t ncap = acc->term_cap ? acc->term_cap * 2u : 32u;
        ftsk_bterm_t* nt;
        if (acc->term_cap >= (1u << 28))
            return FTSK_E_LIMIT;
        nt = realloc(acc->terms, (size_t)ncap * sizeof *nt);
        if (!nt)
            return FTSK_E_NOMEM;
        acc->terms = nt;
        acc->term_cap = ncap;
    }
    if (acc->arena.len > UINT32_MAX - len)
        return FTSK_E_LIMIT;
    tidx = acc->n_terms;
    acc->terms[tidx].term_off = (uint32_t)acc->arena.len;
    acc->terms[tidx].term_len = (uint32_t)len;
    acc->terms[tidx].df = 0;
    acc->terms[tidx].last_doc = UINT32_MAX;
    acc->terms[tidx].last_post_idx = 0;
    rc = ftsk_buf_append(&acc->arena, tok, len);
    if (rc)
        return rc;
    acc->n_terms++;
    acc->ht[slot] = tidx + 1u;

found:
    if (acc->terms[tidx].last_doc == acc->cur_doc) {
        uint32_t pidx = acc->terms[tidx].last_post_idx;
        if (acc->posts[pidx].tf < UINT32_MAX)
            acc->posts[pidx].tf++;
        return FTSK_OK;
    }
    if (acc->n_posts == acc->post_cap) {
        uint32_t ncap = acc->post_cap ? acc->post_cap * 2u : 64u;
        ftsk_raw_post_t* np;
        if (acc->post_cap >= (1u << 28))
            return FTSK_E_LIMIT;
        np = realloc(acc->posts, (size_t)ncap * sizeof *np);
        if (!np)
            return FTSK_E_NOMEM;
        acc->posts = np;
        acc->post_cap = ncap;
    }
    acc->terms[tidx].last_doc = acc->cur_doc;
    acc->terms[tidx].last_post_idx = acc->n_posts;
    acc->terms[tidx].df++;
    acc->posts[acc->n_posts].term_idx = tidx;
    acc->posts[acc->n_posts].doc = acc->cur_doc;
    acc->posts[acc->n_posts].tf = 1u;
    acc->n_posts++;
    return FTSK_OK;
}

typedef struct {
    const uint8_t* arena;
    const ftsk_bterm_t* terms;
} ftsk_sort_ctx_t;

static void ftsk_sort_terms_rec(uint32_t* idx, uint32_t* tmp, uint32_t lo, uint32_t hi, const ftsk_sort_ctx_t* sc)
{
    uint32_t mid, i, j, k;
    if (hi - lo <= 1u)
        return;
    mid = lo + (hi - lo) / 2u;
    ftsk_sort_terms_rec(idx, tmp, lo, mid, sc);
    ftsk_sort_terms_rec(idx, tmp, mid, hi, sc);
    i = lo;
    j = mid;
    k = lo;
    while (i < mid && j < hi) {
        const ftsk_bterm_t* a = &sc->terms[idx[i]];
        const ftsk_bterm_t* b = &sc->terms[idx[j]];
        size_t ml = a->term_len < b->term_len ? a->term_len : b->term_len;
        int c = ml ? memcmp(sc->arena + a->term_off, sc->arena + b->term_off, ml) : 0;
        if (c == 0)
            c = (a->term_len > b->term_len) - (a->term_len < b->term_len);
        tmp[k++] = (c <= 0) ? idx[i++] : idx[j++];
    }
    while (i < mid)
        tmp[k++] = idx[i++];
    while (j < hi)
        tmp[k++] = idx[j++];
    memcpy(idx + lo, tmp + lo, (size_t)(hi - lo) * sizeof *idx);
}

static int ftsk_build_field_data(const ftsk_field_acc_t* acc, const uint32_t* field_lens,
    uint8_t** out_fst, size_t* out_fst_len, ftsk_buf_t* out_post)
{
    uint32_t* order = NULL;
    uint32_t* tmp = NULL;
    uint32_t* starts = NULL;
    uint32_t* curs = NULL;
    ftsk_post_t* grouped = NULL;
    fstk_builder_t* fb = NULL;
    uint32_t i;
    int rc = FTSK_OK;

    fb = fstk_builder_new(NULL);
    if (!fb)
        return FTSK_E_NOMEM;
    if (acc->n_terms == 0) {
        if (fstk_builder_finish(fb, out_fst, out_fst_len))
            rc = FTSK_E_NOMEM;
        fstk_builder_free(fb);
        return rc;
    }
    order = malloc((size_t)acc->n_terms * sizeof *order);
    tmp = malloc((size_t)acc->n_terms * sizeof *tmp);
    starts = malloc((size_t)acc->n_terms * sizeof *starts);
    curs = malloc((size_t)acc->n_terms * sizeof *curs);
    grouped = malloc((size_t)acc->n_posts * sizeof *grouped);
    if (!order || !tmp || !starts || !curs || !grouped) {
        rc = FTSK_E_NOMEM;
        goto done;
    }
    {
        uint32_t off = 0;
        for (i = 0; i < acc->n_terms; i++) {
            order[i] = i;
            starts[i] = off;
            curs[i] = off;
            off += acc->terms[i].df;
        }
    }
    for (i = 0; i < acc->n_posts; i++) {
        uint32_t t = acc->posts[i].term_idx;
        uint32_t pos = curs[t]++;
        grouped[pos].doc = acc->posts[i].doc;
        grouped[pos].tf = acc->posts[i].tf;
    }
    {
        ftsk_sort_ctx_t sc = { acc->arena.data, acc->terms };
        ftsk_sort_terms_rec(order, tmp, 0, acc->n_terms, &sc);
    }
    for (i = 0; i < acc->n_terms; i++) {
        uint32_t t = order[i];
        uint32_t rel_off = 0;
        uint64_t val;
        rc = ftsk_encode_postings(out_post, grouped + starts[t], acc->terms[t].df, field_lens, &rel_off);
        if (rc)
            goto done;
        val = ((uint64_t)acc->terms[t].df << 32) | (uint64_t)rel_off;
        if (fstk_builder_add(fb, acc->arena.data + acc->terms[t].term_off, acc->terms[t].term_len, val)) {
            rc = FTSK_E_NOMEM;
            goto done;
        }
    }
    if (fstk_builder_finish(fb, out_fst, out_fst_len))
        rc = FTSK_E_NOMEM;
done:
    fstk_builder_free(fb);
    free(order);
    free(tmp);
    free(starts);
    free(curs);
    free(grouped);
    return rc;
}

static int ftsk_assemble_segment_ex(const ftsk_field_spec_t* fields, uint32_t n_fields,
    uint32_t n_docs, const uint32_t* doc_id_offs, const uint8_t* doc_id_blob, size_t doc_id_blob_len,
    const uint32_t* field_lens, const uint64_t* field_totals,
    uint8_t* const* fst_imgs, const size_t* fst_lens,
    const ftsk_buf_t* post_bufs, int skip_crc, uint8_t** out_image, size_t* out_len)
{
    ftsk_buf_t img = { 0 };
    uint32_t f;
    uint32_t live_bits_len = (n_docs + 7u) / 8u;
    size_t name_blob_off, cur_off;
    int rc = FTSK_OK;

    rc = ftsk_buf_reserve(&img, FTSK_SEG_HDR + (size_t)n_fields * FTSK_FIELD_REC);
    if (rc)
        goto fail;
    img.len = FTSK_SEG_HDR + (size_t)n_fields * FTSK_FIELD_REC;
    memset(img.data, 0, img.len);
    name_blob_off = img.len;
    for (f = 0; f < n_fields; f++) {
        rc = ftsk_buf_append(&img, fields[f].name, fields[f].name_len);
        if (rc)
            goto fail;
    }
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_WIN32)
    rc = ftsk_buf_append(&img, doc_id_offs, ((size_t)n_docs + 1u) * 4u);
    if (rc)
        goto fail;
#else
    {
        uint32_t d;
        for (d = 0; d <= n_docs; d++) {
            rc = ftsk_buf_u32(&img, doc_id_offs[d]);
            if (rc)
                goto fail;
        }
    }
#endif
    rc = ftsk_buf_append(&img, doc_id_blob, doc_id_blob_len);
    if (rc)
        goto fail;
#if (defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__) || defined(_WIN32)
    if (n_docs) {
        rc = ftsk_buf_append(&img, field_lens, (size_t)n_fields * (size_t)n_docs * 4u);
        if (rc)
            goto fail;
    }
#else
    for (f = 0; f < n_fields; f++) {
        uint32_t d;
        for (d = 0; d < n_docs; d++) {
            rc = ftsk_buf_u32(&img, field_lens[(size_t)f * (size_t)n_docs + d]);
            if (rc)
                goto fail;
        }
    }
#endif
    if (live_bits_len) {
        size_t pos = img.len;
        rc = ftsk_buf_reserve(&img, live_bits_len);
        if (rc)
            goto fail;
        memset(img.data + pos, 0xFF, live_bits_len);
        if (n_docs & 7u)
            img.data[pos + live_bits_len - 1u] = (uint8_t)((1u << (n_docs & 7u)) - 1u);
        img.len += live_bits_len;
    }
    cur_off = name_blob_off;
    for (f = 0; f < n_fields; f++) {
        size_t fst_off = img.len;
        size_t post_off;
        if (fst_off > UINT32_MAX || fst_lens[f] > UINT32_MAX) {
            rc = FTSK_E_LIMIT;
            goto fail;
        }
        rc = ftsk_buf_append(&img, fst_imgs[f], fst_lens[f]);
        if (rc)
            goto fail;
        post_off = img.len;
        if (post_off > UINT32_MAX || post_bufs[f].len > UINT32_MAX) {
            rc = FTSK_E_LIMIT;
            goto fail;
        }
        rc = ftsk_buf_append(&img, post_bufs[f].data, post_bufs[f].len);
        if (rc)
            goto fail;
        {
            uint8_t* fp = img.data + FTSK_SEG_HDR + (size_t)f * FTSK_FIELD_REC;
            ftsk_wr32(fp, (uint32_t)(cur_off - name_blob_off));
            ftsk_wr32(fp + 4u, (uint32_t)fields[f].name_len);
            ftsk_wr64(fp + 8u, ftsk_f64_to_u64(fields[f].weight));
            ftsk_wr64(fp + 16u, field_totals[f]);
            ftsk_wr32(fp + 24u, (uint32_t)fst_off);
            ftsk_wr32(fp + 28u, (uint32_t)fst_lens[f]);
            ftsk_wr32(fp + 32u, (uint32_t)post_off);
            ftsk_wr32(fp + 36u, (uint32_t)post_bufs[f].len);
        }
        cur_off += fields[f].name_len;
    }
    if (img.len > FTSK_MAX_IMAGE) {
        rc = FTSK_E_LIMIT;
        goto fail;
    }
    memcpy(img.data, FTSK_SEG_MAGIC, 8u);
    ftsk_wr32(img.data + 8u, FTSK_VERSION);
    ftsk_wr32(img.data + 12u, 0u);
    ftsk_wr32(img.data + 16u, n_fields);
    ftsk_wr32(img.data + 20u, n_docs);
    ftsk_wr32(img.data + 24u, n_docs);
    ftsk_wr64(img.data + 32u, (uint64_t)img.len);
    ftsk_wr64(img.data + 40u, 0u);
    if (!skip_crc)
        ftsk_wr32(img.data + 28u, ftsk_seg_crc32c(img.data, img.len));
    *out_image = img.data;
    *out_len = img.len;
    return FTSK_OK;
fail:
    free(img.data);
    return rc;
}

static int ftsk_assemble_segment(const ftsk_field_spec_t* fields, uint32_t n_fields,
    uint32_t n_docs, const uint32_t* doc_id_offs, const uint8_t* doc_id_blob, size_t doc_id_blob_len,
    const uint32_t* field_lens, const uint64_t* field_totals,
    uint8_t* const* fst_imgs, const size_t* fst_lens,
    const ftsk_buf_t* post_bufs, uint8_t** out_image, size_t* out_len)
{
    return ftsk_assemble_segment_ex(fields, n_fields, n_docs, doc_id_offs, doc_id_blob, doc_id_blob_len,
        field_lens, field_totals, fst_imgs, fst_lens, post_bufs, 0, out_image, out_len);
}

static int ftsk_merge_field_accs(const ftsk_field_acc_t* accs, uint32_t nw, uint32_t n_fields, uint32_t f,
    const uint32_t* field_lens, uint8_t** out_fst, size_t* out_fst_len, ftsk_buf_t* out_post)
{
    ftsk_buf_t g_arena = { 0 };
    ftsk_bterm_t* g_terms = NULL;
    uint32_t g_nterms = 0, g_tcap = 0;
    uint32_t* ht = NULL;
    uint32_t ht_mask = 0;
    uint32_t** l2g = NULL;
    uint32_t* order = NULL;
    uint32_t* tmp = NULL;
    uint32_t* starts = NULL;
    uint32_t* curs = NULL;
    ftsk_post_t* grouped = NULL;
    fstk_builder_t* fb = NULL;
    uint32_t w, i;
    uint64_t total_posts = 0, total_terms = 0;
    int rc = FTSK_OK;

    if (nw == 1u)
        return ftsk_build_field_data(&accs[f], field_lens, out_fst, out_fst_len, out_post);
    for (w = 0u; w < nw; w++) {
        const ftsk_field_acc_t* a = &accs[(size_t)w * n_fields + f];
        total_posts += a->n_posts;
        total_terms += a->n_terms;
    }
    if (total_posts > (1u << 28) || total_terms > (1u << 28))
        return FTSK_E_LIMIT;
    if (total_terms == 0u) {
        fb = fstk_builder_new(NULL);
        if (!fb)
            return FTSK_E_NOMEM;
        if (fstk_builder_finish(fb, out_fst, out_fst_len))
            rc = FTSK_E_NOMEM;
        fstk_builder_free(fb);
        return rc;
    }
    l2g = calloc(nw, sizeof *l2g);
    if (!l2g)
        return FTSK_E_NOMEM;
    for (w = 0u; w < nw; w++) {
        const ftsk_field_acc_t* a = &accs[(size_t)w * n_fields + f];
        if (a->n_terms) {
            l2g[w] = malloc((size_t)a->n_terms * sizeof *l2g[w]);
            if (!l2g[w]) {
                rc = FTSK_E_NOMEM;
                goto done;
            }
        }
    }
    {
        uint32_t ht_cap = ftsk_next_pow2((uint32_t)total_terms * 2u);
        ht = calloc(ht_cap, sizeof *ht);
        if (!ht) {
            rc = FTSK_E_NOMEM;
            goto done;
        }
        ht_mask = ht_cap - 1u;
    }
    g_tcap = (uint32_t)total_terms;
    g_terms = malloc((size_t)g_tcap * sizeof *g_terms);
    if (!g_terms) {
        rc = FTSK_E_NOMEM;
        goto done;
    }
    for (w = 0u; w < nw; w++) {
        const ftsk_field_acc_t* a = &accs[(size_t)w * n_fields + f];
        for (i = 0u; i < a->n_terms; i++) {
            const uint8_t* s = a->arena.data + a->terms[i].term_off;
            uint32_t tl = a->terms[i].term_len;
            uint32_t h = dyn_xxh32(s, tl, 0x517CC1B7u);
            uint32_t slot = h & ht_mask;
            uint32_t tidx;
            while (ht[slot]) {
                uint32_t idx = ht[slot] - 1u;
                if (g_terms[idx].term_len == tl && memcmp(g_arena.data + g_terms[idx].term_off, s, tl) == 0) {
                    tidx = idx;
                    goto mfound;
                }
                slot = (slot + 1u) & ht_mask;
            }
            if (g_arena.len > UINT32_MAX - tl) {
                rc = FTSK_E_LIMIT;
                goto done;
            }
            tidx = g_nterms++;
            g_terms[tidx].term_off = (uint32_t)g_arena.len;
            g_terms[tidx].term_len = tl;
            g_terms[tidx].df = 0u;
            g_terms[tidx].last_doc = UINT32_MAX;
            g_terms[tidx].last_post_idx = 0u;
            rc = ftsk_buf_append(&g_arena, s, tl);
            if (rc)
                goto done;
            ht[slot] = tidx + 1u;
        mfound:
            g_terms[tidx].df += a->terms[i].df;
            l2g[w][i] = tidx;
        }
    }
    order = malloc((size_t)g_nterms * sizeof *order);
    tmp = malloc((size_t)g_nterms * sizeof *tmp);
    starts = malloc((size_t)g_nterms * sizeof *starts);
    curs = malloc((size_t)g_nterms * sizeof *curs);
    grouped = malloc((size_t)total_posts * sizeof *grouped);
    fb = fstk_builder_new(NULL);
    if (!order || !tmp || !starts || !curs || !grouped || !fb) {
        rc = FTSK_E_NOMEM;
        goto done;
    }
    {
        uint32_t off = 0u;
        for (i = 0u; i < g_nterms; i++) {
            order[i] = i;
            starts[i] = off;
            curs[i] = off;
            off += g_terms[i].df;
        }
    }
    for (w = 0u; w < nw; w++) {
        const ftsk_field_acc_t* a = &accs[(size_t)w * n_fields + f];
        const uint32_t* map = l2g[w];
        for (i = 0u; i < a->n_posts; i++) {
            uint32_t gt = map[a->posts[i].term_idx];
            uint32_t pos = curs[gt]++;
            grouped[pos].doc = a->posts[i].doc;
            grouped[pos].tf = a->posts[i].tf;
        }
    }
    {
        ftsk_sort_ctx_t sc = { g_arena.data, g_terms };
        ftsk_sort_terms_rec(order, tmp, 0u, g_nterms, &sc);
    }
    for (i = 0u; i < g_nterms; i++) {
        uint32_t t = order[i];
        uint32_t rel_off = 0u;
        uint64_t val;
        rc = ftsk_encode_postings(out_post, grouped + starts[t], g_terms[t].df, field_lens, &rel_off);
        if (rc)
            goto done;
        val = ((uint64_t)g_terms[t].df << 32) | (uint64_t)rel_off;
        if (fstk_builder_add(fb, g_arena.data + g_terms[t].term_off, g_terms[t].term_len, val)) {
            rc = FTSK_E_NOMEM;
            goto done;
        }
    }
    if (fstk_builder_finish(fb, out_fst, out_fst_len))
        rc = FTSK_E_NOMEM;
done:
    fstk_builder_free(fb);
    free(grouped);
    free(curs);
    free(starts);
    free(tmp);
    free(order);
    free(ht);
    free(g_terms);
    free(g_arena.data);
    if (l2g) {
        for (w = 0u; w < nw; w++)
            free(l2g[w]);
        free(l2g);
    }
    return rc;
}

typedef struct {
    const ftsk_doc_input_t* docs;
    uint32_t n_docs;
    uint32_t n_fields;
    uint32_t trusted_utf8;
    uint32_t* field_lens;
    ftsk_field_acc_t* accs;
    uint64_t* w_totals;
    int* w_rc;
    uint8_t** fst_imgs;
    size_t* fst_lens;
    ftsk_buf_t* post_bufs;
    int* f_rc;
} ftsk_par_build_t;

static void ftsk_par_build_worker(void* arg, unsigned w, unsigned nw, dyn_par_t* par)
{
    ftsk_par_build_t* job = arg;
    uint32_t n_docs = job->n_docs, n_fields = job->n_fields;
    uint32_t lo = (uint32_t)(((uint64_t)w * n_docs) / nw);
    uint32_t hi = (uint32_t)(((uint64_t)(w + 1u) * n_docs) / nw);
    uint32_t f, d;
    int rc = FTSK_OK;

    for (f = 0u; f < n_fields && rc == FTSK_OK; f++) {
        ftsk_field_acc_t* acc = &job->accs[(size_t)w * n_fields + f];
        uint32_t* flens = job->field_lens + (size_t)f * n_docs;
        uint64_t total = 0u;
        for (d = lo; d < hi; d++) {
            const char* txt = job->docs[d].texts ? job->docs[d].texts[f] : NULL;
            size_t tlen = job->docs[d].text_lens ? job->docs[d].text_lens[f] : 0u;
            acc->cur_doc = d;
            acc->cur_len = 0u;
            if (tlen) {
                if (!txt || (!job->trusted_utf8 && !ftsk_valid_utf8((const uint8_t*)txt, tlen))) {
                    rc = FTSK_E_UTF8;
                    break;
                }
                rc = ftsk_tokenize(txt, tlen, ftsk_acc_tok, acc);
                if (rc)
                    break;
            }
            flens[d] = acc->cur_len;
            total += (uint64_t)acc->cur_len;
        }
        job->w_totals[(size_t)w * n_fields + f] = total;
    }
    job->w_rc[w] = rc;
    dyn_par_barrier(par);
    {
        unsigned k;
        for (k = 0u; k < nw; k++)
            if (job->w_rc[k])
                return;
    }
    for (f = w; f < n_fields; f += nw) {
        job->f_rc[f] = ftsk_merge_field_accs(job->accs, nw, n_fields, f,
            job->field_lens + (size_t)f * n_docs, &job->fst_imgs[f], &job->fst_lens[f], &job->post_bufs[f]);
    }
}

static int ftsk_seg_build_core(const ftsk_field_spec_t* fields, uint32_t n_fields,
    const ftsk_doc_input_t* docs, uint32_t n_docs, uint32_t flags, int skip_crc,
    uint8_t** out_image, size_t* out_len, uint64_t* out_totals)
{
    uint32_t* doc_id_offs = NULL;
    ftsk_buf_t doc_id_blob = { 0 };
    uint32_t* field_lens = NULL;
    uint64_t* field_totals = NULL;
    uint8_t** fst_imgs = NULL;
    size_t* fst_lens = NULL;
    ftsk_buf_t* post_bufs = NULL;
    uint32_t* id_ht = NULL;
    uint32_t id_ht_mask = 0;
    uint32_t f, d;
    int trusted_utf8 = (flags & FTSK_BUILD_TRUSTED_UTF8) != 0u;
    int trusted_ids = (flags & FTSK_BUILD_TRUSTED_UNIQUE_IDS) != 0u;
    int rc = FTSK_OK;

    if (!fields || !n_fields || n_fields > FTSK_MAX_FIELDS || !out_image || !out_len)
        return FTSK_E_ARG;
    if (n_docs > FTSK_MAX_DOCS || (n_docs && !docs))
        return FTSK_E_ARG;
    for (f = 0; f < n_fields; f++) {
        uint32_t j;
        if (!ftsk_valid_name(fields[f].name, fields[f].name_len, FTSK_MAX_FIELD_NAME, 1))
            return FTSK_E_ARG;
        if (!isfinite(fields[f].weight) || !(fields[f].weight > 0.0))
            return FTSK_E_ARG;
        for (j = 0; j < f; j++)
            if (fields[j].name_len == fields[f].name_len
                && memcmp(fields[j].name, fields[f].name, fields[f].name_len) == 0)
                return FTSK_E_DUP;
    }

    doc_id_offs = calloc((size_t)n_docs + 1u, sizeof *doc_id_offs);
    field_totals = calloc(n_fields, sizeof *field_totals);
    fst_imgs = calloc(n_fields, sizeof *fst_imgs);
    fst_lens = calloc(n_fields, sizeof *fst_lens);
    post_bufs = calloc(n_fields, sizeof *post_bufs);
    if (n_docs) {
        if (!trusted_ids) {
            uint32_t ht_cap = ftsk_next_pow2(n_docs * 2u);
            id_ht = calloc(ht_cap, sizeof *id_ht);
            id_ht_mask = ht_cap - 1u;
        }
        field_lens = calloc((size_t)n_fields * (size_t)n_docs, sizeof *field_lens);
    }
    if (!doc_id_offs || !field_totals || !fst_imgs || !fst_lens || !post_bufs
        || (n_docs && ((!trusted_ids && !id_ht) || !field_lens))) {
        rc = FTSK_E_NOMEM;
        goto done;
    }

    for (d = 0; d < n_docs; d++) {
        if (!trusted_utf8) {
            if (!ftsk_valid_name(docs[d].id, docs[d].id_len, FTSK_MAX_DOC_ID, 0)) {
                rc = FTSK_E_UTF8;
                goto done;
            }
        } else if (!docs[d].id || !docs[d].id_len || docs[d].id_len > FTSK_MAX_DOC_ID) {
            rc = FTSK_E_ARG;
            goto done;
        }
        if (docs[d].n_fields != n_fields) {
            rc = FTSK_E_ARG;
            goto done;
        }
        if (doc_id_blob.len > UINT32_MAX - docs[d].id_len) {
            rc = FTSK_E_LIMIT;
            goto done;
        }
        doc_id_offs[d] = (uint32_t)doc_id_blob.len;
        rc = ftsk_buf_append(&doc_id_blob, docs[d].id, docs[d].id_len);
        if (rc)
            goto done;
        if (!trusted_ids) {
            uint32_t slot = dyn_xxh32((const uint8_t*)docs[d].id, docs[d].id_len, 0x9E3779B9u) & id_ht_mask;
            while (id_ht[slot]) {
                uint32_t prev = id_ht[slot] - 1u;
                uint32_t plen = doc_id_offs[prev + 1u] - doc_id_offs[prev];
                if (plen == docs[d].id_len && memcmp(doc_id_blob.data + doc_id_offs[prev], docs[d].id, plen) == 0) {
                    rc = FTSK_E_DUP;
                    goto done;
                }
                slot = (slot + 1u) & id_ht_mask;
            }
            id_ht[slot] = d + 1u;
        }
        doc_id_offs[d + 1u] = (uint32_t)doc_id_blob.len;
    }

    {
        unsigned nw = n_docs >= 2048u ? dyn_par_plan(n_docs, 2048u, 8u) : 1u;
        if (nw > 1u) {
            ftsk_field_acc_t* accs = calloc((size_t)nw * n_fields, sizeof *accs);
            uint64_t* w_totals = calloc((size_t)nw * n_fields, sizeof *w_totals);
            int* w_rc = calloc(nw, sizeof *w_rc);
            int* f_rc = calloc(n_fields, sizeof *f_rc);
            if (accs && w_totals && w_rc && f_rc) {
                ftsk_par_build_t job = { docs, n_docs, n_fields, (uint32_t)trusted_utf8, field_lens, accs, w_totals, w_rc,
                    fst_imgs, fst_lens, post_bufs, f_rc };
                unsigned w;
                dyn_par_run(nw, ftsk_par_build_worker, &job);
                for (w = 0u; w < nw && rc == FTSK_OK; w++)
                    if (w_rc[w])
                        rc = w_rc[w];
                for (f = 0u; f < n_fields && rc == FTSK_OK; f++) {
                    if (f_rc[f])
                        rc = f_rc[f];
                    for (w = 0u; w < nw; w++)
                        field_totals[f] += w_totals[(size_t)w * n_fields + f];
                }
                for (w = 0u; w < nw; w++)
                    for (f = 0u; f < n_fields; f++)
                        ftsk_field_acc_free(&accs[(size_t)w * n_fields + f]);
                free(accs);
                free(w_totals);
                free(w_rc);
                free(f_rc);
                if (rc)
                    goto done;
                goto assemble;
            }
            free(accs);
            free(w_totals);
            free(w_rc);
            free(f_rc);
        }
    }

    for (f = 0; f < n_fields; f++) {
        ftsk_field_acc_t acc = { 0 };
        uint32_t* flens = field_lens ? field_lens + (size_t)f * (size_t)n_docs : NULL;
        for (d = 0; d < n_docs; d++) {
            const char* txt = docs[d].texts ? docs[d].texts[f] : NULL;
            size_t tlen = docs[d].text_lens ? docs[d].text_lens[f] : 0u;
            acc.cur_doc = d;
            acc.cur_len = 0;
            if (tlen) {
                if (!txt || (!trusted_utf8 && !ftsk_valid_utf8((const uint8_t*)txt, tlen))) {
                    ftsk_field_acc_free(&acc);
                    rc = FTSK_E_UTF8;
                    goto done;
                }
                rc = ftsk_tokenize(txt, tlen, ftsk_acc_tok, &acc);
                if (rc) {
                    ftsk_field_acc_free(&acc);
                    goto done;
                }
            }
            flens[d] = acc.cur_len;
            field_totals[f] += (uint64_t)acc.cur_len;
        }
        rc = ftsk_build_field_data(&acc, flens, &fst_imgs[f], &fst_lens[f], &post_bufs[f]);
        ftsk_field_acc_free(&acc);
        if (rc)
            goto done;
    }

assemble:
    rc = ftsk_assemble_segment_ex(fields, n_fields, n_docs, doc_id_offs, doc_id_blob.data, doc_id_blob.len,
        field_lens, field_totals, fst_imgs, fst_lens, post_bufs, skip_crc, out_image, out_len);
    if (rc == FTSK_OK && out_totals) {
        for (f = 0; f < n_fields; f++)
            out_totals[f] = field_totals[f];
    }

done:
    free(doc_id_offs);
    free(doc_id_blob.data);
    free(field_lens);
    free(field_totals);
    free(id_ht);
    if (fst_imgs) {
        for (f = 0; f < n_fields; f++)
            free(fst_imgs[f]);
        free(fst_imgs);
    }
    free(fst_lens);
    if (post_bufs) {
        for (f = 0; f < n_fields; f++)
            free(post_bufs[f].data);
        free(post_bufs);
    }
    return rc;
}

int ftsk_seg_build(const ftsk_field_spec_t* fields, uint32_t n_fields,
    const ftsk_doc_input_t* docs, uint32_t n_docs,
    uint8_t** out_image, size_t* out_len)
{
    return ftsk_seg_build_core(fields, n_fields, docs, n_docs, 0u, 0, out_image, out_len, NULL);
}

static int ftsk_index_push_seg(ftsk_index_t* idx, ftsk_seg_t* seg);

int ftsk_seg_build_index(const ftsk_field_spec_t* fields, uint32_t n_fields,
    const ftsk_doc_input_t* docs, uint32_t n_docs, uint32_t flags,
    ftsk_index_t** out_idx)
{
    uint8_t* image = NULL;
    size_t len = 0u, pos;
    uint64_t totals[FTSK_MAX_FIELDS];
    ftsk_seg_t* seg = NULL;
    ftsk_index_t* idx = NULL;
    uint32_t f;
    int rc;

    if (!fields || !n_fields || n_fields > FTSK_MAX_FIELDS || !out_idx)
        return FTSK_E_ARG;
    *out_idx = NULL;
    memset(totals, 0, sizeof totals);
    rc = ftsk_seg_build_core(fields, n_fields, docs, n_docs, flags, 1, &image, &len, totals);
    if (rc)
        return rc;
    seg = calloc(1, sizeof *seg);
    if (!seg) {
        free(image);
        return FTSK_E_NOMEM;
    }
    seg->image = image;
    seg->image_len = len;
    seg->n_fields = n_fields;
    seg->n_docs = n_docs;
    seg->live_docs = n_docs;
    seg->fields = calloc(n_fields, sizeof *seg->fields);
    if (!seg->fields) {
        ftsk_seg_free(seg);
        return FTSK_E_NOMEM;
    }
    pos = FTSK_SEG_HDR + (size_t)n_fields * FTSK_FIELD_REC;
    for (f = 0u; f < n_fields; f++) {
        const uint8_t* fp = seg->image + FTSK_SEG_HDR + (size_t)f * FTSK_FIELD_REC;
        uint32_t nlen = ftsk_rd32(fp + 4u);
        seg->fields[f].name = malloc(nlen + 1u);
        if (!seg->fields[f].name) {
            ftsk_seg_free(seg);
            return FTSK_E_NOMEM;
        }
        memcpy(seg->fields[f].name, seg->image + pos, nlen);
        seg->fields[f].name[nlen] = '\0';
        seg->fields[f].name_len = nlen;
        seg->fields[f].weight = fields[f].weight;
        seg->fields[f].total_len = totals[f];
        seg->fields[f].live_len = totals[f];
        seg->fields[f].fst_off = ftsk_rd32(fp + 24u);
        seg->fields[f].fst_len = ftsk_rd32(fp + 28u);
        seg->fields[f].post_off = ftsk_rd32(fp + 32u);
        seg->fields[f].post_len = ftsk_rd32(fp + 36u);
        pos += nlen;
    }
    seg->doc_id_off_pos = (uint32_t)pos;
    pos += ((size_t)n_docs + 1u) * 4u;
    seg->doc_id_blob_pos = (uint32_t)pos;
    seg->doc_id_blob_len = ftsk_rd32(seg->image + seg->doc_id_off_pos + (size_t)n_docs * 4u);
    pos += seg->doc_id_blob_len;
    seg->field_lens_pos = (uint32_t)pos;
    pos += (size_t)n_fields * (size_t)n_docs * 4u;
    seg->live_bits_len = (n_docs + 7u) / 8u;
    seg->live_bits_pos = (uint32_t)pos;
    if (seg->live_bits_len) {
        seg->live_bits = malloc(seg->live_bits_len);
        if (!seg->live_bits) {
            ftsk_seg_free(seg);
            return FTSK_E_NOMEM;
        }
        memcpy(seg->live_bits, seg->image + pos, seg->live_bits_len);
    }
    for (f = 0u; f < n_fields; f++) {
        int frc = fstk_open_utf8(&seg->fields[f].fst, seg->image + seg->fields[f].fst_off, seg->fields[f].fst_len);
        if (frc) {
            ftsk_seg_free(seg);
            return frc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_FORMAT;
        }
    }
    rc = ftsk_index_new(fields, n_fields, FTSK_DEFAULT_K1, FTSK_DEFAULT_B, &idx);
    if (rc) {
        ftsk_seg_free(seg);
        return rc;
    }
    rc = ftsk_index_push_seg(idx, seg);
    if (rc) {
        ftsk_seg_free(seg);
        ftsk_index_free(idx);
        return rc;
    }
    *out_idx = idx;
    return FTSK_OK;
}

void ftsk_seg_free(ftsk_seg_t* seg)
{
    uint32_t f;
    if (!seg)
        return;
    if (seg->fields) {
        for (f = 0; f < seg->n_fields; f++)
            free(seg->fields[f].name);
        free(seg->fields);
    }
    free(seg->id_ht);
    free(seg->live_bits);
    free(seg->image);
    free(seg);
}

static int ftsk_validate_field_postings(const ftsk_seg_t* seg, uint32_t f)
{
    const ftsk_seg_field_t* fld = &seg->fields[f];
    const uint8_t* pbase = seg->image + fld->post_off;
    size_t plen = fld->post_len;
    fstk_iter_t* it = NULL;
    fstk_hit_t hit;
    uint32_t docs[FTSK_BLOCK_DOCS], tfs[FTSK_BLOCK_DOCS];
    int rc;

    if (fstk_prefix(&fld->fst, (const uint8_t*)"", 0, &it))
        return FTSK_E_NOMEM;
    for (;;) {
        uint64_t df64, rel64;
        uint32_t df, rel, n_blocks, total_data, b, prev_last = 0;
        size_t hdr_bytes, payload_off;
        rc = fstk_iter_next(it, 0, &hit);
        if (rc == FSTK_DONE)
            break;
        if (rc != FSTK_HIT) {
            fstk_iter_free(it);
            return rc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_FORMAT;
        }
        df64 = hit.value >> 32;
        rel64 = hit.value & 0xFFFFFFFFull;
        if (df64 == 0 || df64 > seg->n_docs || rel64 >= plen) {
            fstk_iter_free(it);
            return FTSK_E_FORMAT;
        }
        df = (uint32_t)df64;
        rel = (uint32_t)rel64;
        if (plen - rel < 4u) {
            fstk_iter_free(it);
            return FTSK_E_FORMAT;
        }
        n_blocks = (df + FTSK_BLOCK_DOCS - 1u) / FTSK_BLOCK_DOCS;
        if ((size_t)n_blocks > (plen - rel - 4u) / FTSK_BLK_HDR) {
            fstk_iter_free(it);
            return FTSK_E_FORMAT;
        }
        total_data = ftsk_rd32(pbase + rel);
        hdr_bytes = 4u + (size_t)n_blocks * FTSK_BLK_HDR;
        payload_off = (size_t)rel + hdr_bytes;
        if (total_data > plen - payload_off) {
            fstk_iter_free(it);
            return FTSK_E_FORMAT;
        }
        for (b = 0; b < n_blocks; b++) {
            const uint8_t* hp = pbase + rel + 4u + (size_t)b * FTSK_BLK_HDR;
            uint32_t last_doc = ftsk_rd32(hp);
            uint32_t max_tf = ftsk_rd32(hp + 4u);
            uint32_t min_len = ftsk_rd32(hp + 8u);
            uint32_t data_off = ftsk_rd32(hp + 12u);
            uint32_t next_off = (b + 1u < n_blocks) ? ftsk_rd32(hp + FTSK_BLK_HDR + 12u) : total_data;
            uint32_t count = (b + 1u < n_blocks) ? FTSK_BLOCK_DOCS : (df - b * FTSK_BLOCK_DOCS);
            uint32_t base_doc = b == 0 ? 0u : prev_last + 1u;
            uint32_t actual_max_tf = 0, actual_min_len = UINT32_MAX, i;

            if (data_off > next_off || next_off > total_data) {
                fstk_iter_free(it);
                return FTSK_E_FORMAT;
            }
            if (b > 0 && prev_last == UINT32_MAX) {
                fstk_iter_free(it);
                return FTSK_E_FORMAT;
            }
            if (ftsk_seg_decode_block(pbase + payload_off + data_off, next_off - data_off, count, base_doc, docs, tfs)) {
                fstk_iter_free(it);
                return FTSK_E_FORMAT;
            }
            if (docs[count - 1u] != last_doc || last_doc >= seg->n_docs) {
                fstk_iter_free(it);
                return FTSK_E_FORMAT;
            }
            for (i = 0; i < count; i++) {
                uint32_t dl = ftsk_seg_field_len(seg, f, docs[i]);
                if (dl < tfs[i]) {
                    fstk_iter_free(it);
                    return FTSK_E_FORMAT;
                }
                if (tfs[i] > actual_max_tf)
                    actual_max_tf = tfs[i];
                if (dl < actual_min_len)
                    actual_min_len = dl;
            }
            if (actual_max_tf != max_tf || actual_min_len != min_len) {
                fstk_iter_free(it);
                return FTSK_E_FORMAT;
            }
            prev_last = last_doc;
        }
    }
    fstk_iter_free(it);
    return FTSK_OK;
}

int ftsk_seg_open(const uint8_t* image, size_t len, ftsk_seg_t** out_seg)
{
    ftsk_seg_t* seg = NULL;
    uint32_t ver, flags, n_fields, n_docs, live_docs, crc_stored;
    uint64_t total_len, reserved;
    size_t pos, name_blob_pos, name_blob_end;
    uint32_t f, d, live_count = 0;
    int rc = FTSK_E_FORMAT;

    if (!image || !out_seg)
        return FTSK_E_ARG;
    *out_seg = NULL;
    if (len < FTSK_SEG_HDR || len > FTSK_MAX_IMAGE)
        return FTSK_E_FORMAT;
    if (memcmp(image, FTSK_SEG_MAGIC, 8u) != 0)
        return FTSK_E_FORMAT;
    ver = ftsk_rd32(image + 8u);
    flags = ftsk_rd32(image + 12u);
    n_fields = ftsk_rd32(image + 16u);
    n_docs = ftsk_rd32(image + 20u);
    live_docs = ftsk_rd32(image + 24u);
    crc_stored = ftsk_rd32(image + 28u);
    total_len = ftsk_rd64(image + 32u);
    reserved = ftsk_rd64(image + 40u);

    if (ver != FTSK_VERSION || flags != 0 || reserved != 0 || total_len != (uint64_t)len)
        return FTSK_E_FORMAT;
    if (n_fields == 0 || n_fields > FTSK_MAX_FIELDS || n_docs > FTSK_MAX_DOCS || live_docs > n_docs)
        return FTSK_E_FORMAT;
    if (ftsk_seg_crc32c(image, len) != crc_stored)
        return FTSK_E_FORMAT;

    seg = calloc(1, sizeof *seg);
    if (!seg)
        return FTSK_E_NOMEM;
    seg->image = malloc(len);
    if (!seg->image) {
        rc = FTSK_E_NOMEM;
        goto fail;
    }
    memcpy(seg->image, image, len);
    seg->image_len = len;
    seg->n_fields = n_fields;
    seg->n_docs = n_docs;
    seg->live_docs = live_docs;
    seg->fields = calloc(n_fields, sizeof *seg->fields);
    if (!seg->fields) {
        rc = FTSK_E_NOMEM;
        goto fail;
    }

    pos = FTSK_SEG_HDR;
    if ((size_t)n_fields * FTSK_FIELD_REC > len - pos)
        goto fail;
    name_blob_pos = pos + (size_t)n_fields * FTSK_FIELD_REC;
    name_blob_end = name_blob_pos;

    for (f = 0; f < n_fields; f++) {
        const uint8_t* fp = seg->image + pos + (size_t)f * FTSK_FIELD_REC;
        uint32_t noff = ftsk_rd32(fp);
        uint32_t nlen = ftsk_rd32(fp + 4u);
        double weight = ftsk_u64_to_f64(ftsk_rd64(fp + 8u));
        uint64_t tlen = ftsk_rd64(fp + 16u);
        uint32_t foff = ftsk_rd32(fp + 24u);
        uint32_t flen = ftsk_rd32(fp + 28u);
        uint32_t poff = ftsk_rd32(fp + 32u);
        uint32_t plen = ftsk_rd32(fp + 36u);
        uint32_t j;

        if (!isfinite(weight) || !(weight > 0.0))
            goto fail;
        if ((size_t)noff != name_blob_end - name_blob_pos || nlen == 0 || nlen > FTSK_MAX_FIELD_NAME)
            goto fail;
        if (nlen > len - name_blob_end)
            goto fail;
        if (!ftsk_valid_name((const char*)(seg->image + name_blob_end), nlen, FTSK_MAX_FIELD_NAME, 1))
            goto fail;
        seg->fields[f].name = malloc(nlen + 1u);
        if (!seg->fields[f].name) {
            rc = FTSK_E_NOMEM;
            goto fail;
        }
        memcpy(seg->fields[f].name, seg->image + name_blob_end, nlen);
        seg->fields[f].name[nlen] = '\0';
        seg->fields[f].name_len = nlen;
        seg->fields[f].weight = weight;
        seg->fields[f].total_len = tlen;
        seg->fields[f].fst_off = foff;
        seg->fields[f].fst_len = flen;
        seg->fields[f].post_off = poff;
        seg->fields[f].post_len = plen;
        for (j = 0; j < f; j++)
            if (seg->fields[j].name_len == nlen && memcmp(seg->fields[j].name, seg->fields[f].name, nlen) == 0)
                goto fail;
        name_blob_end += nlen;
    }

    pos = name_blob_end;
    if (((size_t)n_docs + 1u) * 4u > len - pos)
        goto fail;
    seg->doc_id_off_pos = (uint32_t)pos;
    pos += ((size_t)n_docs + 1u) * 4u;
    if (ftsk_rd32(seg->image + seg->doc_id_off_pos) != 0u)
        goto fail;
    {
        uint32_t prev_off = 0;
        for (d = 1u; d <= n_docs; d++) {
            uint32_t cur = ftsk_rd32(seg->image + seg->doc_id_off_pos + (size_t)d * 4u);
            if (cur <= prev_off || cur - prev_off > FTSK_MAX_DOC_ID)
                goto fail;
            prev_off = cur;
        }
        if (prev_off > len - pos)
            goto fail;
        seg->doc_id_blob_pos = (uint32_t)pos;
        seg->doc_id_blob_len = prev_off;
        pos += prev_off;
    }
    for (d = 0; d < n_docs; d++) {
        size_t idl = 0;
        const char* id = ftsk_seg_doc_id(seg, d, &idl);
        if (!ftsk_valid_name(id, idl, FTSK_MAX_DOC_ID, 0))
            goto fail;
    }
    rc = ftsk_ht_build_ids(seg);
    if (rc) {
        if (rc == FTSK_E_DUP)
            rc = FTSK_E_FORMAT;
        goto fail;
    }
    rc = FTSK_E_FORMAT;

    if ((size_t)n_fields * (size_t)n_docs * 4u > len - pos)
        goto fail;
    seg->field_lens_pos = (uint32_t)pos;
    pos += (size_t)n_fields * (size_t)n_docs * 4u;

    seg->live_bits_len = (n_docs + 7u) / 8u;
    if (seg->live_bits_len > len - pos)
        goto fail;
    seg->live_bits_pos = (uint32_t)pos;
    if (seg->live_bits_len) {
        seg->live_bits = malloc(seg->live_bits_len);
        if (!seg->live_bits) {
            rc = FTSK_E_NOMEM;
            goto fail;
        }
        memcpy(seg->live_bits, seg->image + pos, seg->live_bits_len);
        if (n_docs & 7u) {
            uint8_t mask = (uint8_t)~((1u << (n_docs & 7u)) - 1u);
            if (seg->live_bits[seg->live_bits_len - 1u] & mask)
                goto fail;
        }
    }
    pos += seg->live_bits_len;

    for (d = 0; d < n_docs; d++)
        if (ftsk_seg_is_live(seg, d))
            live_count++;
    if (live_count != live_docs)
        goto fail;

    for (f = 0; f < n_fields; f++) {
        uint64_t sum_all = 0, sum_live = 0;
        for (d = 0; d < n_docs; d++) {
            uint32_t dl = ftsk_seg_field_len(seg, f, d);
            sum_all += (uint64_t)dl;
            if (ftsk_seg_is_live(seg, d))
                sum_live += (uint64_t)dl;
        }
        if (sum_all != seg->fields[f].total_len)
            goto fail;
        seg->fields[f].live_len = sum_live;
    }

    for (f = 0; f < n_fields; f++) {
        int frc;
        if (seg->fields[f].fst_off != pos || seg->fields[f].fst_len > len - pos)
            goto fail;
        frc = fstk_open_utf8(&seg->fields[f].fst, seg->image + pos, seg->fields[f].fst_len);
        if (frc) {
            rc = frc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_FORMAT;
            goto fail;
        }
        pos += seg->fields[f].fst_len;
        if (seg->fields[f].post_off != pos || seg->fields[f].post_len > len - pos)
            goto fail;
        pos += seg->fields[f].post_len;
        rc = ftsk_validate_field_postings(seg, f);
        if (rc)
            goto fail;
        rc = FTSK_E_FORMAT;
    }
    if (pos != len)
        goto fail;

    *out_seg = seg;
    return FTSK_OK;
fail:
    ftsk_seg_free(seg);
    return rc;
}

uint32_t ftsk_seg_doc_count(const ftsk_seg_t* seg)
{
    return seg ? seg->n_docs : 0u;
}

uint32_t ftsk_seg_live_count(const ftsk_seg_t* seg)
{
    return seg ? seg->live_docs : 0u;
}

size_t ftsk_seg_image_len(const ftsk_seg_t* seg)
{
    return seg ? seg->image_len : 0u;
}

int ftsk_seg_merge_build(ftsk_seg_t* const* segs, uint32_t n_segs,
    const ftsk_schema_field_t* fields, uint32_t n_fields,
    uint8_t** out_image, size_t* out_len)
{
    uint32_t total_live = 0, s, f, d;
    uint32_t** doc_maps = NULL;
    uint32_t* doc_id_offs = NULL;
    ftsk_buf_t doc_id_blob = { 0 };
    uint32_t* field_lens = NULL;
    uint64_t* field_totals = NULL;
    uint8_t** fst_imgs = NULL;
    size_t* fst_lens = NULL;
    ftsk_buf_t* post_bufs = NULL;
    ftsk_field_spec_t specs[FTSK_MAX_FIELDS];
    int rc = FTSK_OK;

    for (s = 0; s < n_segs; s++) {
        if (segs[s]->live_docs > FTSK_MAX_DOCS - total_live)
            return FTSK_E_LIMIT;
        total_live += segs[s]->live_docs;
    }
    for (f = 0; f < n_fields; f++) {
        specs[f].name = fields[f].name;
        specs[f].name_len = fields[f].name_len;
        specs[f].weight = fields[f].weight;
    }

    doc_maps = calloc(n_segs ? n_segs : 1u, sizeof *doc_maps);
    doc_id_offs = calloc((size_t)total_live + 1u, sizeof *doc_id_offs);
    field_totals = calloc(n_fields, sizeof *field_totals);
    fst_imgs = calloc(n_fields, sizeof *fst_imgs);
    fst_lens = calloc(n_fields, sizeof *fst_lens);
    post_bufs = calloc(n_fields, sizeof *post_bufs);
    {
        size_t fl_cnt = 1u;
        if (total_live) {
            if ((size_t)n_fields > SIZE_MAX / (size_t)total_live / sizeof *field_lens) {
                rc = FTSK_E_LIMIT;
                goto done;
            }
            fl_cnt = (size_t)n_fields * (size_t)total_live;
        }
        field_lens = calloc(fl_cnt, sizeof *field_lens);
    }
    if (!doc_maps || !doc_id_offs || !field_totals || !fst_imgs || !fst_lens || !post_bufs || !field_lens) {
        rc = FTSK_E_NOMEM;
        goto done;
    }

    {
        uint32_t nd = 0;
        for (s = 0; s < n_segs; s++) {
            if (segs[s]->n_docs) {
                doc_maps[s] = malloc((size_t)segs[s]->n_docs * sizeof *doc_maps[s]);
                if (!doc_maps[s]) {
                    rc = FTSK_E_NOMEM;
                    goto done;
                }
            }
            for (d = 0; d < segs[s]->n_docs; d++) {
                if (!ftsk_seg_is_live(segs[s], d)) {
                    doc_maps[s][d] = UINT32_MAX;
                    continue;
                }
                {
                    size_t idl = 0;
                    const char* id = ftsk_seg_doc_id(segs[s], d, &idl);
                    if (doc_id_blob.len > UINT32_MAX - idl) {
                        rc = FTSK_E_LIMIT;
                        goto done;
                    }
                    doc_id_offs[nd] = (uint32_t)doc_id_blob.len;
                    rc = ftsk_buf_append(&doc_id_blob, id, idl);
                    if (rc)
                        goto done;
                    if (!field_lens || nd >= total_live) {
                        rc = FTSK_E_FORMAT;
                        goto done;
                    }
                    for (f = 0; f < n_fields; f++) {
                        uint32_t dl = ftsk_seg_field_len(segs[s], f, d);
                        field_lens[(size_t)f * (size_t)total_live + nd] = dl;
                        field_totals[f] += (uint64_t)dl;
                    }
                    doc_maps[s][d] = nd++;
                    doc_id_offs[nd] = (uint32_t)doc_id_blob.len;
                }
            }
        }
    }

    for (f = 0; f < n_fields; f++) {
        fstk_iter_t** iters = calloc(n_segs ? n_segs : 1u, sizeof *iters);
        fstk_hit_t* hits = calloc(n_segs ? n_segs : 1u, sizeof *hits);
        int* active = calloc(n_segs ? n_segs : 1u, sizeof *active);
        ftsk_post_t* merged = NULL;
        uint32_t merged_cap = 0;
        fstk_builder_t* fb = fstk_builder_new(NULL);
        uint32_t docs[FTSK_BLOCK_DOCS], tfs[FTSK_BLOCK_DOCS];

        if (!iters || !hits || !active || !fb) {
            rc = FTSK_E_NOMEM;
            goto field_done;
        }
        for (s = 0; s < n_segs; s++) {
            if (!segs[s]->live_docs)
                continue;
            if (fstk_prefix(&segs[s]->fields[f].fst, (const uint8_t*)"", 0, &iters[s])) {
                rc = FTSK_E_NOMEM;
                goto field_done;
            }
            {
                int irc = fstk_iter_next(iters[s], 0, &hits[s]);
                if (irc == FSTK_HIT)
                    active[s] = 1;
                else if (irc < 0) {
                    rc = irc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_FORMAT;
                    goto field_done;
                }
            }
        }
        for (;;) {
            uint32_t best = UINT32_MAX;
            uint32_t merged_n = 0;
            uint8_t term_copy[FTSK_MAX_TOK];
            size_t term_len = 0;

            for (s = 0; s < n_segs; s++) {
                if (!active[s])
                    continue;
                if (best == UINT32_MAX) {
                    best = s;
                } else {
                    size_t ml = hits[s].len < hits[best].len ? hits[s].len : hits[best].len;
                    int c = ml ? memcmp(hits[s].term, hits[best].term, ml) : 0;
                    if (c == 0)
                        c = (hits[s].len > hits[best].len) - (hits[s].len < hits[best].len);
                    if (c < 0)
                        best = s;
                }
            }
            if (best == UINT32_MAX)
                break;
            term_len = hits[best].len;
            if (term_len > sizeof term_copy) {
                rc = FTSK_E_FORMAT;
                goto field_done;
            }
            if (term_len)
                memcpy(term_copy, hits[best].term, term_len);

            for (s = 0; s < n_segs; s++) {
                if (!active[s])
                    continue;
                if (hits[s].len != term_len || (term_len && memcmp(hits[s].term, term_copy, term_len) != 0))
                    continue;
                {
                    uint32_t df = (uint32_t)(hits[s].value >> 32);
                    uint32_t rel = (uint32_t)(hits[s].value & 0xFFFFFFFFull);
                    const uint8_t* pbase = segs[s]->image + segs[s]->fields[f].post_off;
                    uint32_t n_blocks = (df + FTSK_BLOCK_DOCS - 1u) / FTSK_BLOCK_DOCS;
                    uint32_t total_data = ftsk_rd32(pbase + rel);
                    size_t payload_off = (size_t)rel + 4u + (size_t)n_blocks * FTSK_BLK_HDR;
                    uint32_t b, prev_last = 0;

                    for (b = 0; b < n_blocks; b++) {
                        const uint8_t* hp = pbase + rel + 4u + (size_t)b * FTSK_BLK_HDR;
                        uint32_t last_doc = ftsk_rd32(hp);
                        uint32_t data_off = ftsk_rd32(hp + 12u);
                        uint32_t next_off = (b + 1u < n_blocks) ? ftsk_rd32(hp + FTSK_BLK_HDR + 12u) : total_data;
                        uint32_t count = (b + 1u < n_blocks) ? FTSK_BLOCK_DOCS : (df - b * FTSK_BLOCK_DOCS);
                        uint32_t base_doc = b == 0 ? 0u : prev_last + 1u;
                        uint32_t i;

                        rc = ftsk_seg_decode_block(pbase + payload_off + data_off, next_off - data_off, count, base_doc, docs, tfs);
                        if (rc)
                            goto field_done;
                        for (i = 0; i < count; i++) {
                            uint32_t mapped = doc_maps[s][docs[i]];
                            if (mapped == UINT32_MAX)
                                continue;
                            if (merged_n == merged_cap) {
                                uint32_t ncap = merged_cap ? merged_cap * 2u : 64u;
                                ftsk_post_t* np = realloc(merged, (size_t)ncap * sizeof *np);
                                if (!np) {
                                    rc = FTSK_E_NOMEM;
                                    goto field_done;
                                }
                                merged = np;
                                merged_cap = ncap;
                            }
                            merged[merged_n].doc = mapped;
                            merged[merged_n].tf = tfs[i];
                            merged_n++;
                        }
                        prev_last = last_doc;
                    }
                }
                {
                    int irc = fstk_iter_next(iters[s], 0, &hits[s]);
                    if (irc == FSTK_HIT)
                        active[s] = 1;
                    else if (irc == FSTK_DONE)
                        active[s] = 0;
                    else {
                        rc = irc == FSTK_E_NOMEM ? FTSK_E_NOMEM : FTSK_E_FORMAT;
                        goto field_done;
                    }
                }
            }
            if (merged_n > 0) {
                uint32_t rel_off = 0;
                uint64_t val;
                rc = ftsk_encode_postings(&post_bufs[f], merged, merged_n,
                    field_lens + (size_t)f * (size_t)total_live, &rel_off);
                if (rc)
                    goto field_done;
                val = ((uint64_t)merged_n << 32) | (uint64_t)rel_off;
                if (fstk_builder_add(fb, term_copy, term_len, val)) {
                    rc = FTSK_E_NOMEM;
                    goto field_done;
                }
            }
        }
        if (fstk_builder_finish(fb, &fst_imgs[f], &fst_lens[f]))
            rc = FTSK_E_NOMEM;
    field_done:
        if (iters) {
            for (s = 0; s < n_segs; s++)
                fstk_iter_free(iters[s]);
            free(iters);
        }
        free(hits);
        free(active);
        free(merged);
        fstk_builder_free(fb);
        if (rc)
            goto done;
    }

    rc = ftsk_assemble_segment(specs, n_fields, total_live, doc_id_offs, doc_id_blob.data, doc_id_blob.len,
        field_lens, field_totals, fst_imgs, fst_lens, post_bufs, out_image, out_len);

done:
    if (doc_maps) {
        for (s = 0; s < n_segs; s++)
            free(doc_maps[s]);
        free(doc_maps);
    }
    free(doc_id_offs);
    free(doc_id_blob.data);
    free(field_lens);
    free(field_totals);
    if (fst_imgs) {
        for (f = 0; f < n_fields; f++)
            free(fst_imgs[f]);
        free(fst_imgs);
    }
    free(fst_lens);
    if (post_bufs) {
        for (f = 0; f < n_fields; f++)
            free(post_bufs[f].data);
        free(post_bufs);
    }
    return rc;
}

static void ftsk_pending_doc_free(ftsk_pending_doc_t* pd, uint32_t n_fields)
{
    uint32_t f;
    free(pd->id);
    if (pd->texts) {
        for (f = 0; f < n_fields; f++)
            free(pd->texts[f]);
        free(pd->texts);
    }
    free(pd->text_lens);
    memset(pd, 0, sizeof *pd);
}

void ftsk_index_free(ftsk_index_t* idx)
{
    uint32_t i;
    if (!idx)
        return;
    for (i = 0; i < idx->n_pending; i++)
        ftsk_pending_doc_free(&idx->pending[i], idx->n_fields);
    free(idx->pending);
    for (i = 0; i < idx->n_segs; i++)
        ftsk_seg_free(idx->segs[i]);
    free(idx->segs);
    if (idx->fields) {
        for (i = 0; i < idx->n_fields; i++)
            free(idx->fields[i].name);
        free(idx->fields);
    }
    free(idx);
}

int ftsk_index_new(const ftsk_field_spec_t* fields, uint32_t n_fields, double k1, double b, ftsk_index_t** out_idx)
{
    ftsk_index_t* idx;
    uint32_t f, j;

    if (!fields || !n_fields || n_fields > FTSK_MAX_FIELDS || !out_idx)
        return FTSK_E_ARG;
    *out_idx = NULL;
    if (!isfinite(k1) || k1 < 0.0 || k1 > 100.0 || !isfinite(b) || b < 0.0 || b > 1.0)
        return FTSK_E_ARG;
    for (f = 0; f < n_fields; f++) {
        if (!ftsk_valid_name(fields[f].name, fields[f].name_len, FTSK_MAX_FIELD_NAME, 1))
            return FTSK_E_ARG;
        if (!isfinite(fields[f].weight) || !(fields[f].weight > 0.0))
            return FTSK_E_ARG;
        for (j = 0; j < f; j++)
            if (fields[j].name_len == fields[f].name_len
                && memcmp(fields[j].name, fields[f].name, fields[f].name_len) == 0)
                return FTSK_E_DUP;
    }

    idx = calloc(1, sizeof *idx);
    if (!idx)
        return FTSK_E_NOMEM;
    idx->fields = calloc(n_fields, sizeof *idx->fields);
    if (!idx->fields) {
        free(idx);
        return FTSK_E_NOMEM;
    }
    idx->n_fields = n_fields;
    idx->k1 = k1;
    idx->b = b;
    for (f = 0; f < n_fields; f++) {
        idx->fields[f].name = malloc(fields[f].name_len + 1u);
        if (!idx->fields[f].name) {
            ftsk_index_free(idx);
            return FTSK_E_NOMEM;
        }
        memcpy(idx->fields[f].name, fields[f].name, fields[f].name_len);
        idx->fields[f].name[fields[f].name_len] = '\0';
        idx->fields[f].name_len = fields[f].name_len;
        idx->fields[f].weight = fields[f].weight;
    }
    *out_idx = idx;
    return FTSK_OK;
}

static int ftsk_index_push_seg(ftsk_index_t* idx, ftsk_seg_t* seg)
{
    if (idx->n_segs >= FTSK_MAX_SEGMENTS)
        return FTSK_E_LIMIT;
    if (idx->n_segs == idx->seg_cap) {
        uint32_t ncap = idx->seg_cap ? idx->seg_cap * 2u : 4u;
        ftsk_seg_t** ns = realloc(idx->segs, (size_t)ncap * sizeof *ns);
        if (!ns)
            return FTSK_E_NOMEM;
        idx->segs = ns;
        idx->seg_cap = ncap;
    }
    idx->segs[idx->n_segs++] = seg;
    return FTSK_OK;
}

int ftsk_index_open(const uint8_t* image, size_t len, ftsk_index_t** out_idx)
{
    ftsk_index_t* idx = NULL;
    ftsk_seg_t* seg0 = NULL;
    ftsk_field_spec_t specs[FTSK_MAX_FIELDS];
    uint32_t f, s;
    int rc;

    if (!image || !out_idx)
        return FTSK_E_ARG;
    *out_idx = NULL;
    if (len < FTSK_IDX_HDR || len > FTSK_MAX_IMAGE)
        return FTSK_E_FORMAT;

    if (memcmp(image, FTSK_SEG_MAGIC, 8u) == 0) {
        rc = ftsk_seg_open(image, len, &seg0);
        if (rc)
            return rc;
        for (f = 0; f < seg0->n_fields; f++) {
            specs[f].name = seg0->fields[f].name;
            specs[f].name_len = seg0->fields[f].name_len;
            specs[f].weight = seg0->fields[f].weight;
        }
        rc = ftsk_index_new(specs, seg0->n_fields, FTSK_DEFAULT_K1, FTSK_DEFAULT_B, &idx);
        if (rc) {
            ftsk_seg_free(seg0);
            return rc;
        }
        rc = ftsk_index_push_seg(idx, seg0);
        if (rc) {
            ftsk_seg_free(seg0);
            ftsk_index_free(idx);
            return rc;
        }
        *out_idx = idx;
        return FTSK_OK;
    }

    if (memcmp(image, FTSK_IDX_MAGIC, 8u) != 0)
        return FTSK_E_FORMAT;
    {
        uint32_t ver = ftsk_rd32(image + 8u);
        uint32_t n_segs = ftsk_rd32(image + 12u);
        double k1 = ftsk_u64_to_f64(ftsk_rd64(image + 16u));
        double b = ftsk_u64_to_f64(ftsk_rd64(image + 24u));
        size_t pos = FTSK_IDX_HDR;

        if (ver != FTSK_VERSION || n_segs == 0 || n_segs > FTSK_MAX_SEGMENTS)
            return FTSK_E_FORMAT;
        if (!isfinite(k1) || k1 < 0.0 || k1 > 100.0 || !isfinite(b) || b < 0.0 || b > 1.0)
            return FTSK_E_FORMAT;

        for (s = 0; s < n_segs; s++) {
            uint32_t slen;
            ftsk_seg_t* seg = NULL;
            if (len - pos < 4u) {
                ftsk_index_free(idx);
                return FTSK_E_FORMAT;
            }
            slen = ftsk_rd32(image + pos);
            pos += 4u;
            if (slen > len - pos) {
                ftsk_index_free(idx);
                return FTSK_E_FORMAT;
            }
            rc = ftsk_seg_open(image + pos, slen, &seg);
            if (rc) {
                ftsk_index_free(idx);
                return rc;
            }
            pos += slen;
            if (s == 0) {
                for (f = 0; f < seg->n_fields; f++) {
                    specs[f].name = seg->fields[f].name;
                    specs[f].name_len = seg->fields[f].name_len;
                    specs[f].weight = seg->fields[f].weight;
                }
                rc = ftsk_index_new(specs, seg->n_fields, k1, b, &idx);
                if (rc) {
                    ftsk_seg_free(seg);
                    return rc;
                }
            } else {
                if (seg->n_fields != idx->n_fields) {
                    ftsk_seg_free(seg);
                    ftsk_index_free(idx);
                    return FTSK_E_FORMAT;
                }
                for (f = 0; f < idx->n_fields; f++) {
                    if (seg->fields[f].name_len != idx->fields[f].name_len
                        || memcmp(seg->fields[f].name, idx->fields[f].name, idx->fields[f].name_len) != 0
                        || ftsk_f64_to_u64(seg->fields[f].weight) != ftsk_f64_to_u64(idx->fields[f].weight)) {
                        ftsk_seg_free(seg);
                        ftsk_index_free(idx);
                        return FTSK_E_FORMAT;
                    }
                }
            }
            rc = ftsk_index_push_seg(idx, seg);
            if (rc) {
                ftsk_seg_free(seg);
                ftsk_index_free(idx);
                return rc;
            }
        }
        if (pos != len) {
            ftsk_index_free(idx);
            return FTSK_E_FORMAT;
        }
        {
            uint32_t total_docs = 0;
            for (s = 0; s < idx->n_segs; s++) {
                if (idx->segs[s]->live_docs > FTSK_MAX_DOCS - total_docs) {
                    ftsk_index_free(idx);
                    return FTSK_E_FORMAT;
                }
                total_docs += idx->segs[s]->live_docs;
            }
        }
        *out_idx = idx;
        return FTSK_OK;
    }
}

int ftsk_index_add(ftsk_index_t* idx, const ftsk_doc_input_t* doc)
{
    ftsk_pending_doc_t pd = { 0 };
    uint32_t f, i;

    if (!idx || !doc || doc->n_fields != idx->n_fields)
        return FTSK_E_ARG;
    if (!ftsk_valid_name(doc->id, doc->id_len, FTSK_MAX_DOC_ID, 0))
        return FTSK_E_UTF8;
    for (f = 0; f < idx->n_fields; f++) {
        size_t tlen = doc->text_lens ? doc->text_lens[f] : 0u;
        const char* txt = doc->texts ? doc->texts[f] : NULL;
        if (tlen && (!txt || !ftsk_valid_utf8((const uint8_t*)txt, tlen)))
            return FTSK_E_UTF8;
    }

    pd.id = malloc(doc->id_len + 1u);
    pd.texts = calloc(idx->n_fields, sizeof *pd.texts);
    pd.text_lens = calloc(idx->n_fields, sizeof *pd.text_lens);
    if (!pd.id || !pd.texts || !pd.text_lens) {
        ftsk_pending_doc_free(&pd, idx->n_fields);
        return FTSK_E_NOMEM;
    }
    memcpy(pd.id, doc->id, doc->id_len);
    pd.id[doc->id_len] = '\0';
    pd.id_len = doc->id_len;
    for (f = 0; f < idx->n_fields; f++) {
        size_t tlen = doc->text_lens ? doc->text_lens[f] : 0u;
        const char* txt = doc->texts ? doc->texts[f] : NULL;
        if (tlen) {
            pd.texts[f] = malloc(tlen);
            if (!pd.texts[f]) {
                ftsk_pending_doc_free(&pd, idx->n_fields);
                return FTSK_E_NOMEM;
            }
            memcpy(pd.texts[f], txt, tlen);
            pd.text_lens[f] = tlen;
        }
    }

    for (i = 0; i < idx->n_pending; i++) {
        if (idx->pending[i].id_len == doc->id_len
            && memcmp(idx->pending[i].id, doc->id, doc->id_len) == 0) {
            ftsk_pending_doc_free(&idx->pending[i], idx->n_fields);
            idx->pending[i] = pd;
            return FTSK_OK;
        }
    }
    if (idx->n_pending >= FTSK_MAX_DOCS) {
        ftsk_pending_doc_free(&pd, idx->n_fields);
        return FTSK_E_LIMIT;
    }
    if (idx->n_pending == idx->pending_cap) {
        uint32_t ncap = idx->pending_cap ? idx->pending_cap * 2u : 16u;
        ftsk_pending_doc_t* np = realloc(idx->pending, (size_t)ncap * sizeof *np);
        if (!np) {
            ftsk_pending_doc_free(&pd, idx->n_fields);
            return FTSK_E_NOMEM;
        }
        idx->pending = np;
        idx->pending_cap = ncap;
    }
    idx->pending[idx->n_pending++] = pd;
    return FTSK_OK;
}

int ftsk_index_remove(ftsk_index_t* idx, const char* id, size_t id_len)
{
    uint32_t i, s;
    if (!idx || !ftsk_valid_name(id, id_len, FTSK_MAX_DOC_ID, 0))
        return FTSK_E_UTF8;
    for (i = 0; i < idx->n_pending; i++) {
        if (idx->pending[i].id_len == id_len && memcmp(idx->pending[i].id, id, id_len) == 0) {
            ftsk_pending_doc_free(&idx->pending[i], idx->n_fields);
            if (i + 1u < idx->n_pending)
                idx->pending[i] = idx->pending[idx->n_pending - 1u];
            idx->n_pending--;
            break;
        }
    }
    for (s = 0; s < idx->n_segs; s++) {
        uint32_t doc_id = 0;
        if (ftsk_seg_find_doc(idx->segs[s], id, id_len, &doc_id))
            ftsk_seg_delete_doc(idx->segs[s], doc_id);
    }
    return FTSK_OK;
}

int ftsk_index_commit(ftsk_index_t* idx)
{
    ftsk_field_spec_t specs[FTSK_MAX_FIELDS];
    ftsk_doc_input_t* inputs = NULL;
    uint8_t* image = NULL;
    size_t image_len = 0;
    ftsk_seg_t* seg = NULL;
    uint32_t f, i, s;
    int rc;

    if (!idx)
        return FTSK_E_ARG;
    if (!idx->n_pending)
        return FTSK_OK;
    if (idx->n_segs >= FTSK_MAX_SEGMENTS)
        return FTSK_E_LIMIT;

    for (f = 0; f < idx->n_fields; f++) {
        specs[f].name = idx->fields[f].name;
        specs[f].name_len = idx->fields[f].name_len;
        specs[f].weight = idx->fields[f].weight;
    }
    inputs = calloc(idx->n_pending, sizeof *inputs);
    if (!inputs)
        return FTSK_E_NOMEM;
    for (i = 0; i < idx->n_pending; i++) {
        inputs[i].id = idx->pending[i].id;
        inputs[i].id_len = idx->pending[i].id_len;
        inputs[i].texts = (const char* const*)idx->pending[i].texts;
        inputs[i].text_lens = idx->pending[i].text_lens;
        inputs[i].n_fields = idx->n_fields;
    }
    rc = ftsk_seg_build(specs, idx->n_fields, inputs, idx->n_pending, &image, &image_len);
    free(inputs);
    if (rc)
        return rc;
    rc = ftsk_seg_open(image, image_len, &seg);
    free(image);
    if (rc)
        return rc;
    rc = ftsk_index_push_seg(idx, seg);
    if (rc) {
        ftsk_seg_free(seg);
        return rc;
    }
    for (i = 0; i < idx->n_pending; i++) {
        for (s = 0; s + 1u < idx->n_segs; s++) {
            uint32_t old_doc = 0;
            if (ftsk_seg_find_doc(idx->segs[s], idx->pending[i].id, idx->pending[i].id_len, &old_doc))
                ftsk_seg_delete_doc(idx->segs[s], old_doc);
        }
        ftsk_pending_doc_free(&idx->pending[i], idx->n_fields);
    }
    idx->n_pending = 0;
    return FTSK_OK;
}

int ftsk_index_merge(ftsk_index_t* idx)
{
    uint8_t* image = NULL;
    size_t image_len = 0;
    ftsk_seg_t* merged = NULL;
    uint32_t s;
    int rc;

    if (!idx)
        return FTSK_E_ARG;
    if (idx->n_segs == 0)
        return FTSK_OK;
    if (idx->n_segs == 1u && idx->segs[0]->live_docs == idx->segs[0]->n_docs)
        return FTSK_OK;

    rc = ftsk_seg_merge_build(idx->segs, idx->n_segs, idx->fields, idx->n_fields, &image, &image_len);
    if (rc)
        return rc;
    rc = ftsk_seg_open(image, image_len, &merged);
    free(image);
    if (rc)
        return rc;

    for (s = 0; s < idx->n_segs; s++)
        ftsk_seg_free(idx->segs[s]);
    idx->segs[0] = merged;
    idx->n_segs = 1u;
    return FTSK_OK;
}

int ftsk_index_serialize(const ftsk_index_t* idx, uint8_t** out_image, size_t* out_len)
{
    ftsk_buf_t out = { 0 };
    uint32_t s, n_segs;
    uint8_t* empty_seg = NULL;
    size_t empty_len = 0;
    int rc = FTSK_OK;

    if (!idx || !out_image || !out_len)
        return FTSK_E_ARG;
    n_segs = idx->n_segs ? idx->n_segs : 1u;
    rc = ftsk_buf_reserve(&out, FTSK_IDX_HDR);
    if (rc)
        goto fail;
    out.len = FTSK_IDX_HDR;
    memcpy(out.data, FTSK_IDX_MAGIC, 8u);
    ftsk_wr32(out.data + 8u, FTSK_VERSION);
    ftsk_wr32(out.data + 12u, n_segs);
    ftsk_wr64(out.data + 16u, ftsk_f64_to_u64(idx->k1));
    ftsk_wr64(out.data + 24u, ftsk_f64_to_u64(idx->b));

    if (idx->n_segs == 0) {
        ftsk_field_spec_t specs[FTSK_MAX_FIELDS];
        uint32_t f;
        for (f = 0; f < idx->n_fields; f++) {
            specs[f].name = idx->fields[f].name;
            specs[f].name_len = idx->fields[f].name_len;
            specs[f].weight = idx->fields[f].weight;
        }
        rc = ftsk_seg_build(specs, idx->n_fields, NULL, 0, &empty_seg, &empty_len);
        if (rc)
            goto fail;
        rc = ftsk_buf_u32(&out, (uint32_t)empty_len);
        if (!rc)
            rc = ftsk_buf_append(&out, empty_seg, empty_len);
        free(empty_seg);
        empty_seg = NULL;
        if (rc)
            goto fail;
    } else {
        for (s = 0; s < idx->n_segs; s++) {
            const ftsk_seg_t* seg = idx->segs[s];
            size_t seg_pos;
            if (seg->image_len > UINT32_MAX) {
                rc = FTSK_E_LIMIT;
                goto fail;
            }
            rc = ftsk_buf_u32(&out, (uint32_t)seg->image_len);
            if (rc)
                goto fail;
            seg_pos = out.len;
            rc = ftsk_buf_append(&out, seg->image, seg->image_len);
            if (rc)
                goto fail;
            ftsk_wr32(out.data + seg_pos + 24u, seg->live_docs);
            if (seg->live_bits_len)
                memcpy(out.data + seg_pos + seg->live_bits_pos, seg->live_bits, seg->live_bits_len);
            ftsk_wr32(out.data + seg_pos + 28u, ftsk_seg_crc32c(out.data + seg_pos, seg->image_len));
        }
    }
    if (out.len > FTSK_MAX_IMAGE) {
        rc = FTSK_E_LIMIT;
        goto fail;
    }
    *out_image = out.data;
    *out_len = out.len;
    return FTSK_OK;
fail:
    free(empty_seg);
    free(out.data);
    return rc;
}

uint32_t ftsk_index_doc_count(const ftsk_index_t* idx)
{
    uint32_t s, total = 0;
    if (!idx)
        return 0u;
    for (s = 0; s < idx->n_segs; s++)
        total += idx->segs[s]->live_docs;
    return total;
}

uint32_t ftsk_index_segment_count(const ftsk_index_t* idx)
{
    return idx ? idx->n_segs : 0u;
}

uint32_t ftsk_index_pending_count(const ftsk_index_t* idx)
{
    return idx ? idx->n_pending : 0u;
}

uint32_t ftsk_index_field_count(const ftsk_index_t* idx)
{
    return idx ? idx->n_fields : 0u;
}

const char* ftsk_index_field_name(const ftsk_index_t* idx, uint32_t field_idx, size_t* out_len)
{
    if (!idx || field_idx >= idx->n_fields)
        return NULL;
    if (out_len)
        *out_len = idx->fields[field_idx].name_len;
    return idx->fields[field_idx].name;
}

double ftsk_index_field_weight(const ftsk_index_t* idx, uint32_t field_idx)
{
    if (!idx || field_idx >= idx->n_fields)
        return 0.0;
    return idx->fields[field_idx].weight;
}

double ftsk_index_k1(const ftsk_index_t* idx)
{
    return idx ? idx->k1 : 0.0;
}

double ftsk_index_b(const ftsk_index_t* idx)
{
    return idx ? idx->b : 0.0;
}

size_t ftsk_index_memory_bytes(const ftsk_index_t* idx)
{
    size_t total = 0;
    uint32_t s, i, f;
    if (!idx)
        return 0;
    for (s = 0; s < idx->n_segs; s++)
        total += idx->segs[s]->image_len + idx->segs[s]->live_bits_len;
    for (i = 0; i < idx->n_pending; i++) {
        total += idx->pending[i].id_len;
        for (f = 0; f < idx->n_fields; f++)
            total += idx->pending[i].text_lens[f];
    }
    return total;
}
