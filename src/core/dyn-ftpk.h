#ifndef DYN_FTPK_H
#define DYN_FTPK_H

#include <stddef.h>
#include <stdint.h>

enum {
    FTPK_OK = 0,
    FTPK_NEED = 1,
    FTPK_EBAD = -1,
    FTPK_ELONG = -2,
    FTPK_ENOMEM = -3,
    FTPK_EESCAPE = -4,
    FTPK_ERANGE = -5
};

#define FTPK_LINE_MAX_DEFAULT 8192u
#define FTPK_PATH_MAX 4096u
#define FTPK_NAME_MAX 255u

typedef struct {
    uint8_t* line;
    size_t n, cap;
    uint8_t st, err, done;
} ftpk_lex_t;

void ftpk_lex_init(ftpk_lex_t* lx, uint8_t* buf, size_t cap);
void ftpk_lex_reset(ftpk_lex_t* lx);
int ftpk_lex_feed(ftpk_lex_t* lx, const uint8_t* in, size_t n, size_t* used);

enum {
    FTPK_V_UNKNOWN = 0,
    FTPK_V_USER, FTPK_V_PASS, FTPK_V_ACCT, FTPK_V_CWD, FTPK_V_CDUP, FTPK_V_SMNT, FTPK_V_REIN, FTPK_V_QUIT,
    FTPK_V_PORT, FTPK_V_PASV, FTPK_V_TYPE, FTPK_V_STRU, FTPK_V_MODE, FTPK_V_RETR, FTPK_V_STOR, FTPK_V_STOU,
    FTPK_V_APPE, FTPK_V_ALLO, FTPK_V_REST, FTPK_V_RNFR, FTPK_V_RNTO, FTPK_V_ABOR, FTPK_V_DELE, FTPK_V_RMD,
    FTPK_V_MKD, FTPK_V_PWD, FTPK_V_LIST, FTPK_V_NLST, FTPK_V_SITE, FTPK_V_SYST, FTPK_V_STAT, FTPK_V_HELP,
    FTPK_V_NOOP, FTPK_V_XCWD, FTPK_V_XCUP, FTPK_V_XMKD, FTPK_V_XRMD, FTPK_V_XPWD, FTPK_V_AUTH, FTPK_V_ADAT,
    FTPK_V_PROT, FTPK_V_PBSZ, FTPK_V_CCC, FTPK_V_MIC, FTPK_V_CONF, FTPK_V_ENC, FTPK_V_FEAT, FTPK_V_OPTS,
    FTPK_V_EPRT, FTPK_V_EPSV, FTPK_V_MDTM, FTPK_V_SIZE, FTPK_V_MLST, FTPK_V_MLSD, FTPK_V_LANG, FTPK_V_HOST,
    FTPK_V_COUNT
};

#define FTPK_VA_NONE 1u
#define FTPK_VA_REQ 2u
#define FTPK_VF_PRELOGIN 4u
#define FTPK_VF_PATH 8u

typedef struct {
    int verb;
    char name[5];
    const uint8_t* arg;
    size_t argn;
    int has_arg;
} ftpk_cmd_t;

int ftpk_cmd_parse(const uint8_t* line, size_t n, ftpk_cmd_t* c);
int ftpk_verb_lookup(const char* name, size_t n);
const char* ftpk_verb_name(int verb);
unsigned ftpk_verb_flags(int verb);

typedef struct {
    uint8_t fam;
    uint8_t ip[16];
    uint16_t port;
} ftpk_addr_t;

int ftpk_port_parse(const uint8_t* s, size_t n, ftpk_addr_t* a);
int ftpk_eprt_parse(const uint8_t* s, size_t n, ftpk_addr_t* a);
int ftpk_epsv_arg(const uint8_t* s, size_t n);
int ftpk_pasv_parse(const uint8_t* s, size_t n, ftpk_addr_t* a);
int ftpk_epsv_parse(const uint8_t* s, size_t n, uint16_t* port);
size_t ftpk_pasv_format(char* out, size_t cap, const uint8_t ip4[4], uint16_t port);
size_t ftpk_epsv_format(char* out, size_t cap, uint16_t port);
size_t ftpk_port_format(char* out, size_t cap, const ftpk_addr_t* a);
size_t ftpk_eprt_format(char* out, size_t cap, const ftpk_addr_t* a);

int ftpk_path_resolve(const char* cwd, size_t cwdn, const uint8_t* arg, size_t argn, char* out, size_t cap, size_t* outn);
size_t ftpk_path_base(const char* p, size_t n);
int ftpk_utf8_valid(const uint8_t* p, size_t n);

typedef struct {
    char* p;
    size_t n, cap;
    int oom;
} ftpk_buf_t;

void ftpk_buf_init(ftpk_buf_t* b);
void ftpk_buf_free(ftpk_buf_t* b);
int ftpk_buf_put(ftpk_buf_t* b, const void* s, size_t n);
int ftpk_buf_reserve(ftpk_buf_t* b, size_t extra);

int ftpk_reply(ftpk_buf_t* b, int code, const char* text, size_t n);
int ftpk_reply_path(ftpk_buf_t* b, int code, const char* path, size_t n, const char* tail);

enum { FTPK_T_FILE = 1, FTPK_T_DIR, FTPK_T_CDIR, FTPK_T_PDIR, FTPK_T_LINK, FTPK_T_OTHER };

#define FTPK_F_TYPE 1u
#define FTPK_F_SIZE 2u
#define FTPK_F_MODIFY 4u
#define FTPK_F_PERM 8u
#define FTPK_F_UNIQUE 16u
#define FTPK_F_MODE 32u
#define FTPK_F_ALL 63u
#define FTPK_F_DEFAULT 31u

typedef struct {
    uint8_t type;
    uint64_t size;
    int64_t mtime;
    uint32_t mode, nlink;
    uint64_t dev, ino;
    const char* perm;
} ftpk_stat_t;

#define FTPK_FMT_LEAD 1
#define FTPK_FMT_TEL 2

int ftpk_facts(ftpk_buf_t* b, const ftpk_stat_t* st, unsigned mask, const char* name, size_t n, int fl);
unsigned ftpk_facts_parse(const uint8_t* s, size_t n);
int ftpk_facts_feat(ftpk_buf_t* b, unsigned mask);
int ftpk_list_line(ftpk_buf_t* b, const ftpk_stat_t* st, int64_t now, const char* name, size_t n, int fl);
size_t ftpk_time_val(char out[15], int64_t secs);
int ftpk_time_parse(const uint8_t* s, size_t n, int64_t* secs);
int ftpk_rest_parse(const uint8_t* s, size_t n, uint64_t* off);

typedef struct {
    uint8_t cr;
} ftpk_ascii_t;

size_t ftpk_ascii_out(ftpk_ascii_t* st, const uint8_t* in, size_t n, uint8_t* out);
size_t ftpk_ascii_in(ftpk_ascii_t* st, const uint8_t* in, size_t n, uint8_t* out);
size_t ftpk_ascii_in_end(ftpk_ascii_t* st, uint8_t* out);

#define FTPK_REPLY_LINE_MAX 8192u
#define FTPK_REPLY_MAX 65536u

typedef struct {
    ftpk_buf_t text;
    size_t line;
    int code, done;
} ftpk_rp_t;

void ftpk_rp_init(ftpk_rp_t* r);
void ftpk_rp_reset(ftpk_rp_t* r);
void ftpk_rp_free(ftpk_rp_t* r);
int ftpk_rp_feed(ftpk_rp_t* r, const uint8_t* in, size_t n, size_t* used);
void ftpk_rp_last(const ftpk_rp_t* r, const char** text, size_t* n);
int ftpk_pwd_parse(const uint8_t* s, size_t n, char* out, size_t cap, size_t* outn);

typedef struct {
    const uint8_t *name, *perm;
    size_t namen, permn;
    uint64_t size;
    int64_t mtime;
    uint32_t mode;
    uint8_t type, have;
} ftpk_mlsx_t;

int ftpk_mlsx_parse(const uint8_t* s, size_t n, ftpk_mlsx_t* e);
int ftpk_name_is_leaf(const uint8_t* s, size_t n);

#endif
