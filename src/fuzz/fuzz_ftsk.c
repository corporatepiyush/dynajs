#include "core/dyn-ftsk.h"
#include "core/dyn-hash.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

#define MUST(c)                                                       \
    do {                                                              \
        if (!(c)) {                                                   \
            fprintf(stderr, "fuzz_ftsk oracle: line %d\n", __LINE__); \
            abort();                                                  \
        }                                                             \
    } while (0)

static void wr32(uint8_t* p, uint32_t v)
{
    p[0] = (uint8_t)(v & 0xFFu);
    p[1] = (uint8_t)((v >> 8) & 0xFFu);
    p[2] = (uint8_t)((v >> 16) & 0xFFu);
    p[3] = (uint8_t)((v >> 24) & 0xFFu);
}

static uint32_t seg_crc(const uint8_t* img, size_t len)
{
    static const uint8_t z[4] = { 0, 0, 0, 0 };
    uint32_t c = dyn_crc32c_update(0, img, 28u);
    c = dyn_crc32c_update(c, z, 4u);
    return dyn_crc32c_update(c, img + 32u, len - 32u);
}

static void check_results_equal(const ftsk_search_result_t* a, const ftsk_search_result_t* b)
{
    uint32_t i;
    MUST(a->n_hits == b->n_hits);
    for (i = 0; i < a->n_hits; i++) {
        MUST(a->hits[i].id_len == b->hits[i].id_len);
        MUST(memcmp(a->hits[i].id, b->hits[i].id, a->hits[i].id_len) == 0);
        MUST(fabs(a->hits[i].score - b->hits[i].score) <= 1e-12);
    }
}

static void run_open_mode(const uint8_t* data, size_t size, int fix_crc)
{
    uint8_t* copy = NULL;
    const uint8_t* buf = data;
    ftsk_index_t* idx = NULL;
    int rc;

    if (fix_crc && size >= 48u) {
        copy = malloc(size);
        if (!copy)
            return;
        memcpy(copy, data, size);
        if (memcmp(copy, "DYNAFTS1", 8u) == 0) {
            uint64_t l64 = (uint64_t)size;
            wr32(copy + 32u, (uint32_t)(l64 & 0xFFFFFFFFu));
            wr32(copy + 36u, (uint32_t)(l64 >> 32));
            wr32(copy + 28u, seg_crc(copy, size));
        }
        buf = copy;
    }

    rc = ftsk_index_open(buf, size, &idx);
    if (rc == FTSK_OK) {
        static const char* const qs[] = { "a", "a OR b", "a AND b", "a NOT b", "a*", "ab~1" };
        size_t i;
        ftsk_search_opts_t opts;
        memset(&opts, 0, sizeof opts);
        opts.limit = 5u;
        opts.k1 = -1.0;
        opts.b = -1.0;
        for (i = 0; i < sizeof qs / sizeof qs[0]; i++) {
            ftsk_search_result_t r1, r2;
            int c1 = ftsk_index_search(idx, qs[i], strlen(qs[i]), &opts, &r1);
            int c2 = ftsk_index_search_exhaustive(idx, qs[i], strlen(qs[i]), &opts, &r2);
            if (c1 == FTSK_OK && c2 == FTSK_OK)
                check_results_equal(&r1, &r2);
            else
                MUST(c1 == c2 || c1 == FTSK_E_NOMEM || c2 == FTSK_E_NOMEM);
            ftsk_search_result_free(&r1);
            ftsk_search_result_free(&r2);
        }
        {
            uint8_t* ser = NULL;
            size_t ser_len = 0;
            if (ftsk_index_serialize(idx, &ser, &ser_len) == FTSK_OK) {
                ftsk_index_t* idx2 = NULL;
                int orc = ftsk_index_open(ser, ser_len, &idx2);
                if (orc != FTSK_E_NOMEM) {
                    MUST(orc == FTSK_OK);
                    MUST(ftsk_index_doc_count(idx2) == ftsk_index_doc_count(idx));
                    ftsk_index_free(idx2);
                }
                free(ser);
            }
        }
        ftsk_index_free(idx);
    }
    free(copy);
}

static const char* const vocab[] = {
    "cat", "car", "cart", "dog", "fox", "bat", "rat", "hat",
    "rust", "search", "index", "wand", "alpha", "beta", "gamma", "delta"
};

static void run_diff_mode(const uint8_t* data, size_t size)
{
    static const ftsk_field_spec_t fields[2] = {
        { "title", 5u, 2.0 },
        { "body", 4u, 1.0 },
    };
    ftsk_index_t* idx = NULL;
    size_t pos = 0;
    uint32_t doc_seq = 0;
    int ops = 0;

    if (ftsk_index_new(fields, 2u, 1.2, 0.75, &idx) != FTSK_OK)
        return;

    while (pos < size && ops++ < 96) {
        uint8_t op = data[pos++] & 7u;
        if (op <= 3u) {
            char id[16];
            char tbuf[128], bbuf[128];
            size_t tl = 0, bl = 0;
            uint8_t nt = pos < size ? (data[pos++] & 7u) : 1u;
            uint8_t nb = pos < size ? (data[pos++] & 7u) : 1u;
            uint8_t k;
            const char* texts[2];
            size_t tlens[2];
            ftsk_doc_input_t doc;
            int idlen;

            for (k = 0; k < nt && pos < size; k++) {
                const char* w = vocab[data[pos++] & 15u];
                size_t wl = strlen(w);
                if (tl + wl + 1u < sizeof tbuf) {
                    if (tl)
                        tbuf[tl++] = ' ';
                    memcpy(tbuf + tl, w, wl);
                    tl += wl;
                }
            }
            for (k = 0; k < nb && pos < size; k++) {
                const char* w = vocab[data[pos++] & 15u];
                size_t wl = strlen(w);
                if (bl + wl + 1u < sizeof bbuf) {
                    if (bl)
                        bbuf[bl++] = ' ';
                    memcpy(bbuf + bl, w, wl);
                    bl += wl;
                }
            }
            idlen = snprintf(id, sizeof id, "d%u", doc_seq++ & 63u);
            texts[0] = tbuf;
            texts[1] = bbuf;
            tlens[0] = tl;
            tlens[1] = bl;
            doc.id = id;
            doc.id_len = (size_t)idlen;
            doc.texts = texts;
            doc.text_lens = tlens;
            doc.n_fields = 2u;
            (void)ftsk_index_add(idx, &doc);
        } else if (op == 4u) {
            (void)ftsk_index_commit(idx);
        } else if (op == 5u && pos < size) {
            char id[16];
            int idlen = snprintf(id, sizeof id, "d%u", (unsigned)(data[pos++] & 63u));
            (void)ftsk_index_remove(idx, id, (size_t)idlen);
        } else if (op == 6u) {
            (void)ftsk_index_merge(idx);
        } else if (pos < size) {
            char qbuf[96];
            uint8_t qkind = data[pos++] & 7u;
            const char* w1 = vocab[(pos < size ? data[pos++] : 0u) & 15u];
            const char* w2 = vocab[(pos < size ? data[pos++] : 1u) & 15u];
            int ql = 0;
            ftsk_search_opts_t opts;
            ftsk_search_result_t r1, r2;
            int c1, c2;

            switch (qkind) {
            case 0u: ql = snprintf(qbuf, sizeof qbuf, "%s", w1); break;
            case 1u: ql = snprintf(qbuf, sizeof qbuf, "%s OR %s", w1, w2); break;
            case 2u: ql = snprintf(qbuf, sizeof qbuf, "%s AND %s", w1, w2); break;
            case 3u: ql = snprintf(qbuf, sizeof qbuf, "%s -%s", w1, w2); break;
            case 4u: ql = snprintf(qbuf, sizeof qbuf, "title:%s OR body:%s", w1, w2); break;
            case 5u: ql = snprintf(qbuf, sizeof qbuf, "%.2s* OR %s", w1, w2); break;
            case 6u: ql = snprintf(qbuf, sizeof qbuf, "%s~1", w1); break;
            default: ql = snprintf(qbuf, sizeof qbuf, "(%s OR %s) AND NOT %s", w1, w2, vocab[0]); break;
            }
            memset(&opts, 0, sizeof opts);
            opts.limit = (pos < size ? (data[pos++] & 7u) : 3u);
            opts.default_and = (pos < size ? (data[pos++] & 1u) : 0);
            opts.k1 = -1.0;
            opts.b = -1.0;
            opts.max_expansions = 16u;

            c1 = ftsk_index_search(idx, qbuf, (size_t)ql, &opts, &r1);
            c2 = ftsk_index_search_exhaustive(idx, qbuf, (size_t)ql, &opts, &r2);
            if (c1 == FTSK_OK && c2 == FTSK_OK)
                check_results_equal(&r1, &r2);
            else
                MUST(c1 == c2 || c1 == FTSK_E_NOMEM || c2 == FTSK_E_NOMEM);
            ftsk_search_result_free(&r1);
            ftsk_search_result_free(&r2);
        }
    }

    (void)ftsk_index_commit(idx);
    {
        uint8_t* ser = NULL;
        size_t ser_len = 0;
        if (ftsk_index_serialize(idx, &ser, &ser_len) == FTSK_OK) {
            ftsk_index_t* idx2 = NULL;
            int orc = ftsk_index_open(ser, ser_len, &idx2);
            if (orc != FTSK_E_NOMEM) {
                MUST(orc == FTSK_OK);
                MUST(ftsk_index_doc_count(idx2) == ftsk_index_doc_count(idx));
                ftsk_index_free(idx2);
            }
            free(ser);
        }
    }
    ftsk_index_free(idx);
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    uint8_t mode;
    if (size < 2u || size > 65536u)
        return 0;
    mode = data[0] & 3u;
    if (mode == 0u)
        run_open_mode(data + 1u, size - 1u, 0);
    else if (mode == 1u)
        run_open_mode(data + 1u, size - 1u, 1);
    else
        run_diff_mode(data + 1u, size - 1u);
    return 0;
}
