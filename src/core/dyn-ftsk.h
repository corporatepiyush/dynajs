#ifndef DYN_FTSK_H
#define DYN_FTSK_H

#include "dyn-fstk.h"

#include <stddef.h>
#include <stdint.h>

#define FTSK_MAX_FIELDS 64u
#define FTSK_MAX_FIELD_NAME 255u
#define FTSK_MAX_DOC_ID 4096u
#define FTSK_MAX_TOK 256u
#define FTSK_MAX_DOCS (1u << 24)
#define FTSK_MAX_SEGMENTS 1024u
#define FTSK_MAX_IMAGE (256u * 1024u * 1024u)
#define FTSK_BLOCK_DOCS 128u
#define FTSK_MAX_QUERY_DEPTH 32u
#define FTSK_MAX_QUERY_TERMS 256u
#define FTSK_MAX_EXPANSIONS 1024u
#define FTSK_DEFAULT_K1 1.2
#define FTSK_DEFAULT_B 0.75

enum {
    FTSK_OK = 0,
    FTSK_E_NOMEM = -1,
    FTSK_E_ARG = -2,
    FTSK_E_FORMAT = -3,
    FTSK_E_LIMIT = -4,
    FTSK_E_QUERY = -5,
    FTSK_E_UTF8 = -6,
    FTSK_E_DUP = -7,
    FTSK_E_INTERRUPT = -8,
};

typedef struct {
    const char* name;
    size_t name_len;
    double weight;
} ftsk_field_spec_t;

typedef struct {
    const char* id;
    size_t id_len;
    const char* const* texts;
    const size_t* text_lens;
    uint32_t n_fields;
} ftsk_doc_input_t;

typedef struct {
    uint32_t limit;
    const uint32_t* field_mask_idx;
    uint32_t n_field_filter;
    int default_and;
    double k1;
    double b;
    uint32_t max_expansions;
    int (*check_interrupt)(void* ud);
    void* interrupt_ud;
} ftsk_search_opts_t;

typedef struct {
    const char* id;
    size_t id_len;
    double score;
} ftsk_search_hit_t;

/* Owns hits and their copied id strings; release with ftsk_search_result_free. */
typedef struct {
    ftsk_search_hit_t* hits;
    uint32_t n_hits;
    char* id_arena;
} ftsk_search_result_t;

typedef struct ftsk_seg ftsk_seg_t;
typedef struct ftsk_index ftsk_index_t;

typedef int (*ftsk_tok_cb)(void* ud, const char* tok, size_t len);

/* Tokenizes UTF-8 text into lowercase terms up to FTSK_MAX_TOK bytes. */
int ftsk_tokenize(const char* text, size_t len, ftsk_tok_cb cb, void* ud);

/* Validates UTF-8 well-formedness (no overlongs, surrogates, >U+10FFFF). */
int ftsk_valid_utf8(const uint8_t* s, size_t len);

/* FTSK_BUILD_TRUSTED_UTF8: caller guarantees all doc IDs and text bytes are valid UTF-8 with no NUL in doc IDs. */
#define FTSK_BUILD_TRUSTED_UTF8       1u
#define FTSK_BUILD_TRUSTED_UNIQUE_IDS 2u

/* Builds an immutable segment image from documents; caller owns *out_image and releases with free(). */
int ftsk_seg_build(const ftsk_field_spec_t* fields, uint32_t n_fields,
    const ftsk_doc_input_t* docs, uint32_t n_docs,
    uint8_t** out_image, size_t* out_len);

/* Builds an immutable, read-only single-segment index directly in memory (parallelized via dyn_par_run).
   Caller guarantees not to call ftsk_index_add/remove/serialize on the returned index. */
int ftsk_seg_build_index(const ftsk_field_spec_t* fields, uint32_t n_fields,
    const ftsk_doc_input_t* docs, uint32_t n_docs, uint32_t flags,
    ftsk_index_t** out_idx);

/* Validates untrusted segment bytes and opens a segment taking ownership of a private copy. */
int ftsk_seg_open(const uint8_t* image, size_t len, ftsk_seg_t** out_seg);
void ftsk_seg_free(ftsk_seg_t* seg);
uint32_t ftsk_seg_doc_count(const ftsk_seg_t* seg);
uint32_t ftsk_seg_live_count(const ftsk_seg_t* seg);
size_t ftsk_seg_image_len(const ftsk_seg_t* seg);

/* Creates an empty multi-segment index with the given schema and BM25 defaults. */
int ftsk_index_new(const ftsk_field_spec_t* fields, uint32_t n_fields, double k1, double b, ftsk_index_t** out_idx);

/* Validates untrusted DYNAFTI1 or DYNAFTS1 bytes and opens an index. */
int ftsk_index_open(const uint8_t* image, size_t len, ftsk_index_t** out_idx);
void ftsk_index_free(ftsk_index_t* idx);

/* Buffers a document until commit(); replaces any pending doc with the same id. */
int ftsk_index_add(ftsk_index_t* idx, const ftsk_doc_input_t* doc);

/* Removes id from pending adds and marks it deleted in any committed segment immediately. */
int ftsk_index_remove(ftsk_index_t* idx, const char* id, size_t id_len);

/* Builds a new immutable segment from pending docs and applies tombstones to older segments. */
int ftsk_index_commit(ftsk_index_t* idx);

/* Compacts all committed segments into one immutable segment, purging deleted docs. */
int ftsk_index_merge(ftsk_index_t* idx);

/* Serializes all committed segments into a portable DYNAFTI1 image; caller frees *out_image. */
int ftsk_index_serialize(const ftsk_index_t* idx, uint8_t** out_image, size_t* out_len);

/* Searches committed segments using Block-Max WAND and block-skipping boolean evaluation. */
int ftsk_index_search(const ftsk_index_t* idx, const char* query, size_t query_len,
    const ftsk_search_opts_t* opts, ftsk_search_result_t* out);

/* Exhaustive reference scorer for differential testing against Block-Max WAND. */
int ftsk_index_search_exhaustive(const ftsk_index_t* idx, const char* query, size_t query_len,
    const ftsk_search_opts_t* opts, ftsk_search_result_t* out);

void ftsk_search_result_free(ftsk_search_result_t* r);

uint32_t ftsk_index_doc_count(const ftsk_index_t* idx);
uint32_t ftsk_index_segment_count(const ftsk_index_t* idx);
uint32_t ftsk_index_pending_count(const ftsk_index_t* idx);
uint32_t ftsk_index_field_count(const ftsk_index_t* idx);
const char* ftsk_index_field_name(const ftsk_index_t* idx, uint32_t field_idx, size_t* out_len);
double ftsk_index_field_weight(const ftsk_index_t* idx, uint32_t field_idx);
double ftsk_index_k1(const ftsk_index_t* idx);
double ftsk_index_b(const ftsk_index_t* idx);
size_t ftsk_index_memory_bytes(const ftsk_index_t* idx);

#endif
