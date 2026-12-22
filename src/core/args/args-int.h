#ifndef DYN_ARGS_ARGS_INT_H
#define DYN_ARGS_ARGS_INT_H

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "args.h"

enum { ARGS_K_USER, ARGS_K_HELP, ARGS_K_VERSION };

#define ARGS_CHUNK_HDR 32u

typedef struct args_chunk {
    struct args_chunk* next;
    size_t used, cap;
    char pad[8];
} args_chunk;

typedef struct {
    args_chunk* head;
    int oom;
} args_arena;

typedef struct {
    const char* key;
    uint32_t len;
    void* ent;
} args_slot_ent;

typedef struct {
    args_slot_ent* t;
    uint32_t mask;
    uint32_t n;
} args_table;

struct args_opt {
    char* name;
    char* placeholder;
    char* description;
    char* env;
    char* heading;
    char* deprecated;
    char* implicit;
    char** aliases;
    char** choices;
    char** defaults;
    char** conflict_names;
    char** require_names;
    uint32_t* conflicts;
    uint32_t* requires_;
    uint32_t n_aliases, n_choices, n_defaults, n_conflicts, n_requires;
    uint32_t type, item_type, flags, has_range, kind;
    uint32_t id;
    int32_t delimiter;
    int64_t imin, imax;
    double fmin, fmax;
    unsigned char short_ch;
    // owner: borrowed back pointer to the declaring command; opts are arena objects freed by args_spec_free only
    const args_cmd* owner;
};

struct args_pos {
    char* name;
    char* placeholder;
    char* description;
    char** choices;
    char** defaults;
    uint32_t n_choices, n_defaults;
    uint32_t type, flags, has_range;
    int64_t imin, imax;
    double fmin, fmax;
};

typedef struct {
    uint32_t* ids;
    char** names;
    uint32_t n, flags;
} args_group;

struct args_cmd {
    char* name;
    char* description;
    char* epilog;
    char* version;
    char* heading;
    char** aliases;
    uint32_t n_aliases, flags;
    // parent, spec: borrowed back pointers; cmds live in spec->arena and are never freed one by one
    args_cmd* parent;
    args_spec* spec;
    args_opt** opts;
    uint32_t n_opts, cap_opts;
    args_pos* pos;
    uint32_t n_pos, cap_pos;
    args_cmd** subs;
    uint32_t n_subs, cap_subs;
    args_group* groups;
    uint32_t n_groups, cap_groups;
    args_table by_long, by_short, by_sub;
    uint32_t id, depth;
    int help_cmd;
    uint32_t digit_short;
};

struct args_spec {
    args_arena arena;
    args_opt** by_id;
    args_cmd* root;
    args_cmd** all;
    uint32_t n_cmds, cap_cmds, n_opts, n_user_opts;
    int finalized;
};

void args_arena_init(args_arena* a);
void args_arena_free(args_arena* a);
void* args_arena_alloc(args_arena* a, size_t n);
char* args_arena_dup(args_arena* a, const char* s, size_t n);

void args_set_status(args_status* st, int code, const char* fmt, ...) __attribute__((format(printf, 3, 4)));

int args_text_ok(const char* s, size_t n);

uint32_t args_hash(const char* s, size_t n);
const args_slot_ent* args_table_find(const args_table* t, const char* s, size_t n);
int args_table_put(args_table* t, const char* s, size_t n, void* ent);

const args_opt* args_find_long(const args_cmd* leaf, const char* s, size_t n);
const args_opt* args_find_short(const args_cmd* leaf, unsigned ch);
const args_cmd* args_find_sub(const args_cmd* c, const char* s, size_t n);

int args_scalar_parse(uint32_t type, const char* const* choices, uint32_t n_choices, uint32_t has_range, int64_t imin, int64_t imax, double fmin, double fmax,
    const char* s, size_t n, args_val* out);
int args_bool_parse(const char* s, size_t n, int* out);
int args_number_like(const char* s);

uint32_t args_suggest(const char* needle, size_t nlen, const char* const* cands, uint32_t ncands, uint32_t* out, uint32_t max_out);

size_t args_display_width(const char* s, size_t n);
int args_wrap_text(dyn_sb_t* out, const char* s, size_t n, uint32_t indent, uint32_t width);

int args_chain_of(const args_cmd* leaf, const args_cmd** chain, uint32_t* depth);
const char* args_value_hint(uint32_t type);
const char* args_opt_vname(const args_opt* o, char* buf, size_t cap);

#endif
