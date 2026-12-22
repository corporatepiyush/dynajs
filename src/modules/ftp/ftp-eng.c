#include "ftp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_FTP)
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define OPEN_DIR (O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC)

void ftpe_reply(ftpe_t* e, int code, const char* text)
{
    ftpk_reply(&e->out, code, text, strlen(text));
}

void ftpe_init(ftpe_t* e, const ftp_cfg_t* cfg, uint8_t* linebuf)
{
    memset(e, 0, sizeof *e);
    e->cfg = cfg;
    ftpk_lex_init(&e->lx, linebuf, cfg->line_max);
    e->cwd[0] = '/';
    e->cwdn = 1;
    e->rootfd = -1;
    e->xfd = -1;
    e->facts = FTPK_F_DEFAULT;
    ftpk_buf_init(&e->out);
    ftpk_buf_init(&e->listing);
}

static void wipe(char* p)
{
    if (p) {
        volatile char* v = p;
        while (*v)
            *v++ = 0;
    }
}

static void logout(ftpe_t* e)
{
    e->authed = 0;
    e->perms = 0;
    free(e->user);
    e->user = NULL;
    free(e->rnfr);
    e->rnfr = NULL;
    if (e->rootfd >= 0)
        close(e->rootfd);
    e->rootfd = -1;
    e->cwd[0] = '/';
    e->cwd[1] = 0;
    e->cwdn = 1;
    e->rest = 0;
}

void ftpe_free(ftpe_t* e)
{
    logout(e);
    if (e->xfd >= 0)
        close(e->xfd);
    e->xfd = -1;
    free(e->cmdline);
    wipe(e->dec_root);
    free(e->dec_root);
    free(e->dec_text);
    ftpk_buf_free(&e->out);
    ftpk_buf_free(&e->listing);
}

void ftpe_greet(ftpe_t* e)
{
    char t[FTPK_PATH_MAX + 128];
    snprintf(t, sizeof t, "%s ready", e->cfg->name);
    ftpe_reply(e, 220, t);
}

void ftpe_timeout(ftpe_t* e)
{
    ftpe_reply(e, 421, "Timeout: closing control connection");
    e->pend = PE_CLOSE;
}

static int fs_walk(ftpe_t* e, const char* vp, size_t n, int* dfd, int* owned, char* leaf)
{
    size_t i = 1, s;
    int cur = e->rootfd, own = 0;
    *owned = 0;
    *dfd = -1;
    if (n <= 1) {
        *dfd = cur;
        memcpy(leaf, ".", 2);
        return 0;
    }
    for (;;) {
        int nfd, oerr;
        char comp[FTPK_NAME_MAX + 1];
        s = i;
        while (i < n && vp[i] != '/')
            i++;
        if (i - s > FTPK_NAME_MAX) {
            if (own)
                close(cur);
            return ENAMETOOLONG;
        }
        memcpy(comp, vp + s, i - s);
        comp[i - s] = 0;
        if (i >= n) {
            memcpy(leaf, comp, i - s + 1);
            *dfd = cur;
            *owned = own;
            return 0;
        }
        nfd = openat(cur, comp, OPEN_DIR);
        oerr = nfd < 0 ? (errno ? errno : EIO) : 0;
        if (own)
            close(cur);
        if (nfd < 0)
            return oerr;
        cur = nfd;
        own = 1;
        i++;
    }
}

static void fs_done(int dfd, int owned)
{
    if (owned)
        close(dfd);
}

static void fs_err(ftpe_t* e, int err)
{
    switch (err) {
    case ENOENT:
        ftpe_reply(e, 550, "No such file or directory");
        break;
    case EACCES:
    case EPERM:
        ftpe_reply(e, 550, "Permission denied");
        break;
    case ELOOP:
    case ENOTDIR:
        ftpe_reply(e, 550, "Not a directory or a symbolic link");
        break;
    case EISDIR:
        ftpe_reply(e, 550, "Is a directory");
        break;
    case EEXIST:
        ftpe_reply(e, 550, "File exists");
        break;
    case ENOTEMPTY:
        ftpe_reply(e, 550, "Directory not empty");
        break;
    case ENOSPC:
#ifdef EDQUOT
    case EDQUOT:
#endif
        ftpe_reply(e, 552, "Insufficient storage space");
        break;
    case ENAMETOOLONG:
        ftpe_reply(e, 553, "File name not allowed");
        break;
    default:
        ftpe_reply(e, 451, "Local error in processing");
        break;
    }
}

static int fs_stat(ftpe_t* e, const char* vp, size_t n, struct stat* st)
{
    int dfd, own, rc;
    char leaf[FTPK_NAME_MAX + 1];
    rc = fs_walk(e, vp, n, &dfd, &own, leaf);
    if (rc)
        return rc;
    rc = fstatat(dfd, leaf, st, AT_SYMLINK_NOFOLLOW) < 0 ? errno : 0;
    fs_done(dfd, own);
    return rc;
}

static uint8_t st_type(const struct stat* st)
{
    return S_ISREG(st->st_mode) ? FTPK_T_FILE : S_ISDIR(st->st_mode) ? FTPK_T_DIR : S_ISLNK(st->st_mode) ? FTPK_T_LINK : FTPK_T_OTHER;
}

static const char* perm_fact(const ftpe_t* e, uint8_t type, char* out)
{
    unsigned p = e->perms;
    char* o = out;
    if (type == FTPK_T_FILE) {
        if (p & FTP_P_A)
            *o++ = 'a';
        if (p & FTP_P_D)
            *o++ = 'd';
        if (p & FTP_P_F)
            *o++ = 'f';
        if (p & FTP_P_R)
            *o++ = 'r';
        if (p & FTP_P_W)
            *o++ = 'w';
    } else if (type == FTPK_T_DIR || type == FTPK_T_CDIR) {
        if (p & FTP_P_W)
            *o++ = 'c';
        if (p & FTP_P_D)
            *o++ = 'd';
        if (p & FTP_P_E)
            *o++ = 'e';
        if (p & FTP_P_F)
            *o++ = 'f';
        if (p & FTP_P_L)
            *o++ = 'l';
        if (p & FTP_P_M)
            *o++ = 'm';
        if (p & FTP_P_D)
            *o++ = 'p';
    }
    *o = 0;
    return out;
}

static void to_kst(const ftpe_t* e, const struct stat* st, ftpk_stat_t* k, char* perm)
{
    memset(k, 0, sizeof *k);
    k->type = st_type(st);
    k->size = (uint64_t)st->st_size;
    k->mtime = (int64_t)st->st_mtime;
    k->mode = (uint32_t)st->st_mode;
    k->nlink = (uint32_t)st->st_nlink;
    k->dev = (uint64_t)st->st_dev;
    k->ino = (uint64_t)st->st_ino;
    k->perm = perm_fact(e, k->type, perm);
}

enum { LK_LIST, LK_NLST, LK_MLSD };

static int list_entry(ftpe_t* e, ftpk_buf_t* b, int kind, const struct stat* st, const char* name, size_t n, int fl)
{
    ftpk_stat_t k;
    char perm[16];
    if (memchr(name, '\r', n) || memchr(name, '\n', n))
        return 0;
    to_kst(e, st, &k, perm);
    if (kind == LK_NLST) {
        (void)fl;
        return ftpk_buf_put(b, name, n) || PUTS(b, "\r\n") ? -1 : 0;
    }
    if (kind == LK_MLSD)
        return ftpk_facts(b, &k, e->facts, name, n, fl) ? -1 : 0;
    return ftpk_list_line(b, &k, (int64_t)time(NULL), name, n, fl) ? -1 : 0;
}

static int build_list(ftpe_t* e, ftpk_buf_t* b, int kind, int fl)
{
    int dfd, own, rc, xd;
    char leaf[FTPK_NAME_MAX + 1];
    struct stat st;
    DIR* d;
    struct dirent* de;
    rc = fs_walk(e, e->path, e->pathn, &dfd, &own, leaf);
    if (rc)
        return rc;
    if (fstatat(dfd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0) {
        rc = errno;
        fs_done(dfd, own);
        return rc;
    }
    if (!S_ISDIR(st.st_mode)) {
        size_t bn = ftpk_path_base(e->path, e->pathn);
        fs_done(dfd, own);
        if (kind == LK_MLSD)
            return ENOTDIR;
        return list_entry(e, b, kind, &st, e->path + bn, e->pathn - bn, fl) ? ENOMEM : 0;
    }
    xd = openat(dfd, leaf, OPEN_DIR);
    fs_done(dfd, own);
    if (xd < 0)
        return errno;
    d = fdopendir(xd);
    if (!d) {
        rc = errno;
        close(xd);
        return rc;
    }
    rc = 0;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if ((n == 1 && de->d_name[0] == '.') || (n == 2 && de->d_name[0] == '.' && de->d_name[1] == '.'))
            continue;
        if (fstatat(dirfd(d), de->d_name, &st, AT_SYMLINK_NOFOLLOW) < 0)
            continue;
        if (list_entry(e, b, kind, &st, de->d_name, n, fl) || b->oom) {
            rc = ENOMEM;
            break;
        }
        if (b->n > e->cfg->list_max) {
            rc = EFBIG;
            break;
        }
    }
    closedir(d);
    return rc;
}

static unsigned perm_of(int verb)
{
    switch (verb) {
    case FTPK_V_CWD:
    case FTPK_V_XCWD:
    case FTPK_V_CDUP:
    case FTPK_V_XCUP:
        return FTP_P_E;
    case FTPK_V_LIST:
    case FTPK_V_NLST:
    case FTPK_V_MLSD:
    case FTPK_V_MLST:
    case FTPK_V_SIZE:
    case FTPK_V_MDTM:
    case FTPK_V_STAT:
        return FTP_P_L;
    case FTPK_V_RETR:
        return FTP_P_R;
    case FTPK_V_APPE:
        return FTP_P_A;
    case FTPK_V_DELE:
    case FTPK_V_RMD:
    case FTPK_V_XRMD:
        return FTP_P_D;
    case FTPK_V_RNFR:
    case FTPK_V_RNTO:
        return FTP_P_F;
    case FTPK_V_MKD:
    case FTPK_V_XMKD:
        return FTP_P_M;
    case FTPK_V_STOR:
        return FTP_P_W;
    default:
        return 0;
    }
}

static int keeps_rest(int verb)
{
    switch (verb) {
    case FTPK_V_REST:
    case FTPK_V_RETR:
    case FTPK_V_STOR:
    case FTPK_V_APPE:
    case FTPK_V_PASV:
    case FTPK_V_EPSV:
    case FTPK_V_PORT:
    case FTPK_V_EPRT:
    case FTPK_V_TYPE:
    case FTPK_V_NOOP:
    case FTPK_V_SIZE:
    case FTPK_V_MDTM:
    case FTPK_V_MODE:
    case FTPK_V_STRU:
    case FTPK_V_PBSZ:
    case FTPK_V_PROT:
        return 1;
    default:
        return 0;
    }
}

static int is_word(const uint8_t* a, size_t n, const char* w)
{
    size_t i, k = strlen(w);
    if (n != k)
        return 0;
    for (i = 0; i < n; i++) {
        uint8_t c = a[i];
        if (c >= 'a' && c <= 'z')
            c = (uint8_t)(c - 32);
        if (c != (uint8_t)w[i])
            return 0;
    }
    return 1;
}

static int need_data(ftpe_t* e)
{
    if (!e->dmode) {
        ftpe_reply(e, 425, "Use PORT, EPRT, PASV or EPSV first");
        return 0;
    }
    if (e->tls_on && e->cfg->require_prot && !e->prot_p) {
        ftpe_reply(e, 521, "Data connections must be encrypted: use PBSZ 0 and PROT P");
        return 0;
    }
    return 1;
}

static void start_xfer(ftpe_t* e, int kind, int fd, uint64_t off, uint64_t size, int ascii)
{
    if (e->xfd >= 0)
        close(e->xfd);
    e->xkind = kind;
    e->xfd = fd;
    e->xoff = off;
    e->xsize = size;
    e->xascii = ascii;
    e->rest = 0;
    e->pend = PE_XFER;
}

static void do_retr(ftpe_t* e)
{
    int dfd, own, rc, fd;
    char leaf[FTPK_NAME_MAX + 1], t[FTPK_PATH_MAX + 96];
    struct stat st;
    rc = fs_walk(e, e->path, e->pathn, &dfd, &own, leaf);
    if (rc) {
        fs_err(e, rc);
        return;
    }
    fd = openat(dfd, leaf, O_RDONLY | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC);
    rc = fd < 0 ? errno : 0;
    fs_done(dfd, own);
    if (fd < 0) {
        fs_err(e, rc);
        return;
    }
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        ftpe_reply(e, 550, "Not a regular file");
        return;
    }
    if (e->rest > (uint64_t)st.st_size) {
        close(fd);
        e->rest = 0;
        ftpe_reply(e, 554, "Invalid REST parameter");
        return;
    }
    if (!need_data(e)) {
        close(fd);
        return;
    }
    snprintf(t, sizeof t, "Opening %s mode data connection for %s (%llu bytes)", e->type_a ? "ASCII" : "BINARY", e->path + ftpk_path_base(e->path, e->pathn), (unsigned long long)st.st_size);
    ftpe_reply(e, 150, t);
    start_xfer(e, XK_RETR, fd, e->rest, (uint64_t)st.st_size, e->type_a);
}

static void do_stor(ftpe_t* e, int appe)
{
    int dfd, own, rc, fd;
    char leaf[FTPK_NAME_MAX + 1];
    struct stat st;
    uint64_t off;
    if (!need_data(e))
        return;
    rc = fs_walk(e, e->path, e->pathn, &dfd, &own, leaf);
    if (rc) {
        fs_err(e, rc);
        return;
    }
    if (!strcmp(leaf, ".")) {
        fs_done(dfd, own);
        ftpe_reply(e, 553, "File name not allowed");
        return;
    }
    fd = openat(dfd, leaf, O_WRONLY | O_CREAT | O_NONBLOCK | O_NOFOLLOW | O_CLOEXEC, 0644);
    rc = fd < 0 ? errno : 0;
    fs_done(dfd, own);
    if (fd < 0) {
        fs_err(e, rc);
        return;
    }
    if (fstat(fd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        ftpe_reply(e, 550, "Not a regular file");
        return;
    }
    if (appe)
        off = (uint64_t)st.st_size;
    else {
        if (e->rest > (uint64_t)st.st_size) {
            close(fd);
            e->rest = 0;
            ftpe_reply(e, 554, "Invalid REST parameter");
            return;
        }
        off = e->rest;
        if (ftruncate(fd, (off_t)off) < 0) {
            rc = errno;
            close(fd);
            fs_err(e, rc);
            return;
        }
    }
    ftpe_reply(e, 150, "Ok to send data");
    start_xfer(e, appe ? XK_APPE : XK_STOR, fd, off, 0, e->type_a);
}

static void do_list(ftpe_t* e, int kind)
{
    int rc;
    e->listing.n = 0;
    e->listing.oom = 0;
    rc = build_list(e, &e->listing, kind, 0);
    if (rc == EFBIG) {
        ftpe_reply(e, 451, "Listing too large");
        return;
    }
    if (rc == ENOTDIR && kind == LK_MLSD) {
        ftpe_reply(e, 501, "Not a directory");
        return;
    }
    if (rc) {
        fs_err(e, rc);
        return;
    }
    if (!need_data(e))
        return;
    ftpe_reply(e, 150, "Here comes the directory listing");
    start_xfer(e, XK_LIST, -1, 0, e->listing.n, 0);
}

static void do_mlst(ftpe_t* e)
{
    struct stat st;
    ftpk_stat_t k;
    char perm[16];
    int rc = fs_stat(e, e->path, e->pathn, &st);
    if (rc) {
        fs_err(e, rc);
        return;
    }
    to_kst(e, &st, &k, perm);
    if (k.type == FTPK_T_DIR && e->pathn == e->cwdn && !memcmp(e->path, e->cwd, e->cwdn))
        k.type = FTPK_T_CDIR;
    PUTS(&e->out, "250-Listing ");
    ftpk_buf_put(&e->out, e->path, e->pathn);
    PUTS(&e->out, "\r\n");
    ftpk_facts(&e->out, &k, e->facts, e->path, e->pathn, FTPK_FMT_LEAD | FTPK_FMT_TEL);
    PUTS(&e->out, "250 End\r\n");
}

static void do_stat(ftpe_t* e)
{
    char t[512];
    int rc;
    if (!e->has_path) {
        snprintf(t, sizeof t, "FTP server status:\n Logged in as %.200s\n TYPE: %s, STRU: File, MODE: Stream\n Session protected: %s\nEnd of status",
            e->user ? e->user : "(not logged in)", e->type_a ? "ASCII" : "BINARY", e->tls_on ? "yes" : "no");
        ftpe_reply(e, 211, t);
        return;
    }
    {
        ftpk_buf_t b;
        ftpk_buf_init(&b);
        rc = build_list(e, &b, LK_LIST, FTPK_FMT_TEL);
        if (rc) {
            ftpk_buf_free(&b);
            if (rc == EFBIG)
                ftpe_reply(e, 451, "Listing too large");
            else
                fs_err(e, rc);
            return;
        }
        PUTS(&e->out, "213-Status of ");
        ftpk_buf_put(&e->out, e->path, e->pathn);
        PUTS(&e->out, ":\r\n");
        ftpk_buf_put(&e->out, b.p, b.n);
        PUTS(&e->out, "213 End of status\r\n");
        ftpk_buf_free(&b);
    }
}

static void do_feat(ftpe_t* e)
{
    PUTS(&e->out, "211-Features:\r\n");
    if (e->cfg->tls == FTP_TLS_EXPLICIT)
        PUTS(&e->out, " AUTH TLS\r\n");
    if (e->cfg->tls != FTP_TLS_NONE)
        PUTS(&e->out, " PBSZ\r\n PROT\r\n");
    if (e->cfg->active)
        PUTS(&e->out, " EPRT\r\n");
    PUTS(&e->out, " EPSV\r\n MDTM\r\n");
    ftpk_facts_feat(&e->out, e->facts);
    PUTS(&e->out, " PASV\r\n REST STREAM\r\n SIZE\r\n TVFS\r\n UTF8\r\n211 End\r\n");
}

static void do_opts(ftpe_t* e)
{
    const uint8_t* a = e->cmd.arg;
    size_t n = e->cmd.argn, k = 0;
    while (k < n && a[k] != ' ')
        k++;
    if (is_word(a, k, "UTF8")) {
        if (k == n || is_word(a + k + 1, n - k - 1, "ON")) {
            e->utf8 = 1;
            ftpe_reply(e, 200, "UTF8 mode enabled");
        } else if (is_word(a + k + 1, n - k - 1, "OFF")) {
            e->utf8 = 0;
            ftpe_reply(e, 200, "UTF8 mode disabled");
        } else
            ftpe_reply(e, 501, "Option not understood");
        return;
    }
    if (is_word(a, k, "MLST")) {
        char t[128];
        static const char* const fn[] = { "type;", "size;", "modify;", "perm;", "unique;", "UNIX.mode;" };
        size_t i, tn = 10;
        e->facts = k < n ? ftpk_facts_parse(a + k + 1, n - k - 1) & FTPK_F_ALL : 0;
        memcpy(t, "MLST OPTS ", tn);
        for (i = 0; i < countof(fn); i++)
            if (e->facts & (1u << i)) {
                size_t l = strlen(fn[i]);
                memcpy(t + tn, fn[i], l);
                tn += l;
            }
        t[tn] = 0;
        ftpe_reply(e, 200, t);
        return;
    }
    ftpe_reply(e, 501, "Option not understood");
}

static void do_type(ftpe_t* e)
{
    const uint8_t* a = e->cmd.arg;
    size_t n = e->cmd.argn;
    if (is_word(a, n, "I") || is_word(a, n, "L 8")) {
        e->type_a = 0;
        ftpe_reply(e, 200, "Switching to Binary mode");
    } else if (is_word(a, n, "A") || is_word(a, n, "A N")) {
        if (e->rest) {
            ftpe_reply(e, 504, "REST is not supported in ASCII mode");
            return;
        }
        e->type_a = 1;
        ftpe_reply(e, 200, "Switching to ASCII mode");
    } else if (n && (a[0] == 'A' || a[0] == 'a' || a[0] == 'E' || a[0] == 'e' || a[0] == 'L' || a[0] == 'l'))
        ftpe_reply(e, 504, "Type not supported");
    else
        ftpe_reply(e, 501, "Unrecognised TYPE");
}

static void do_auth(ftpe_t* e)
{
    const uint8_t* a = e->cmd.arg;
    size_t n = e->cmd.argn;
    if (e->cfg->tls == FTP_TLS_NONE) {
        ftpe_reply(e, 502, "AUTH not supported");
        return;
    }
    if (e->tls_on) {
        ftpe_reply(e, 503, "Already using TLS");
        return;
    }
    if (e->authed) {
        ftpe_reply(e, 503, "Already logged in");
        return;
    }
    if (!is_word(a, n, "TLS") && !is_word(a, n, "TLS-C") && !is_word(a, n, "SSL")) {
        ftpe_reply(e, 504, "Unsupported security mechanism");
        return;
    }
    free(e->user);
    e->user = NULL;
    ftpe_reply(e, 234, "Proceed with negotiation");
    ftpk_lex_reset(&e->lx);
    e->pend = PE_TLS;
}

static void do_prot(ftpe_t* e)
{
    const uint8_t* a = e->cmd.arg;
    size_t n = e->cmd.argn;
    if (!e->tls_on) {
        ftpe_reply(e, 503, "PROT requires a secure control connection");
        return;
    }
    if (!e->pbsz) {
        ftpe_reply(e, 503, "PBSZ required first");
        return;
    }
    if (is_word(a, n, "P")) {
        e->prot_p = 1;
        ftpe_reply(e, 200, "PROT now Private");
    } else if (is_word(a, n, "C")) {
        if (e->cfg->require_prot) {
            ftpe_reply(e, 534, "PROT C denied by policy: data must be encrypted");
            return;
        }
        e->prot_p = 0;
        ftpe_reply(e, 200, "PROT now Clear");
    } else if (is_word(a, n, "S") || is_word(a, n, "E"))
        ftpe_reply(e, 536, "PROT level not supported");
    else
        ftpe_reply(e, 504, "Unrecognised PROT level");
}

static void do_port(ftpe_t* e, int eprt)
{
    ftpk_addr_t a;
    int rc;
    if (!e->cfg->active) {
        ftpe_reply(e, 502, "Active mode (PORT/EPRT) is disabled");
        return;
    }
    if (e->epsv_all) {
        ftpe_reply(e, 503, "EPSV ALL in effect");
        return;
    }
    rc = eprt ? ftpk_eprt_parse(e->cmd.arg, e->cmd.argn, &a) : ftpk_port_parse(e->cmd.arg, e->cmd.argn, &a);
    if (rc == FTPK_ERANGE) {
        ftpe_reply(e, 522, e->ctl_fam == 6 ? "Network protocol not supported, use (2)" : "Network protocol not supported, use (1)");
        return;
    }
    if (rc != FTPK_OK) {
        ftpe_reply(e, 501, "Illegal PORT command");
        return;
    }
    if (a.port < 1024 || a.fam != e->peer.fam || memcmp(a.ip, e->peer.ip, a.fam == 4 ? 4 : 16)) {
        ftpe_reply(e, 501, "Illegal PORT command: address must be the client's own, port 1024 or above");
        return;
    }
    e->port = a;
    e->dmode = 2;
    e->ev |= EV_DATA_RESET;
    ftpe_reply(e, 200, eprt ? "EPRT command successful" : "PORT command successful");
}

static void do_pasv(ftpe_t* e, int epsv)
{
    if (e->epsv_all && !epsv) {
        ftpe_reply(e, 503, "EPSV ALL in effect");
        return;
    }
    if (epsv && e->cmd.argn) {
        int k = ftpk_epsv_arg(e->cmd.arg, e->cmd.argn);
        if (k == 3) {
            e->epsv_all = 1;
            ftpe_reply(e, 200, "EPSV ALL ok");
            return;
        }
        if (k < 0 && k != FTPK_ERANGE) {
            ftpe_reply(e, 501, "Bad EPSV argument");
            return;
        }
        if (k == FTPK_ERANGE || (k == 1 && e->ctl_fam != 4) || (k == 2 && e->ctl_fam != 6)) {
            ftpe_reply(e, 522, e->ctl_fam == 6 ? "Network protocol not supported, use (2)" : "Network protocol not supported, use (1)");
            return;
        }
    }
    if (!epsv && e->ctl_fam != 4) {
        ftpe_reply(e, 425, "PASV is IPv4 only: use EPSV");
        return;
    }
    e->pasv_kind = epsv ? FTPK_V_EPSV : FTPK_V_PASV;
    e->dmode = 1;
    e->pend = PE_PASV;
}

static void do_user(ftpe_t* e)
{
    if (e->authed) {
        ftpe_reply(e, 530, "Already logged in");
        return;
    }
    if (e->cfg->tls != FTP_TLS_NONE && e->cfg->require_tls && !e->tls_on) {
        ftpe_reply(e, 530, "TLS required: use AUTH TLS before USER");
        return;
    }
    if (e->cmd.argn > 256 || !ftpk_utf8_valid(e->cmd.arg, e->cmd.argn)) {
        ftpe_reply(e, 501, "Invalid user name");
        return;
    }
    free(e->user);
    e->user = (char*)malloc(e->cmd.argn + 1);
    if (!e->user) {
        ftpe_reply(e, 451, "Local error in processing");
        return;
    }
    memcpy(e->user, e->cmd.arg, e->cmd.argn);
    e->user[e->cmd.argn] = 0;
    ftpe_reply(e, 331, "Please specify the password");
}

static void do_pass(ftpe_t* e)
{
    if (e->authed) {
        ftpe_reply(e, 503, "Already logged in");
        return;
    }
    if (!e->user) {
        ftpe_reply(e, 503, "Login with USER first");
        return;
    }
    e->pend = PE_AUTH;
}

static void auth_done(ftpe_t* e)
{
    volatile uint8_t* v = e->lx.line;
    size_t i;
    for (i = 0; i < e->lx.n; i++)
        v[i] = 0;
    if (e->dec_ok && e->dec_root) {
        e->rootfd = open(e->dec_root, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (e->rootfd < 0)
            e->dec_ok = 0;
    } else
        e->dec_ok = 0;
    if (e->dec_ok) {
        e->authed = 1;
        e->perms = e->dec_perms;
        e->fails = 0;
        e->cwd[0] = '/';
        e->cwd[1] = 0;
        e->cwdn = 1;
        ftpe_reply(e, 230, "Login successful");
        return;
    }
    free(e->user);
    e->user = NULL;
    e->fails++;
    if (e->fails >= e->cfg->max_fails) {
        ftpe_reply(e, 421, "Too many login failures: closing control connection");
        e->pend = PE_CLOSE;
        return;
    }
    ftpe_reply(e, 530, "Login incorrect");
    e->ev |= EV_DELAY;
}

static void fs_simple(ftpe_t* e)
{
    int dfd, own, rc = 0;
    char leaf[FTPK_NAME_MAX + 1];
    struct stat st;
    int v = e->cmd.verb;
    if (v == FTPK_V_RNTO && !e->rnfr) {
        ftpe_reply(e, 503, "RNFR required first");
        return;
    }
    rc = fs_walk(e, e->path, e->pathn, &dfd, &own, leaf);
    if (rc) {
        if (v == FTPK_V_RNTO) {
            free(e->rnfr);
            e->rnfr = NULL;
        }
        fs_err(e, rc);
        return;
    }
    switch (v) {
    case FTPK_V_MKD:
    case FTPK_V_XMKD:
        rc = !strcmp(leaf, ".") ? EEXIST : mkdirat(dfd, leaf, 0755) < 0 ? errno : 0;
        break;
    case FTPK_V_RMD:
    case FTPK_V_XRMD:
        rc = !strcmp(leaf, ".") ? EPERM : unlinkat(dfd, leaf, AT_REMOVEDIR) < 0 ? errno : 0;
        break;
    case FTPK_V_DELE:
        if (fstatat(dfd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0)
            rc = errno;
        else
            rc = S_ISDIR(st.st_mode) ? EISDIR : unlinkat(dfd, leaf, 0) < 0 ? errno : 0;
        break;
    case FTPK_V_RNFR:
        rc = !strcmp(leaf, ".") ? EPERM : fstatat(dfd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0 ? errno : 0;
        break;
    case FTPK_V_RNTO: {
        int sfd, sown;
        char sleaf[FTPK_NAME_MAX + 1];
        rc = !strcmp(leaf, ".") ? EPERM : fs_walk(e, e->rnfr, strlen(e->rnfr), &sfd, &sown, sleaf);
        if (!rc) {
            rc = renameat(sfd, sleaf, dfd, leaf) < 0 ? errno : 0;
            fs_done(sfd, sown);
        }
        free(e->rnfr);
        e->rnfr = NULL;
        break;
    }
    default:
        if (fstatat(dfd, leaf, &st, AT_SYMLINK_NOFOLLOW) < 0)
            rc = errno;
        break;
    }
    fs_done(dfd, own);
    if (rc) {
        fs_err(e, rc);
        return;
    }
    switch (v) {
    case FTPK_V_MKD:
    case FTPK_V_XMKD:
        ftpk_reply_path(&e->out, 257, e->path, e->pathn, "created");
        break;
    case FTPK_V_RNFR:
        free(e->rnfr);
        e->rnfr = strdup(e->path);
        if (e->rnfr)
            ftpe_reply(e, 350, "Ready for RNTO");
        else
            ftpe_reply(e, 451, "Local error in processing");
        break;
    case FTPK_V_SIZE:
        if (e->type_a)
            ftpe_reply(e, 550, "SIZE not allowed in ASCII mode");
        else if (!S_ISREG(st.st_mode))
            ftpe_reply(e, 550, "Not a regular file");
        else {
            char t[32];
            snprintf(t, sizeof t, "%llu", (unsigned long long)st.st_size);
            ftpe_reply(e, 213, t);
        }
        break;
    case FTPK_V_MDTM:
        if (!S_ISREG(st.st_mode))
            ftpe_reply(e, 550, "Not a regular file");
        else {
            char t[15];
            ftpk_time_val(t, (int64_t)st.st_mtime);
            ftpe_reply(e, 213, t);
        }
        break;
    case FTPK_V_CWD:
    case FTPK_V_XCWD:
    case FTPK_V_CDUP:
    case FTPK_V_XCUP:
        if (!S_ISDIR(st.st_mode))
            ftpe_reply(e, 550, "Not a directory");
        else {
            memcpy(e->cwd, e->path, e->pathn + 1);
            e->cwdn = e->pathn;
            ftpe_reply(e, 250, "Directory successfully changed");
        }
        break;
    default:
        ftpe_reply(e, 250, "Requested file action okay, completed");
        break;
    }
}

static void exec(ftpe_t* e)
{
    int v = e->cmd.verb;
    switch (v) {
    case FTPK_V_USER:
        do_user(e);
        break;
    case FTPK_V_PASS:
        do_pass(e);
        break;
    case FTPK_V_QUIT:
        ftpe_reply(e, 221, "Goodbye");
        e->pend = PE_CLOSE;
        break;
    case FTPK_V_NOOP:
        ftpe_reply(e, 200, "NOOP ok");
        break;
    case FTPK_V_SYST:
        ftpe_reply(e, 215, "UNIX Type: L8");
        break;
    case FTPK_V_FEAT:
        do_feat(e);
        break;
    case FTPK_V_OPTS:
        do_opts(e);
        break;
    case FTPK_V_HELP:
        ftpe_reply(e, 214, "The following commands are recognized:\n ABOR ACCT ALLO APPE AUTH CDUP CWD DELE EPRT EPSV FEAT HELP LIST MDTM MKD MLSD MLST MODE NLST NOOP OPTS PASS PASV PBSZ PORT PROT PWD QUIT REIN REST RETR RMD RNFR RNTO SIZE STAT STOR STRU SYST TYPE USER XCUP XCWD XMKD XPWD XRMD\nHelp OK");
        break;
    case FTPK_V_AUTH:
        do_auth(e);
        break;
    case FTPK_V_PBSZ: {
        size_t i;
        int ok = e->cmd.argn > 0 && e->cmd.argn <= 10;
        for (i = 0; i < e->cmd.argn; i++)
            ok = ok && e->cmd.arg[i] >= '0' && e->cmd.arg[i] <= '9';
        if (!e->tls_on)
            ftpe_reply(e, 503, "PBSZ requires a secure control connection");
        else if (!ok)
            ftpe_reply(e, 501, "Bad PBSZ argument");
        else {
            e->pbsz = 1;
            ftpe_reply(e, 200, "PBSZ=0");
        }
        break;
    }
    case FTPK_V_PROT:
        do_prot(e);
        break;
    case FTPK_V_ACCT:
    case FTPK_V_ALLO:
        ftpe_reply(e, 202, "Command not needed: ignored");
        break;
    case FTPK_V_REIN:
        logout(e);
        e->dmode = 0;
        e->ev |= EV_DATA_RESET;
        ftpe_reply(e, 220, "Service ready for new user");
        break;
    case FTPK_V_TYPE:
        do_type(e);
        break;
    case FTPK_V_STRU:
        if (is_word(e->cmd.arg, e->cmd.argn, "F"))
            ftpe_reply(e, 200, "Structure set to F");
        else if (is_word(e->cmd.arg, e->cmd.argn, "R") || is_word(e->cmd.arg, e->cmd.argn, "P"))
            ftpe_reply(e, 504, "Structure not supported");
        else
            ftpe_reply(e, 501, "Unrecognised STRU");
        break;
    case FTPK_V_MODE:
        if (is_word(e->cmd.arg, e->cmd.argn, "S"))
            ftpe_reply(e, 200, "Mode set to S");
        else if (is_word(e->cmd.arg, e->cmd.argn, "B") || is_word(e->cmd.arg, e->cmd.argn, "C") || is_word(e->cmd.arg, e->cmd.argn, "Z"))
            ftpe_reply(e, 504, "Mode not supported");
        else
            ftpe_reply(e, 501, "Unrecognised MODE");
        break;
    case FTPK_V_PWD:
    case FTPK_V_XPWD:
        ftpk_reply_path(&e->out, 257, e->cwd, e->cwdn, "is the current directory");
        break;
    case FTPK_V_REST: {
        uint64_t off = 0;
        int rc = ftpk_rest_parse(e->cmd.arg, e->cmd.argn, &off);
        char t[64];
        if (rc != FTPK_OK)
            ftpe_reply(e, 501, "Bad REST offset");
        else if (e->type_a && off)
            ftpe_reply(e, 504, "REST is not supported in ASCII mode");
        else {
            e->rest = off;
            snprintf(t, sizeof t, "Restarting at %llu. Send STOR or RETR", (unsigned long long)off);
            ftpe_reply(e, 350, t);
        }
        break;
    }
    case FTPK_V_PORT:
    case FTPK_V_EPRT:
        do_port(e, v == FTPK_V_EPRT);
        break;
    case FTPK_V_PASV:
    case FTPK_V_EPSV:
        do_pasv(e, v == FTPK_V_EPSV);
        break;
    case FTPK_V_ABOR:
        e->dmode = 0;
        e->ev |= EV_DATA_RESET;
        ftpe_reply(e, 225, "No transfer to abort");
        break;
    case FTPK_V_RETR:
        do_retr(e);
        break;
    case FTPK_V_STOR:
    case FTPK_V_APPE:
        do_stor(e, v == FTPK_V_APPE);
        break;
    case FTPK_V_LIST:
        do_list(e, LK_LIST);
        break;
    case FTPK_V_NLST:
        do_list(e, LK_NLST);
        break;
    case FTPK_V_MLSD:
        do_list(e, LK_MLSD);
        break;
    case FTPK_V_MLST:
        do_mlst(e);
        break;
    case FTPK_V_STAT:
        do_stat(e);
        break;
    case FTPK_V_CWD:
    case FTPK_V_XCWD:
    case FTPK_V_CDUP:
    case FTPK_V_XCUP:
    case FTPK_V_MKD:
    case FTPK_V_XMKD:
    case FTPK_V_RMD:
    case FTPK_V_XRMD:
    case FTPK_V_DELE:
    case FTPK_V_RNFR:
    case FTPK_V_RNTO:
    case FTPK_V_SIZE:
    case FTPK_V_MDTM:
        fs_simple(e);
        break;
    default:
        ftpe_reply(e, 502, "Command not implemented");
        break;
    }
}

static int resolve(ftpe_t* e)
{
    const uint8_t* a = e->cmd.arg;
    size_t n = e->cmd.argn;
    int v = e->cmd.verb, rc;
    if (v == FTPK_V_LIST || v == FTPK_V_NLST) {
        while (n && a[0] == '-') {
            while (n && a[0] != ' ') {
                a++;
                n--;
            }
            while (n && a[0] == ' ') {
                a++;
                n--;
            }
        }
    }
    if (v == FTPK_V_CDUP || v == FTPK_V_XCUP) {
        a = (const uint8_t*)"..";
        n = 2;
    }
    if (v == FTPK_V_STAT && !n)
        return 1;
    rc = ftpk_path_resolve(e->cwd, e->cwdn, a, n, e->path, sizeof e->path, &e->pathn);
    if (rc == FTPK_OK) {
        e->has_path = 1;
        return 1;
    }
    if (rc == FTPK_EESCAPE)
        ftpe_reply(e, 550, "Path is outside the root");
    else
        ftpe_reply(e, 553, "File name not allowed");
    return 0;
}

static void handle(ftpe_t* e, int rc)
{
    ftpk_cmd_t* c = &e->cmd;
    unsigned f, need;
    if (rc == FTPK_ELONG) {
        ftpe_reply(e, 500, "Command line too long");
        return;
    }
    if (rc != FTPK_OK || ftpk_cmd_parse(e->lx.line, e->lx.n, c) != FTPK_OK) {
        ftpe_reply(e, 500, "Syntax error, command unrecognized");
        return;
    }
    if (e->rnfr && c->verb != FTPK_V_RNTO) {
        free(e->rnfr);
        e->rnfr = NULL;
    }
    if (c->verb == FTPK_V_UNKNOWN) {
        ftpe_reply(e, 500, "Unknown command");
        return;
    }
    f = ftpk_verb_flags(c->verb);
    if ((f & FTPK_VA_NONE) && c->argn) {
        ftpe_reply(e, 501, "No argument allowed");
        return;
    }
    if ((f & FTPK_VA_REQ) && !c->argn) {
        ftpe_reply(e, 501, "Argument required");
        return;
    }
    if (!e->authed && (!(f & FTPK_VF_PRELOGIN) || (c->verb == FTPK_V_STAT && c->argn))) {
        ftpe_reply(e, 530, "Please login with USER and PASS");
        return;
    }
    if (e->rest_spent || !keeps_rest(c->verb))
        e->rest = 0;
    e->rest_spent = c->verb == FTPK_V_RETR || c->verb == FTPK_V_STOR || c->verb == FTPK_V_APPE;
    e->has_path = 0;
    if (((f & FTPK_VF_PATH) || c->verb == FTPK_V_CDUP || c->verb == FTPK_V_XCUP) && !resolve(e))
        return;
    need = perm_of(c->verb);
    if (need && !(e->perms & need)) {
        ftpe_reply(e, 550, "Permission denied");
        return;
    }
    if (e->cfg->has_cmd_hook && e->authed && c->verb != FTPK_V_QUIT && c->verb != FTPK_V_ABOR && c->verb != FTPK_V_NOOP) {
        e->pend = PE_HOOK;
        return;
    }
    exec(e);
}

void ftpe_resume(ftpe_t* e)
{
    int p = e->pend;
    e->pend = PE_NONE;
    if (p == PE_AUTH)
        auth_done(e);
    else if (p == PE_HOOK) {
        if (e->dec_ok)
            exec(e);
        else
            ftpe_reply(e, e->dec_code ? e->dec_code : 550, e->dec_text ? e->dec_text : "Permission denied");
    }
    if (e->dec_root) {
        wipe(e->dec_root);
        free(e->dec_root);
        e->dec_root = NULL;
    }
    free(e->dec_text);
    e->dec_text = NULL;
    e->dec_code = 0;
}

void ftpe_feed(ftpe_t* e, const uint8_t* p, size_t n, size_t* used)
{
    size_t off = 0;
    if (e->held && e->pend == PE_NONE) {
        e->held = 0;
        handle(e, e->held_rc);
    }
    while (off < n && !(e->ev & (EV_DELAY | EV_FATAL))) {
        size_t u = 0;
        int rc;
        if (e->pend == PE_XFER) {
            ftpk_cmd_t c;
            if (e->held)
                break;
            rc = ftpk_lex_feed(&e->lx, p + off, n - off, &u);
            off += u;
            if (rc == FTPK_NEED)
                break;
            if (rc == FTPK_OK && ftpk_cmd_parse(e->lx.line, e->lx.n, &c) == FTPK_OK && !c.argn) {
                if (c.verb == FTPK_V_ABOR) {
                    e->ev |= EV_ABORT;
                    continue;
                }
                if (c.verb == FTPK_V_STAT) {
                    e->ev |= EV_XSTAT;
                    continue;
                }
                if (c.verb == FTPK_V_QUIT) {
                    e->ev |= EV_QUIT_AFTER;
                    continue;
                }
            }
            e->held = 1;
            e->held_rc = rc;
            break;
        }
        if (e->pend != PE_NONE)
            break;
        rc = ftpk_lex_feed(&e->lx, p + off, n - off, &u);
        off += u;
        if (rc == FTPK_NEED)
            break;
        handle(e, rc);
        if (e->pend == PE_TLS) {
            off = n;
            break;
        }
    }
    *used = off;
}
#endif
