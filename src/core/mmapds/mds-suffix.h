#ifndef MDS_SUFFIX_H
#define MDS_SUFFIX_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_SA_MAGIC 0x4D445341u

typedef struct {
    uint32_t magic;
    uint32_t byte_len;
    uint32_t text_units;
    uint32_t is_string;
    uint32_t bk;
    uint32_t text_parts;
    uint32_t sa_parts;
    uint32_t lcp_parts;
    uint32_t u16_parts;
    uint32_t starts_parts;
    uint32_t bkt_parts;
    uint32_t u32_epp;
    uint32_t u8_epp;
    uint32_t lr_start;
    uint32_t lr_len;
} mds_sa_smeta_t;

_Static_assert(sizeof(mds_sa_smeta_t) <= 256, "mds_sa_smeta_t must fit in smeta[256]");

int mds_sa_init(mds_store_t* st, const uint8_t* text, size_t n, int is_string, int build_bucket);
int mds_sa_count(mds_store_t* st, const uint8_t* pat, size_t m, uint32_t* out_count, uint32_t* out_first);
int mds_sa_find(mds_store_t* st, const uint8_t* pat, size_t m, uint32_t** out_pos, uint32_t* out_count);
int mds_sa_array(mds_store_t* st, int want_lcp, uint32_t** out_arr, uint32_t* out_len);
int mds_sa_longest_repeat(mds_store_t* st, uint32_t* out_start, uint32_t* out_len, int* out_found);

#ifdef __cplusplus
}
#endif

#endif
