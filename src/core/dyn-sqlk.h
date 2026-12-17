#ifndef DYN_SQLK_H
#define DYN_SQLK_H

#include <stddef.h>
#include <stdint.h>

#define SQLK_MAX_IDENT 1024u
#define SQLK_MAX_IDENT_PG 63u
#define SQLK_MAX_IDENT_MYSQL 64u
#define SQLK_MAX_SQL (4u << 20)
#define SQLK_MAX_DEPTH 200u
#define SQLK_MAX_VISITS (1u << 20)
#define SQLK_MAX_KIDS 65535u
#define SQLK_MAX_PARAMS 65535u
#define SQLK_MAX_PARAMS_SQLITE 32766u
#define SQLK_MAX_CALL_NAME 64u

typedef enum {
    SQLK_PG,
    SQLK_SQLITE,
    SQLK_MYSQL
} sqlk_dialect_t;

typedef enum {
    SQLK_NAME,
    SQLK_STAR,
    SQLK_TEXT,
    SQLK_PARAM,
    SQLK_ID,
    SQLK_VALUE,
    SQLK_BINOP,
    SQLK_LIST,
    SQLK_AND,
    SQLK_OR,
    SQLK_NOT,
    SQLK_CALL,
    SQLK_EXISTS,
    SQLK_ALIAS,
    SQLK_RAW,
    SQLK_JOIN,
    SQLK_ORDER,
    SQLK_SET,
    SQLK_SELECT,
    SQLK_INSERT,
    SQLK_UPDATE,
    SQLK_DELETE
} sqlk_kind_t;

typedef enum {
    SQLK_EQ,
    SQLK_NE,
    SQLK_NE2,
    SQLK_LT,
    SQLK_LE,
    SQLK_GT,
    SQLK_GE,
    SQLK_LIKE,
    SQLK_NOT_LIKE,
    SQLK_ILIKE,
    SQLK_NOT_ILIKE,
    SQLK_IN,
    SQLK_NOT_IN,
    SQLK_IS,
    SQLK_IS_NOT,
    SQLK_ADD,
    SQLK_SUB,
    SQLK_MUL,
    SQLK_DIV,
    SQLK_MOD,
    SQLK_CONCAT,
    SQLK_NOPS
} sqlk_op_t;

enum { SQLK_ORDER_DEFAULT,
    SQLK_ASC,
    SQLK_DESC };
enum { SQLK_INNER,
    SQLK_LEFT };
enum { SQLK_DISTINCT = 1,
    SQLK_ALL_ROWS = 2
};

enum { SQLK_S_COLS,
    SQLK_S_FROM,
    SQLK_S_JOINS,
    SQLK_S_WHERE,
    SQLK_S_GROUP,
    SQLK_S_HAVING,
    SQLK_S_ORDER,
    SQLK_S_LIMIT,
    SQLK_S_OFFSET,
    SQLK_S_N };
enum { SQLK_I_TABLE,
    SQLK_I_COLS,
    SQLK_I_ROWS,
    SQLK_I_RETURNING,
    SQLK_I_N };
enum { SQLK_U_TABLE,
    SQLK_U_SETS,
    SQLK_U_WHERE,
    SQLK_U_RETURNING,
    SQLK_U_N };
enum { SQLK_WRITE_SLOTS = 4,
    SQLK_WRITE_RETURNING = 3 };
_Static_assert((int)SQLK_I_N == (int)SQLK_WRITE_SLOTS && (int)SQLK_U_N == (int)SQLK_WRITE_SLOTS, "write slots");
_Static_assert((int)SQLK_I_RETURNING == (int)SQLK_WRITE_RETURNING && (int)SQLK_U_RETURNING == (int)SQLK_WRITE_RETURNING, "returning slot");

typedef struct sqlk_node sqlk_node_t;

/* One immutable AST node; kid[] and text are borrowed from whoever built the tree. A NULL kid is an absent clause. */
struct sqlk_node {
    uint8_t kind, op, flags;
    uint32_t nkid, len;
    const sqlk_node_t* const* kid;
    const char* text;
};

/* realloc contract: n == 0 frees p and returns NULL. */
typedef void* sqlk_realloc_fn(void* ud, void* p, size_t n);

typedef struct {
    char* sql;
    size_t len, cap;
    const sqlk_node_t** params;
    uint32_t nparam, cparam;
    const char* err;
    int oom, limit;
} sqlk_out_t;

/* 0 with out->sql and out->params (PARAM leaves in placeholder order), or -1 with out->err/oom; free with sqlk_out_free. */
int sqlk_compile(const sqlk_node_t* root, sqlk_dialect_t d, sqlk_realloc_fn* ra, void* ud, sqlk_out_t* out);
void sqlk_out_free(sqlk_out_t* out, sqlk_realloc_fn* ra, void* ud);
/* The operator named exactly s[0..n), or -1. */
int sqlk_op_from_name(const char* s, size_t n);

typedef struct {
    const char* name;
    const char* type;
    int nullable;
    int primary_key;
    int unique;
    int autoincrement;
    const char* default_sql;
    const char* ref_table;
    const char* ref_col;
    const char* ref_on_delete;
    const char* ref_on_update;
} sqlk_col_t;

typedef struct {
    const char* name;
    const char* const* cols;
    uint32_t ncols;
    int unique;
    const char* where_sql;
} sqlk_idx_t;

typedef struct {
    const char* name;
    const char* const* cols;
    uint32_t ncols;
    const char* ref_table;
    const char* const* ref_cols;
    uint32_t nref_cols;
    const char* on_delete;
    const char* on_update;
} sqlk_fk_t;

typedef struct {
    const char* name;
    const char* expr_sql;
} sqlk_chk_t;

typedef struct {
    const char* name;
    const sqlk_col_t* cols;
    uint32_t ncols;
    const char* const* pk_cols;
    uint32_t npk;
    const sqlk_idx_t* idxs;
    uint32_t nidxs;
    const sqlk_fk_t* fks;
    uint32_t nfks;
    const sqlk_chk_t* chks;
    uint32_t nchks;
} sqlk_table_t;

typedef struct {
    const char* schema_name;
    const sqlk_table_t* tables;
    uint32_t ntables;
} sqlk_schema_t;

typedef enum {
    SQLK_DIFF_CREATE_TABLE,
    SQLK_DIFF_DROP_TABLE,
    SQLK_DIFF_ADD_COLUMN,
    SQLK_DIFF_DROP_COLUMN,
    SQLK_DIFF_ALTER_COLUMN,
    SQLK_DIFF_REBUILD_TABLE,
    SQLK_DIFF_CREATE_INDEX,
    SQLK_DIFF_DROP_INDEX,
    SQLK_DIFF_ADD_FK,
    SQLK_DIFF_DROP_FK,
    SQLK_DIFF_ADD_CHECK,
    SQLK_DIFF_DROP_CHECK
} sqlk_diff_kind_t;

typedef struct {
    uint8_t kind;
    int destructive;
    const char* table;
    const char* name;
} sqlk_diff_op_t;

typedef struct {
    sqlk_dialect_t dialect;
    int allow_destructive;
} sqlk_diff_opts_t;

typedef struct {
    char** up;
    uint32_t nup, cup;
    char** down;
    uint32_t ndown, cdown;
    sqlk_diff_op_t* ops;
    uint32_t nops, cops;
    char* strpool;
    size_t sp_len, sp_cap;
    int destructive;
    int requires_fk_off;
    const char* err;
    int oom, limit;
} sqlk_diff_t;

/* 0 with up/down DDL arrays and ops; -1 with err/oom/limit. Free with sqlk_diff_free. */
int sqlk_schema_diff(const sqlk_schema_t* from, const sqlk_schema_t* to, const sqlk_diff_opts_t* opts,
    sqlk_realloc_fn* ra, void* ud, sqlk_diff_t* out);
void sqlk_diff_free(sqlk_diff_t* out, sqlk_realloc_fn* ra, void* ud);
void sqlk_sha256_hex(const char* const* up, uint32_t nup, const char* const* down, uint32_t ndown, char out_hex[65]);

#endif
