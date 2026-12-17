#include "../dyn-ftpk.h"

#include <string.h>

enum { LX_DATA, LX_CR, LX_IAC, LX_OPT, LX_SB, LX_SB_IAC };
enum { LE_NONE, LE_BAD, LE_LONG };

void ftpk_lex_init(ftpk_lex_t* lx, uint8_t* buf, size_t cap)
{
    memset(lx, 0, sizeof *lx);
    lx->line = buf;
    lx->cap = cap;
}

void ftpk_lex_reset(ftpk_lex_t* lx)
{
    lx->n = 0;
    lx->st = LX_DATA;
    lx->err = LE_NONE;
    lx->done = 0;
}

static void put(ftpk_lex_t* lx, uint8_t b)
{
    if (lx->n < lx->cap)
        lx->line[lx->n++] = b;
    else
        lx->err = LE_LONG;
}

static int end_line(ftpk_lex_t* lx, int bad)
{
    lx->done = 1;
    lx->st = LX_DATA;
    if (lx->err == LE_LONG)
        return FTPK_ELONG;
    if (bad || lx->err == LE_BAD)
        return FTPK_EBAD;
    return FTPK_OK;
}

int ftpk_lex_feed(ftpk_lex_t* lx, const uint8_t* in, size_t n, size_t* used)
{
    size_t i = 0;
    if (lx->done) {
        lx->n = 0;
        lx->err = LE_NONE;
        lx->done = 0;
    }
    while (i < n) {
        uint8_t b = in[i++];
        switch (lx->st) {
        case LX_DATA:
            if (b == 0xFF)
                lx->st = LX_IAC;
            else if (b == '\r')
                lx->st = LX_CR;
            else if (b == '\n') {
                *used = i;
                return end_line(lx, 1);
            } else
                put(lx, b);
            break;
        case LX_CR:
            if (b == '\n') {
                *used = i;
                return end_line(lx, 0);
            }
            if (b == 0) {
                put(lx, '\r');
                lx->st = LX_DATA;
                break;
            }
            if (lx->err == LE_NONE)
                lx->err = LE_BAD;
            lx->st = LX_DATA;
            i--;
            break;
        case LX_IAC:
            if (b == 0xFF) {
                put(lx, 0xFF);
                lx->st = LX_DATA;
            } else if (b >= 251)
                lx->st = LX_OPT;
            else if (b == 250)
                lx->st = LX_SB;
            else
                lx->st = LX_DATA;
            break;
        case LX_OPT:
            lx->st = LX_DATA;
            break;
        case LX_SB:
            if (b == 0xFF)
                lx->st = LX_SB_IAC;
            break;
        default:
            lx->st = b == 240 ? LX_DATA : LX_SB;
            break;
        }
    }
    *used = n;
    return FTPK_NEED;
}

static const struct {
    char n[5];
    uint8_t f;
} verbs[FTPK_V_COUNT] = {
    { "", 0 },
    { "USER", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "PASS", FTPK_VF_PRELOGIN },
    { "ACCT", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "CWD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "CDUP", FTPK_VA_NONE },
    { "SMNT", FTPK_VA_REQ },
    { "REIN", FTPK_VA_NONE | FTPK_VF_PRELOGIN },
    { "QUIT", FTPK_VA_NONE | FTPK_VF_PRELOGIN },
    { "PORT", FTPK_VA_REQ },
    { "PASV", FTPK_VA_NONE },
    { "TYPE", FTPK_VA_REQ },
    { "STRU", FTPK_VA_REQ },
    { "MODE", FTPK_VA_REQ },
    { "RETR", FTPK_VA_REQ | FTPK_VF_PATH },
    { "STOR", FTPK_VA_REQ | FTPK_VF_PATH },
    { "STOU", 0 },
    { "APPE", FTPK_VA_REQ | FTPK_VF_PATH },
    { "ALLO", FTPK_VA_REQ },
    { "REST", FTPK_VA_REQ },
    { "RNFR", FTPK_VA_REQ | FTPK_VF_PATH },
    { "RNTO", FTPK_VA_REQ | FTPK_VF_PATH },
    { "ABOR", FTPK_VA_NONE },
    { "DELE", FTPK_VA_REQ | FTPK_VF_PATH },
    { "RMD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "MKD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "PWD", FTPK_VA_NONE },
    { "LIST", FTPK_VF_PATH },
    { "NLST", FTPK_VF_PATH },
    { "SITE", FTPK_VA_REQ },
    { "SYST", FTPK_VA_NONE },
    { "STAT", FTPK_VF_PRELOGIN | FTPK_VF_PATH },
    { "HELP", FTPK_VF_PRELOGIN },
    { "NOOP", FTPK_VA_NONE | FTPK_VF_PRELOGIN },
    { "XCWD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "XCUP", FTPK_VA_NONE },
    { "XMKD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "XRMD", FTPK_VA_REQ | FTPK_VF_PATH },
    { "XPWD", FTPK_VA_NONE },
    { "AUTH", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "ADAT", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "PROT", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "PBSZ", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "CCC", FTPK_VA_NONE },
    { "MIC", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "CONF", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "ENC", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "FEAT", FTPK_VA_NONE | FTPK_VF_PRELOGIN },
    { "OPTS", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
    { "EPRT", FTPK_VA_REQ },
    { "EPSV", 0 },
    { "MDTM", FTPK_VA_REQ | FTPK_VF_PATH },
    { "SIZE", FTPK_VA_REQ | FTPK_VF_PATH },
    { "MLST", FTPK_VF_PATH },
    { "MLSD", FTPK_VF_PATH },
    { "LANG", FTPK_VF_PRELOGIN },
    { "HOST", FTPK_VA_REQ | FTPK_VF_PRELOGIN },
};

int ftpk_verb_lookup(const char* name, size_t n)
{
    int v;
    if (n < 3 || n > 4)
        return FTPK_V_UNKNOWN;
    for (v = 1; v < FTPK_V_COUNT; v++)
        if (strlen(verbs[v].n) == n && !memcmp(verbs[v].n, name, n))
            return v;
    return FTPK_V_UNKNOWN;
}

const char* ftpk_verb_name(int verb)
{
    return verb > 0 && verb < FTPK_V_COUNT ? verbs[verb].n : "";
}

unsigned ftpk_verb_flags(int verb)
{
    return verb > 0 && verb < FTPK_V_COUNT ? verbs[verb].f : 0;
}

int ftpk_cmd_parse(const uint8_t* line, size_t n, ftpk_cmd_t* c)
{
    size_t i = 0, k;
    memset(c, 0, sizeof *c);
    while (i < n && i < 5 && line[i] != ' ') {
        uint8_t b = line[i];
        if (b >= 'a' && b <= 'z')
            b = (uint8_t)(b - 32);
        if (b < 'A' || b > 'Z')
            return FTPK_EBAD;
        if (i < 4)
            c->name[i] = (char)b;
        i++;
    }
    if (i == 0 || i > 4)
        return FTPK_EBAD;
    c->name[i] = 0;
    c->verb = ftpk_verb_lookup(c->name, i);
    if (i < n) {
        c->has_arg = 1;
        c->arg = line + i + 1;
        c->argn = n - i - 1;
        for (k = 0; k < c->argn; k++)
            if (c->arg[k] < 0x20 || c->arg[k] == 0x7F)
                return FTPK_EBAD;
    }
    return FTPK_OK;
}
