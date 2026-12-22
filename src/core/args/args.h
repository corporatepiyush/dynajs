#ifndef DYN_ARGS_ARGS_H
#define DYN_ARGS_ARGS_H

#include <stddef.h>
#include <stdint.h>

#include "../dyn-sb.h"

#define ARGS_MAX_ARGC (1u << 21)
#define ARGS_MAX_ARG_BYTES (1u << 20)
#define ARGS_MAX_OPTS 65536u
#define ARGS_MAX_CMDS 65536u
#define ARGS_MAX_POS 256u
#define ARGS_MAX_DEPTH 16u
#define ARGS_MAX_NAME 128u
#define ARGS_MAX_TEXT 65536u
#define ARGS_MAX_CHOICES 4096u
#define ARGS_MAX_ALIASES 64u
#define ARGS_MAX_REFS 4096u
#define ARGS_MAX_ITEMS (1u << 22)
#define ARGS_POLL_EVERY 4096u
#define ARGS_WIDTH_MIN 20u
#define ARGS_WIDTH_MAX 1000u
#define ARGS_EXIT_OK 0
#define ARGS_EXIT_USAGE 2

enum { ARGS_T_STRING, ARGS_T_INT, ARGS_T_FLOAT, ARGS_T_BOOL, ARGS_T_ENUM, ARGS_T_COUNT, ARGS_T_LIST, ARGS_T_PATH };
enum { ARGS_SRC_NONE, ARGS_SRC_CLI, ARGS_SRC_ENV, ARGS_SRC_CONFIG, ARGS_SRC_DEFAULT };
enum { ARGS_ACT_RUN, ARGS_ACT_HELP, ARGS_ACT_VERSION };
enum { ARGS_SH_BASH, ARGS_SH_ZSH, ARGS_SH_FISH };

enum {
    ARGS_F_REQUIRED = 1u,
    ARGS_F_HIDDEN = 2u,
    ARGS_F_GLOBAL = 4u,
    ARGS_F_NEGATABLE = 8u,
    ARGS_F_NO_CONFIG = 16u,
    ARGS_F_REPEAT_ERROR = 32u,
    ARGS_F_VARIADIC = 64u,
    ARGS_F_ALLOW_UNKNOWN = 128u,
    ARGS_F_NO_HELP = 256u,
    ARGS_F_SUB_OPTIONAL = 512u,
    ARGS_F_POSIX = 1024u,
    ARGS_F_EXCLUSIVE = 2048u
};

enum { ARGS_R_MIN = 1u, ARGS_R_MAX = 2u };

enum {
    ARGS_E_OK,
    ARGS_E_NOMEM,
    ARGS_E_SPEC,
    ARGS_E_LIMIT,
    ARGS_E_HOST,
    ARGS_E_UNKNOWN_OPTION,
    ARGS_E_AMBIGUOUS_OPTION,
    ARGS_E_UNKNOWN_COMMAND,
    ARGS_E_MISSING_COMMAND,
    ARGS_E_MISSING_VALUE,
    ARGS_E_UNEXPECTED_VALUE,
    ARGS_E_INVALID_VALUE,
    ARGS_E_OUT_OF_RANGE,
    ARGS_E_INVALID_CHOICE,
    ARGS_E_REPEATED,
    ARGS_E_MISSING_OPTION,
    ARGS_E_MISSING_ARGUMENT,
    ARGS_E_UNEXPECTED_ARGUMENT,
    ARGS_E_CONFLICT,
    ARGS_E_REQUIRES,
    ARGS_E_GROUP
};

typedef struct args_spec args_spec;
typedef struct args_cmd args_cmd;
typedef struct args_opt args_opt;
typedef struct args_pos args_pos;
typedef struct args_result args_result;
typedef struct args_sink args_sink;

typedef struct {
    int code;
    char msg[240];
} args_status;

typedef struct {
    const char* name;
    const char* description;
    const char* epilog;
    const char* version;
    const char* heading;
    const char* const* aliases;
    uint32_t n_aliases;
    uint32_t flags;
} args_cmd_def;

typedef struct {
    const char* name;
    const char* short_name;
    const char* placeholder;
    const char* description;
    const char* env;
    const char* heading;
    const char* deprecated;
    const char* implicit;
    const char* const* aliases;
    uint32_t n_aliases;
    const char* const* choices;
    uint32_t n_choices;
    const char* const* defaults;
    uint32_t n_defaults;
    const char* const* conflicts;
    uint32_t n_conflicts;
    const char* const* requires_;
    uint32_t n_requires;
    uint32_t type;
    uint32_t item_type;
    uint32_t flags;
    uint32_t has_range;
    int32_t delimiter;
    int64_t imin;
    int64_t imax;
    double fmin;
    double fmax;
} args_opt_def;

typedef struct {
    const char* name;
    const char* description;
    const char* placeholder;
    const char* const* choices;
    uint32_t n_choices;
    const char* const* defaults;
    uint32_t n_defaults;
    uint32_t type;
    uint32_t flags;
    uint32_t has_range;
    int64_t imin;
    int64_t imax;
    double fmin;
    double fmax;
} args_pos_def;

typedef struct {
    const char* const* options;
    uint32_t n_options;
    uint32_t flags;
} args_group_def;

typedef struct {
    union {
        int64_t i;
        double d;
    };
    const char* s;
    size_t n;
} args_val;

typedef struct {
    const char* s;
    size_t n;
} args_str;

/* env: 0 unset, 1 set (*value NUL-terminated), -1 abort. config: 0 absent, 1 present (strings pushed to out), -1 abort. */
typedef int (*args_env_fn)(void* ud, const char* name, const char** value);
typedef int (*args_config_fn)(void* ud, const char* const* path, uint32_t depth, const char* name, args_sink* out);
typedef int (*args_poll_fn)(void* ud);

enum { ARGS_P_ABBREV = 1u, ARGS_P_POSIX = 2u };

typedef struct {
    args_env_fn env;
    args_config_fn config;
    args_poll_fn poll;
    void* ud;
    uint32_t flags;
} args_parse_opts;

/* Every function that can fail returns ARGS_E_OK (0) or an ARGS_E_* code; spec errors fill args_status. */
args_spec* args_spec_new(void);
void args_spec_free(args_spec* s);
args_cmd* args_spec_root(args_spec* s);

/* Names are [A-Za-z0-9][A-Za-z0-9_.+-]*, at most ARGS_MAX_NAME bytes; text is UTF-8 without control bytes except LF. */
int args_cmd_set(args_cmd* c, const args_cmd_def* d, args_status* st);
args_cmd* args_cmd_add(args_cmd* parent, const args_cmd_def* d, args_status* st);
int args_opt_add(args_cmd* c, const args_opt_def* d, args_status* st);
int args_pos_add(args_cmd* c, const args_pos_def* d, args_status* st);
int args_group_add(args_cmd* c, const args_group_def* d, args_status* st);

int args_name_ok(const char* s, size_t n);

/* Writes s as printable text into out: control bytes, C1 and bad UTF-8 become \xNN, cut near cap bytes with "..."; returns the length. */
size_t args_escape(const char* s, size_t n, size_t cap, char* out, size_t outcap);

/* Validates cross references and defaults and builds the lookup tables; the spec is immutable afterwards. */
int args_spec_finalize(args_spec* s, args_status* st);

/* Always returns a result (NULL only on memory failure); argv strings must outlive it. Check args_res_code. */
args_result* args_parse(const args_spec* s, const args_parse_opts* o, uint32_t argc, const char* const* argv);
void args_result_free(args_result* r);

int args_sink_push(args_sink* k, const char* s, size_t n);

int args_res_code(const args_result* r);
const char* args_res_message(const args_result* r);
const char* args_res_error_name(int code);
const char* args_res_subject(const args_result* r);
uint32_t args_res_nsuggest(const args_result* r);
const char* args_res_suggest(const args_result* r, uint32_t i);
uint32_t args_res_action(const args_result* r);
uint32_t args_res_depth(const args_result* r);
const args_cmd* args_res_cmd(const args_result* r, uint32_t i);
int64_t args_res_dashdash(const args_result* r);
const args_str* args_res_unknown(const args_result* r, uint32_t* n);

/* The values of the options set (any source) along the chain, in declaration order from the root. */
uint32_t args_res_nopts(const args_result* r);
const args_opt* args_res_opt(const args_result* r, uint32_t i, uint32_t* source, uint32_t* n, const args_val** v);
uint32_t args_res_npos(const args_result* r);
const args_pos* args_res_pos(const args_result* r, uint32_t i, uint32_t* source, uint32_t* n, const args_val** v);

const char* args_cmd_name(const args_cmd* c);
const char* args_cmd_version(const args_cmd* c);
const args_cmd* args_cmd_parent(const args_cmd* c);
const args_cmd* args_cmd_find(const args_cmd* c, const char* name, size_t n);
const char* args_opt_name(const args_opt* o);
uint32_t args_opt_type(const args_opt* o);
uint32_t args_opt_item_type(const args_opt* o);
uint32_t args_opt_flags(const args_opt* o);
const char* args_pos_name(const args_pos* p);
uint32_t args_pos_type(const args_pos* p);
uint32_t args_pos_flags(const args_pos* p);

/* width is clamped to ARGS_WIDTH_MIN..ARGS_WIDTH_MAX columns (UAX #11 display width, UAX #29 clusters). */
int args_usage(const args_cmd* leaf, uint32_t width, dyn_sb_t* out);
int args_help(const args_cmd* leaf, uint32_t width, dyn_sb_t* out);
int args_error_text(const args_result* r, uint32_t width, dyn_sb_t* out);
int args_error_render(const args_cmd* leaf, const char* message, uint32_t width, dyn_sb_t* out);

/* date is printed verbatim in the .TH line ("" omits it); output is deterministic. */
int args_man(const args_cmd* leaf, const char* date, dyn_sb_t* out);

/* Scripts for the whole tree rooted at the spec root; prog is the command name the shell invokes. */
int args_completion(const args_spec* s, uint32_t shell, const char* prog, dyn_sb_t* out);

#endif
