#ifndef DS_AST_H
#define DS_AST_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_AST_NONE UINT32_MAX
#define DYN_AST_MAX_NODES (1u << 30)
#define DYN_AST_MAX_KINDS 65536u
#define DYN_AST_MAX_ROLES 256u

enum {
    DYN_AST_OK = 0,
    DYN_AST_ENOMEM = -1,
    DYN_AST_ELIMIT = -2,
    DYN_AST_EPARENT = -3,
    DYN_AST_ECYCLE = -4,
    DYN_AST_ENEST = -5,
    DYN_AST_EKIND = -6,
    DYN_AST_EROLE = -7,
    DYN_AST_ESPAN = -8,
    DYN_AST_EORIG = -9
};

typedef struct dyn_ast {
    uint32_t n, nkinds, nroles, nroots;
    uint16_t* kind;
    uint8_t* role;
    uint32_t *parent, *end, *depth, *tok, *tok_end, *value, *orig;
    uint32_t *kind_off, *kind_ids;
} dyn_ast_t;

typedef void (*dyn_ast_par_fn)(void* arg, unsigned worker, unsigned nworkers, void* par);

/* Optional fork-join runner: plan() picks a worker count, run() calls fn on every worker and returns the count used,
   barrier(par) syncs the workers of one run. A NULL runner builds serially on the calling thread. */
typedef struct dyn_ast_par {
    unsigned (*plan)(void* ud, size_t units, size_t min_units_per_worker, unsigned cap);
    unsigned (*run)(void* ud, unsigned nworkers, dyn_ast_par_fn fn, void* arg);
    void (*barrier)(void* par);
    void* ud;
} dyn_ast_par;

typedef struct {
    const dyn_ast_par* par;
    uint32_t n, nkinds, nroles;
    const uint32_t* parent;
    const uint16_t* kind;
    const uint8_t* role;
    const uint32_t* order;
    const uint32_t* tok;
    const uint32_t* tok_end;
    const uint32_t* value;
} dyn_ast_input;

/* Builds a preorder tree from parent links in any order (DYN_AST_NONE = root); siblings by order[] then input index.
   kind/parent required, other columns optional (NULL); returns DYN_AST_OK or a negative DYN_AST_E* code, never recurses. */
int dyn_ast_from_parents(const dyn_ast_input* in, dyn_ast_t** out);

/* Adopts columns already in preorder: end[i] is the exclusive subtree end; in->parent and in->order are ignored.
   Validates nesting, kinds, roles, spans and orig (a permutation, or NULL for identity); this is the loader trust boundary. */
int dyn_ast_from_preorder(const dyn_ast_input* in, const uint32_t* end, const uint32_t* orig, dyn_ast_t** out);

void dyn_ast_free(dyn_ast_t* t);

/* Writes up to cap child ids of i (DYN_AST_NONE: the roots) into out, in order.
   Returns the total child count, which may exceed cap. */
uint32_t dyn_ast_children(const dyn_ast_t* t, uint32_t i, uint32_t* out, uint32_t cap);

/* Preorder ids of kind k inside the subtree of i (DYN_AST_NONE: whole tree), ascending, as a view into t.
   Sets *count; k must be < nkinds. */
const uint32_t* dyn_ast_of_kind(const dyn_ast_t* t, uint32_t i, uint32_t k, uint32_t* count);

/* Nearest proper ancestor of i with kind k, or DYN_AST_NONE. */
uint32_t dyn_ast_ancestor_of_kind(const dyn_ast_t* t, uint32_t i, uint32_t k);

static inline int dyn_ast_is_ancestor(const dyn_ast_t* t, uint32_t a, uint32_t b)
{
    return a < b && b < t->end[a];
}

/* Bytes owned by t, including the struct. */
size_t dyn_ast_memory(const dyn_ast_t* t);

/* 1 when both trees have identical columns and kind/role counts, else 0. */
int dyn_ast_equals(const dyn_ast_t* a, const dyn_ast_t* b);

/* A deep copy, or NULL on allocation failure. */
dyn_ast_t* dyn_ast_clone(const dyn_ast_t* t);

#ifdef __cplusplus
}
#endif

#endif
