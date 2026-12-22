#ifndef DYN_IMAPK_H
#define DYN_IMAPK_H

#include <stddef.h>
#include <stdint.h>

enum {
    IMAPK_OK = 0,
    IMAPK_NEED = 1,
    IMAPK_SEQ_LAST = 2,
    IMAPK_EBAD = -1,
    IMAPK_ELONG = -2,
    IMAPK_ENOMEM = -3
};

#define IMAPK_F_UTF8 1u
#define IMAPK_F_LITNUL 2u
#define IMAPK_F_LITPLUS 4u
#define IMAPK_F_LITMINUS 8u
#define IMAPK_F_BINARY 16u

#define IMAPK_LINE_MAX_DEFAULT 65536u
#define IMAPK_LITERAL_MAX_DEFAULT (64ull << 20)
#define IMAPK_RESP_MAX_DEFAULT (128ull << 20)
#define IMAPK_DEPTH_MAX_DEFAULT 64u
#define IMAPK_ITEMS_MAX_DEFAULT 1000000u
#define IMAPK_LITMINUS_MAX 4096u
#define IMAPK_QUOTED_MAX 1024u
#define IMAPK_NUM64_MAX 9223372036854775807ull

typedef void* (*imapk_realloc_fn)(void* ud, void* p, size_t n);

typedef struct {
    size_t line_max;
    uint64_t literal_max, resp_max;
    uint32_t depth_max, items_max;
    unsigned flags;
    imapk_realloc_fn realloc_fn;
    void* ud;
} imapk_cfg_t;

void imapk_cfg_default(imapk_cfg_t* c);

typedef struct {
    char* p;
    size_t n, cap;
    imapk_realloc_fn fn;
    void* ud;
    int oom;
} imapk_buf_t;

void imapk_buf_init(imapk_buf_t* b, const imapk_cfg_t* cfg);
void imapk_buf_free(imapk_buf_t* b);
int imapk_buf_put(imapk_buf_t* b, const void* s, size_t n);

enum {
    IMAPK_T_ATOM = 1,
    IMAPK_T_NUM,
    IMAPK_T_QSTR,
    IMAPK_T_LIT,
    IMAPK_T_LIT8,
    IMAPK_T_NIL,
    IMAPK_T_LIST,
    IMAPK_T_FLAG
};

#define IMAPK_N_NOSP 1u
#define IMAPK_N_ESC 2u
#define IMAPK_N_SECT 4u
#define IMAPK_N_ORIGIN 8u
#define IMAPK_N_ASTR 16u
#define IMAPK_N_WILD 32u
#define IMAPK_N_UTF8 64u

typedef struct {
    uint8_t type, fl;
    uint32_t end, nkids;
    size_t off, len, soff, slen;
    uint64_t num;
} imapk_node_t;

enum {
    IMAPK_R_TAGGED = 1,
    IMAPK_R_UNTAGGED,
    IMAPK_R_CONT
};

enum {
    IMAPK_S_NONE = 0,
    IMAPK_S_OK,
    IMAPK_S_NO,
    IMAPK_S_BAD,
    IMAPK_S_BYE,
    IMAPK_S_PREAUTH
};

enum {
    IMAPK_D_NONE = 0,
    IMAPK_D_CAPABILITY,
    IMAPK_D_FLAGS,
    IMAPK_D_LIST,
    IMAPK_D_LSUB,
    IMAPK_D_STATUS,
    IMAPK_D_ESEARCH,
    IMAPK_D_SEARCH,
    IMAPK_D_ENABLED,
    IMAPK_D_NAMESPACE,
    IMAPK_D_ID,
    IMAPK_D_VANISHED,
    IMAPK_D_EXISTS,
    IMAPK_D_EXPUNGE,
    IMAPK_D_RECENT,
    IMAPK_D_FETCH,
    IMAPK_D_OTHER
};

enum {
    IMAPK_C_NONE = 0,
    IMAPK_C_OTHER,
    IMAPK_C_ALERT,
    IMAPK_C_APPENDUID,
    IMAPK_C_BADCHARSET,
    IMAPK_C_CAPABILITY,
    IMAPK_C_CLOSED,
    IMAPK_C_COPYUID,
    IMAPK_C_HIGHESTMODSEQ,
    IMAPK_C_MODIFIED,
    IMAPK_C_NOMODSEQ,
    IMAPK_C_PARSE,
    IMAPK_C_PERMANENTFLAGS,
    IMAPK_C_READ_ONLY,
    IMAPK_C_READ_WRITE,
    IMAPK_C_TRYCREATE,
    IMAPK_C_UIDNEXT,
    IMAPK_C_UIDNOTSTICKY,
    IMAPK_C_UIDVALIDITY,
    IMAPK_C_UNSEEN,
    IMAPK_C_SIMPLE
};

typedef struct {
    int kind, status, data, code;
    uint64_t num, cnum;
    const uint8_t* base;
    size_t len;
    size_t tag, tagn, kw, kwn, text, textn, cname, cnamen, carg, cargn;
    uint32_t first, nitems, cfirst, cnitems;
    const imapk_node_t* nodes;
    uint32_t nnodes;
} imapk_resp_t;

typedef struct {
    imapk_cfg_t cfg;
    int st, err, done, textmode, lit8, first;
    uint64_t lit_left, total;
    size_t linelen;
    uint8_t head[48], tail[32];
    uint32_t hn, tn;
    imapk_buf_t buf;
    imapk_node_t* nodes;
    uint32_t nn, ncap;
    imapk_resp_t resp;
} imapk_parser_t;

void imapk_parser_init(imapk_parser_t* p, const imapk_cfg_t* cfg);
void imapk_parser_free(imapk_parser_t* p);
void imapk_parser_reset(imapk_parser_t* p);
int imapk_feed(imapk_parser_t* p, const uint8_t* in, size_t n, size_t* used);
int imapk_parse_frame(imapk_parser_t* p, const uint8_t* b, size_t n);

uint32_t imapk_kid(const imapk_resp_t* r, uint32_t list, uint32_t k);
int imapk_str(const imapk_resp_t* r, uint32_t node, imapk_buf_t* out);

enum {
    IMAPK_A_OTHER = 0,
    IMAPK_A_FLAGS,
    IMAPK_A_UID,
    IMAPK_A_INTERNALDATE,
    IMAPK_A_RFC822_SIZE,
    IMAPK_A_ENVELOPE,
    IMAPK_A_BODYSTRUCTURE,
    IMAPK_A_BODY,
    IMAPK_A_BODY_SECTION,
    IMAPK_A_BINARY,
    IMAPK_A_BINARY_SIZE,
    IMAPK_A_MODSEQ,
    IMAPK_A_RFC822,
    IMAPK_A_RFC822_HEADER,
    IMAPK_A_RFC822_TEXT
};

typedef struct {
    int kind;
    uint32_t name, value;
    uint64_t num;
} imapk_att_t;

int imapk_fetch_next(const imapk_resp_t* r, uint32_t* it, imapk_att_t* a);
int imapk_envelope_check(const imapk_resp_t* r, uint32_t node);
int imapk_body_check(const imapk_resp_t* r, uint32_t node, int ext);
int imapk_datetime_parse(const char* s, size_t n, int64_t* unix_sec, int* tz_min);

#define IMAPK_SEQ_STAR 1u
#define IMAPK_SEQ_DOLLAR 2u

typedef struct {
    uint32_t lo, hi;
} imapk_range_t;

int imapk_seqset_parse(const char* s, size_t n, unsigned fl, imapk_range_t* out, size_t cap, size_t* count);
int imapk_seqset_has(const imapk_range_t* r, size_t n, uint32_t x, uint32_t star);

int imapk_mutf7_encode(imapk_buf_t* o, const char* s, size_t n);
int imapk_mutf7_decode(imapk_buf_t* o, const char* s, size_t n);
int imapk_mbox_decode(imapk_buf_t* o, const char* s, size_t n, unsigned flags);

typedef struct {
    imapk_buf_t b;
    unsigned flags;
    int err;
    size_t* sync;
    uint32_t nsync, synccap;
} imapk_cmd_t;

/* Records a FETCH section in seen (a zeroed-by-init buffer): 1 when an earlier one has its reply key (spec in any case, origin) but another
   count or binary flag, else 0; IMAPK_ENOMEM, or IMAPK_EBAD for a spec with a NUL. -1 as origin or count means absent. */
int imapk_section_take(imapk_buf_t* seen, const char* s, size_t n, int64_t origin, int64_t count, int binary);

void imapk_cmd_init(imapk_cmd_t* c, const imapk_cfg_t* cfg);
void imapk_cmd_free(imapk_cmd_t* c);
void imapk_cmd_reset(imapk_cmd_t* c);
int imapk_tag(char* out, size_t cap, uint32_t n);
int imapk_cmd_begin(imapk_cmd_t* c, const char* tag, const char* verb);
int imapk_cmd_sp(imapk_cmd_t* c);
int imapk_cmd_open(imapk_cmd_t* c);
int imapk_cmd_close(imapk_cmd_t* c);
int imapk_cmd_atom(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_raw(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_num(imapk_cmd_t* c, uint64_t v);
int imapk_cmd_astring(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_string(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_literal(imapk_cmd_t* c, const char* s, size_t n, int binary);
int imapk_cmd_mailbox(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_flag(imapk_cmd_t* c, const char* s, size_t n);
int imapk_cmd_seqset(imapk_cmd_t* c, const uint32_t* v, size_t n);
int imapk_cmd_date(imapk_cmd_t* c, int y, int m, int d);
int imapk_cmd_datetime(imapk_cmd_t* c, int64_t unix_sec, int tz_min);
int imapk_cmd_end(imapk_cmd_t* c);

int imapk_atom_char(uint8_t c);

#endif
