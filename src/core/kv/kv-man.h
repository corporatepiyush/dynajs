#ifndef DYN_KV_MAN_H
#define DYN_KV_MAN_H

#include "kv-sst.h"

/* One frozen log being flushed and the active one. */
#define KV_LOGS_MAX 2u
#define KV_NUM_MAX ((uint64_t)1 << 62)
/* Bytes of a table edit before its two keys. */
#define KV_TAB_VAL 29u
/* Table numbers one compaction may reserve; recovery visits each. */
#define KV_RESERVE_MAX ((uint64_t)1 << 16)

typedef struct {
    uint64_t num, entries, bytes, max_seq;
    /* The version holding the entry owns t and key; kv_ver_sweep or kv_ver_free releases them. */
    kv_sst_t* t;
    /* lo bytes of the smallest key, then hi bytes of the largest. */
    uint8_t* key;
    uint16_t lo, hi;
    /* fresh: added since kv_ver_clone, so kv_ver_discard releases it. */
    uint8_t level, fresh;
} kv_tab_t;

typedef struct {
    kv_tab_t* tab;
    uint32_t n, cap;
} kv_list_t;

/* Level 0 is ordered oldest first, deeper levels by smallest key with no overlap. */
typedef struct {
    kv_list_t lvl[KV_LEVELS];
    /* Tables the current batch removed, owned until kv_ver_sweep. */
    kv_list_t gone;
    uint64_t log[KV_LOGS_MAX];
    uint32_t nlog;
    /* next: the first unused file number; seq: the last flushed sequence number. */
    uint64_t last_log, retired, next, seq;
    /* Numbers [pend, pend + npend) are reserved for tables no edit has added yet. */
    uint64_t pend, npend;
    /* Numbers the last removing batch removed; their files may still exist. */
    uint64_t* dead;
    uint32_t ndead, cdead;
} kv_ver_t;

/* Applies the ops of one edit: KV_ECORRUPT for anything a writer cannot have produced, KV_ENOMEM. */
int kv_ver_ops(kv_ver_t* v, const uint8_t* ops, size_t n);
/* Releases the tables the ops removed; it cannot fail. */
void kv_ver_sweep(kv_ver_t* v);
/* kv_ver_ops then kv_ver_sweep. After a failure v is only good for kv_ver_free. */
int kv_ver_apply(kv_ver_t* v, const uint8_t* ops, size_t n);
/* out shares the tables of v until it is discarded, or swept and put in v's place with kv_ver_drop(v). */
int kv_ver_clone(const kv_ver_t* v, kv_ver_t* out);
/* Frees the arrays of v and no table: for the version a swept clone replaces. */
void kv_ver_drop(kv_ver_t* v);
/* Frees a clone that was not installed, with the tables it added. */
void kv_ver_discard(kv_ver_t* v);
void kv_ver_free(kv_ver_t* v);
/* The entry for num, or NULL. */
kv_tab_t* kv_ver_find(const kv_ver_t* v, uint64_t num);
/* Index of the first table of a level >= 1 whose largest key is >= key, or n. */
uint32_t kv_ver_lower(const kv_list_t* l, const void* key, size_t klen);

int kv_edit_log(kv_batch_t* b, uint64_t num);
int kv_edit_retire(kv_batch_t* b, uint64_t num);
/* t->key, lo and hi hold the key range. */
int kv_edit_table(kv_batch_t* b, const kv_tab_t* t);
int kv_edit_drop(kv_batch_t* b, uint64_t num);
int kv_edit_reserve(kv_batch_t* b, uint64_t first, uint64_t count);
int kv_edit_release(kv_batch_t* b, uint64_t first);
/* One batch that rebuilds v from nothing; retired and dead are left out, their files must be durably gone. */
int kv_ver_snapshot(const kv_ver_t* v, kv_batch_t* b);

#endif
