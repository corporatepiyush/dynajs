#ifndef MDS_AST_H
#define MDS_AST_H

#include "mds-store.h"

#ifdef __cplusplus
extern "C" {
#endif

#define MDS_AST_MAGIC 0x53544153u
#define MDS_AST_NONE UINT32_MAX
#define MDS_AST_MAX_NODES (1u << 30)
#define MDS_AST_MAX_KINDS 65536u
#define MDS_AST_MAX_ROLES 256u

#define MDS_AST_FLAG_ROLE (1u << 0)
#define MDS_AST_FLAG_TOK (1u << 1)
#define MDS_AST_FLAG_VALUE (1u << 2)

typedef enum {
    MDS_AST_COL_KIND = 0,
    MDS_AST_COL_PARENT = 1,
    MDS_AST_COL_END = 2,
    MDS_AST_COL_DEPTH = 3,
    MDS_AST_COL_ORIG = 4,
    MDS_AST_COL_ROLE = 5,
    MDS_AST_COL_TOK = 6,
    MDS_AST_COL_TOK_END = 7,
    MDS_AST_COL_VALUE = 8
} mds_ast_col_t;

typedef struct {
    uint32_t magic;
    uint32_t n;
    uint32_t nkinds;
    uint32_t nroles;
    uint32_t nroots;
    uint32_t flags;
    uint32_t u32_epp;
    uint32_t u32_shift;
    uint32_t u16_epp;
    uint32_t u16_shift;
    uint32_t u8_epp;
    uint32_t u8_shift;
    uint32_t kind_blob_bytes;
    uint32_t role_blob_bytes;
    uint32_t p_kind;
    uint32_t p_parent;
    uint32_t p_end;
    uint32_t p_depth;
    uint32_t p_orig;
    uint32_t p_kind_ids;
    uint32_t p_kind_off;
    uint32_t p_role;
    uint32_t p_tok;
    uint32_t p_tok_end;
    uint32_t p_value;
    uint32_t p_names;
} mds_ast_smeta_t;

_Static_assert(sizeof(mds_ast_smeta_t) <= 256u, "mds_ast_smeta_t must fit in smeta[256]");

typedef struct {
    const uint32_t* parent;
    const uint16_t* kind;
    const uint8_t* role;
    const uint32_t* order;
    const uint32_t* tok;
    const uint32_t* tok_end;
    const uint32_t* value;
    const char* const* kind_names;
    const size_t* kind_lens;
    const char* const* role_names;
    const size_t* role_lens;
    uint32_t n;
    uint32_t nkinds;
    uint32_t nroles;
} mds_ast_input_t;

typedef struct {
    const uint64_t* kind_bits;
    const uint64_t* not_under_bits;
    uint64_t role_bits[4];
    uint32_t kind_nwords;
    uint32_t has_kind;
    uint32_t has_role;
    uint32_t value;
    uint32_t has_value;
    uint32_t min_depth;
    uint32_t max_depth;
    uint32_t not_under_nwords;
    uint32_t has_not_under;
    uint32_t limit;
    uint16_t single_kind;
    uint16_t single_not_under;
} mds_ast_find_spec_t;

// Build an immutable preorder SoA SyntaxTree inside st from parent links and name tables
int mds_ast_build(mds_store_t* st, const mds_ast_input_t* in);

// Verify opened store metadata matches SyntaxTree invariants
int mds_ast_validate_open(const mds_store_t* st);

// O(1) per-node queries
int mds_ast_get_u16(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint16_t* out);
int mds_ast_get_u8(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint8_t* out);
int mds_ast_get_u32(mds_store_t* st, mds_ast_col_t col, uint32_t idx, uint32_t* out);
int mds_ast_is_ancestor(mds_store_t* st, uint32_t a, uint32_t b, int* out_yes);

// Name table access (caller frees *out_str)
int mds_ast_name_at(mds_store_t* st, int is_role, uint32_t idx, char** out_str, size_t* out_len);
int mds_ast_find_name(mds_store_t* st, int is_role, const char* s, size_t len, uint32_t* out_idx, int* out_found);

// Small structural queries (caller frees *out_ids)
int mds_ast_children(mds_store_t* st, uint32_t node, uint32_t** out_ids, uint32_t* out_n);
int mds_ast_children_of_kind(mds_store_t* st, uint32_t node, uint32_t kind, uint32_t** out_ids, uint32_t* out_n);
int mds_ast_child_by_role(mds_store_t* st, uint32_t node, uint8_t role, uint32_t* out_child);
int mds_ast_ancestor_of_kind(mds_store_t* st, uint32_t node, uint32_t kind, uint32_t* out_anc);
int mds_ast_ancestor_any(mds_store_t* st, uint32_t node, const uint64_t* bits, uint32_t nwords, uint32_t* out_anc);

// Bulk / worker-offloaded queries (caller frees *out_buf / *out_ids)
int mds_ast_copy_column(mds_store_t* st, mds_ast_col_t col, void** out_buf, size_t* out_bytes);
int mds_ast_of_kind(mds_store_t* st, uint32_t root, uint32_t kind, uint32_t** out_ids, uint32_t* out_n);
int mds_ast_find_in_subtree(mds_store_t* st, uint32_t root, const mds_ast_find_spec_t* spec,
    uint32_t** out_ids, uint32_t* out_n);
int mds_ast_subtrees_join(mds_store_t* st, uint32_t outer_k, uint32_t inner_k, int direct_only,
    uint32_t limit, uint32_t** out_pairs, uint32_t* out_npairs);
int mds_ast_equals(mds_store_t* a, mds_store_t* b, int* out_eq);
int mds_ast_clone(mds_store_t* dst, mds_store_t* src);

#ifdef __cplusplus
}
#endif

#endif
