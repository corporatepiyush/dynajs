#ifndef MDS_INVIDX_H
#define MDS_INVIDX_H

#include "inv-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_INV_MAGIC 0x4D444956u
#define MDS_INV_MAX_TOK 128u
#define MDS_INV_PBLK_CAP 30u
#define MDS_INV_DTBLK_CAP 15u

typedef struct {
    uint32_t doc_id;
    uint32_t doc_len;
    uint32_t first_dtblk;
    uint32_t state;
} mds_inv_doc_t;

typedef struct {
    uint64_t hash;
    uint32_t str_pid;
    uint32_t str_off;
    uint32_t df;
    uint32_t head_pblk;
    uint32_t tail_pblk;
    uint16_t str_len;
    uint8_t state;
    uint8_t flags;
} mds_inv_term_t;

typedef struct {
    uint32_t next_blk;
    uint32_t prev_blk;
    uint16_t count;
    uint16_t flags;
    uint32_t term_id;
    uint32_t dids[MDS_INV_PBLK_CAP];
    uint32_t tfs[MDS_INV_PBLK_CAP];
} mds_inv_pblk_t;

typedef struct {
    uint32_t next_blk;
    uint32_t count;
    uint32_t tids[MDS_INV_DTBLK_CAP];
    uint32_t pblks[MDS_INV_DTBLK_CAP];
} mds_inv_dtblk_t;

_Static_assert(sizeof(mds_inv_doc_t) == 16, "mds_inv_doc_t must be 16 bytes");
_Static_assert(sizeof(mds_inv_term_t) == 32, "mds_inv_term_t must be 32 bytes");
_Static_assert(sizeof(mds_inv_pblk_t) == 256, "mds_inv_pblk_t must be 256 bytes");
_Static_assert(sizeof(mds_inv_dtblk_t) == 128, "mds_inv_dtblk_t must be 128 bytes");

typedef struct {
    uint32_t magic;
    uint32_t doc_count;
    uint32_t term_count;
    uint32_t live_terms;
    uint64_t total_tokens;
    double k1;
    double b;
    uint32_t doc_hcap;
    uint32_t doc_htombs;
    uint32_t doc_rec_count;
    uint32_t doc_free;
    uint32_t doc_rec_epp;
    uint32_t term_hcap;
    uint32_t term_rec_count;
    uint32_t term_rec_epp;
    uint32_t pblk_count;
    uint32_t pblk_free;
    uint32_t pblk_epp;
    uint32_t dtblk_count;
    uint32_t dtblk_free;
    uint32_t dtblk_epp;
    uint32_t str_pid;
    uint32_t str_off;
    uint32_t stop_count;
    uint32_t stop_pid;
    uint32_t stop_bytes;
    uint32_t flags;
} mds_inv_smeta_t;

_Static_assert(sizeof(mds_inv_smeta_t) <= 256, "mds_inv_smeta_t must fit in smeta[256]");

typedef struct {
    double score;
    uint32_t doc_id;
    uint32_t pad0;
} mds_inv_hit_t;

typedef struct {
    char* term;
    uint32_t len;
    uint32_t df;
} mds_inv_sug_t;

// Stateless tokenizer matching dyna:mmapds InvertedIndex.tokenize
int mds_inv_tokenize(const char* text, size_t len, char*** out_toks, uint32_t** out_lens, size_t* out_n);
void mds_inv_tokens_free(char** toks, uint32_t* lens, size_t n);

int mds_inv_init(inv_store_t* st, double k1, double b, const char* const* stops, const uint32_t* stop_lens, size_t nstops);
int mds_inv_validate_open(inv_store_t* st);
int mds_inv_add(inv_store_t* st, uint32_t doc_id, const char* text, size_t len);
int mds_inv_remove(inv_store_t* st, uint32_t doc_id, int* out_removed);
int mds_inv_has(inv_store_t* st, uint32_t doc_id, int* out_has, uint32_t* out_len);
int mds_inv_doc_freq(inv_store_t* st, const char* term, size_t len, uint32_t* out_df);
int mds_inv_search(inv_store_t* st, const char* query, size_t qlen, int mode_and, int prefix, size_t limit,
    mds_inv_hit_t** out_hits, size_t* out_n);
int mds_inv_suggest(inv_store_t* st, const char* pfx, size_t plen, size_t limit,
    mds_inv_sug_t** out_sugs, size_t* out_n);
void mds_inv_sugs_free(mds_inv_sug_t* sugs, size_t n);
int mds_inv_compact(inv_store_t* st);

#ifdef __cplusplus
}
#endif

#endif
