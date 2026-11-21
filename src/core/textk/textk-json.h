#ifndef DYN_TEXTK_JSON_H
#define DYN_TEXTK_JSON_H

#include "textk-int.h"

enum { TKJ_NULL = 0, TKJ_FALSE, TKJ_TRUE, TKJ_NUM, TKJ_STR, TKJ_ARR, TKJ_OBJ, TKJ_LARR, TKJ_LOBJ };

typedef struct {
    uint8_t kind;
    uint8_t esc;
    uint32_t a;
    uint32_t b;
    uint32_t next;
} tkj_node_t;

typedef struct {
    const uint8_t* src;
    size_t n;
    tkj_node_t* nodes;
    uint32_t nn;
    uint32_t cap;
    uint8_t** blocks;
    size_t nblocks;
    size_t cblocks;
    uint8_t* cur;
    size_t used;
    int oom;
    int lazy;
} tkj_t;

typedef struct {
    const tkj_t* j;
    size_t i;
    uint8_t* buf;
    size_t cap;
    unsigned depth;
    uint8_t first[8];
    int err;
} tkj_cur_t;

int tkj_parse(tkj_t* j, const uint8_t* s, size_t n, size_t max_nodes, size_t* err_off);
int tkj_parse_lazy(tkj_t* j, const uint8_t* s, size_t n, size_t max_nodes, size_t* err_off);
void tkj_free(tkj_t* j);
int tkj_str(tkj_t* j, uint32_t v, const uint8_t** p, size_t* n);
int tkj_str_eq(const tkj_t* j, uint32_t v, const char* lit);
uint32_t tkj_get(const tkj_t* j, uint32_t obj, const char* key);
int tkj_num(const tkj_t* j, uint32_t v, double* out);
int tkj_int(const tkj_t* j, uint32_t v, int64_t* out);

int tkj_cur_open(tkj_cur_t* c, const tkj_t* j, uint32_t lazy);
void tkj_cur_close(tkj_cur_t* c);
int tkj_cur_enter(tkj_cur_t* c);
int tkj_cur_more(tkj_cur_t* c);
int tkj_cur_key(tkj_cur_t* c, const uint8_t** p, size_t* n);
int tkj_cur_str(tkj_cur_t* c, const uint8_t** p, size_t* n);
int tkj_cur_num(tkj_cur_t* c, int* is_int, int64_t* iv, double* dv);

static inline uint32_t tkj_kind(const tkj_t* j, uint32_t v)
{
    return v == TK_NONE ? 99u : j->nodes[v].kind;
}

static inline uint32_t tkj_len(const tkj_t* j, uint32_t v)
{
    return v == TK_NONE ? 0 : j->nodes[v].b;
}

static inline uint32_t tkj_first(const tkj_t* j, uint32_t v)
{
    return v == TK_NONE || j->nodes[v].kind >= TKJ_LARR ? TK_NONE : j->nodes[v].a;
}

static inline uint32_t tkj_next(const tkj_t* j, uint32_t v)
{
    return v == TK_NONE ? TK_NONE : j->nodes[v].next;
}

#endif
