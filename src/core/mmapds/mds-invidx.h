#ifndef MDS_INVIDX_H
#define MDS_INVIDX_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_INV_MAGIC 0x4D444956u
#define MDS_INV_MAX_TOK 128u

typedef struct {
    uint32_t doc_id;
    uint32_t doc_len;
    uint32_t first_dpost;
    uint32_t state;
} mds_inv_doc_t;

typedef struct {
    uint32_t term_id;
    uint32_t doc_id;
    uint32_t tf;
    uint32_t next_in_term;
    uint32_t prev_in_term;
    uint32_t next_in_doc;
} mds_inv_post_t;

typedef struct {
    uint64_t hash;
    uint32_t str_pid;
    uint32_t str_off;
    uint32_t str_len;
    uint32_t df;
    uint32_t post_head;
    uint32_t state;
} mds_inv_term_t;

_Static_assert(sizeof(mds_inv_doc_t) == 16, "mds_inv_doc_t must be 16 bytes");
_Static_assert(sizeof(mds_inv_post_t) == 24, "mds_inv_post_t must be 24 bytes");
_Static_assert(sizeof(mds_inv_term_t) == 32, "mds_inv_term_t must be 32 bytes");

typedef struct {
    uint32_t magic;
    uint32_t doc_count;
    uint32_t term_count;
    uint32_t live_terms;
    uint64_t total_tokens;
    double k1;
    double b;
    uint32_t doc_parts;
    uint32_t doc_cap;
    uint32_t doc_epp;
    uint32_t term_parts;
    uint32_t term_cap;
    uint32_t term_epp;
    uint32_t post_parts;
    uint32_t post_count;
    uint32_t post_free;
    uint32_t post_epp;
    uint32_t str_pid;
    uint32_t str_off;
    uint32_t stop_count;
    uint32_t stop_pid;
    uint32_t stop_bytes;
    uint32_t doc_tombstones;
} mds_inv_smeta_t;

_Static_assert(sizeof(mds_inv_smeta_t) <= 256, "mds_inv_smeta_t must fit in smeta[256]");

typedef struct {
    uint32_t doc_id;
    double score;
} mds_inv_hit_t;

typedef struct {
    char* term;
    uint32_t len;
    uint32_t df;
} mds_inv_sug_t;

// Stateless tokenizer matching dyna:structures InvertedIndex.tokenize
int mds_inv_tokenize(const char* text, size_t len, char*** out_toks, uint32_t** out_lens, size_t* out_n);
void mds_inv_tokens_free(char** toks, uint32_t* lens, size_t n);

int mds_inv_init(mds_store_t* st, double k1, double b, const char* const* stops, const uint32_t* stop_lens, size_t nstops);
int mds_inv_add(mds_store_t* st, uint32_t doc_id, const char* text, size_t len);
int mds_inv_remove(mds_store_t* st, uint32_t doc_id, int* out_removed);
int mds_inv_has(mds_store_t* st, uint32_t doc_id, int* out_has, uint32_t* out_len);
int mds_inv_doc_freq(mds_store_t* st, const char* term, size_t len, uint32_t* out_df);
int mds_inv_search(mds_store_t* st, const char* query, size_t qlen, int mode_and, int prefix, size_t limit,
    mds_inv_hit_t** out_hits, size_t* out_n);
int mds_inv_suggest(mds_store_t* st, const char* pfx, size_t plen, size_t limit,
    mds_inv_sug_t** out_sugs, size_t* out_n);
void mds_inv_sugs_free(mds_inv_sug_t* sugs, size_t n);

#ifdef __cplusplus
}
#endif

#endif
