#include "core/dyn-childreg.h"

#define SE_BUFCAP 65536
#define SE_TMP_TEMPLATE ".dynajs-edit-XXXXXX"

typedef struct SeOptions {
    const char* fsep;
    const char* backup_ext;
    int active;
    int loop;
    int print;
    int sepc;
    int sep_given;
    int autosplit;
    int inplace;
} SeOptions;

typedef struct SeOut {
    uint8_t* buf;
    size_t n;
    int fd;
    int use_stdio;
    int err;
} SeOut;

typedef struct SeRd {
    uint8_t* buf;
    size_t cap, pos, end, scan;
    int fd;
    int eof;
    int emitted;
    int sepc;
} SeRd;

typedef struct SeRun {
    JSContext* ctx;
    const SeOptions* o;
    JSValue body;
    JSValue splitter;
    JSAtom a_line, a_n, a_file, a_fields;
    uint64_t nrec;
    SeOut* out;
} SeRun;

static char se_live_tmp[PATH_MAX];
static SeOut* se_cur_out;
static SeOut se_stdout_out = { NULL, 0, 1, 1, 0 };

static void se_cleanup_tmp(void)
{
    if (se_live_tmp[0]) {
        unlink(se_live_tmp);
        se_live_tmp[0] = '\0';
    }
}

static const int se_term_sigs[] = { SIGHUP, SIGINT, SIGQUIT, SIGTERM, SIGXCPU, SIGXFSZ };

static void se_on_term(int sig)
{
    if (se_live_tmp[0])
        unlink(se_live_tmp);
    signal(sig, SIG_DFL);
    raise(sig);
}

static void se_hook_signals(sigset_t* set)
{
    struct sigaction cur, sa;
    size_t i;
    memset(&sa, 0, sizeof sa);
    sa.sa_handler = se_on_term;
    sigemptyset(&sa.sa_mask);
    sigemptyset(set);
    dyn_childreg_set_chain(se_on_term);
    for (i = 0; i < sizeof se_term_sigs / sizeof se_term_sigs[0]; i++) {
        sigaddset(set, se_term_sigs[i]);
        if (sigaction(se_term_sigs[i], NULL, &cur) == 0 && !(cur.sa_flags & SA_SIGINFO) && cur.sa_handler == SIG_DFL)
            sigaction(se_term_sigs[i], &sa, NULL);
    }
}

static void se_perr(const char* what)
{
    fprintf(stderr, "dynajs: %s: %s\n", what, dyn_errstr(errno));
}

static int se_parse_record_sep(const char* digits, int* sepc)
{
    unsigned long v = 0;
    size_t i, n = strlen(digits);
    if (n == 0) {
        *sepc = 0;
        return 0;
    }
    for (i = 0; i < n; i++) {
        if (digits[i] < '0' || digits[i] > '7')
            return -1;
        if (v <= 0xffff)
            v = v * 8 + (unsigned long)(digits[i] - '0');
    }
    if (v == 0) {
        fprintf(stderr, "dynajs: -00 (paragraph mode) is not supported\n");
        return -1;
    }
    *sepc = v > 0377 ? -1 : (int)v;
    return 0;
}

static int se_out_flush(SeOut* o)
{
    size_t off = 0;
    while (off < o->n) {
        ssize_t w = write(o->fd, o->buf + off, o->n - off);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            o->err = errno;
            o->n = 0;
            return -1;
        }
        off += (size_t)w;
    }
    o->n = 0;
    return 0;
}

static int se_out_put(SeOut* o, const void* p, size_t n)
{
    if (o->err)
        return -1;
    if (n == 0)
        return 0;
    if (o->use_stdio) {
        if (fwrite(p, 1, n, stdout) != n) {
            o->err = errno ? errno : EIO;
            return -1;
        }
        return 0;
    }
    if (o->n + n > SE_BUFCAP) {
        if (se_out_flush(o) < 0)
            return -1;
    }
    if (n >= SE_BUFCAP) {
        o->n = 0;
        {
            size_t off = 0;
            while (off < n) {
                ssize_t w = write(o->fd, (const uint8_t*)p + off, n - off);
                if (w < 0) {
                    if (errno == EINTR)
                        continue;
                    o->err = errno;
                    return -1;
                }
                off += (size_t)w;
            }
        }
        return 0;
    }
    memcpy(o->buf + o->n, p, n);
    o->n += n;
    return 0;
}

static int se_seq_len(const uint8_t* s, size_t n)
{
    uint8_t c = s[0];
    if (c >= 0xC2 && c <= 0xDF)
        return n >= 2 && (s[1] & 0xC0) == 0x80 ? 2 : 0;
    if (c >= 0xE0 && c <= 0xEF) {
        uint8_t lo = 0x80, hi = 0xBF;
        if (n < 3)
            return 0;
        if (c == 0xE0)
            lo = 0xA0;
        else if (c == 0xED)
            hi = 0x9F;
        if (s[1] < lo || s[1] > hi || (s[2] & 0xC0) != 0x80)
            return 0;
        return 3;
    }
    if (c >= 0xF0 && c <= 0xF4) {
        uint8_t lo = 0x80, hi = 0xBF;
        if (n < 4)
            return 0;
        if (c == 0xF0)
            lo = 0x90;
        else if (c == 0xF4)
            hi = 0x8F;
        if (s[1] < lo || s[1] > hi || (s[2] & 0xC0) != 0x80 || (s[3] & 0xC0) != 0x80)
            return 0;
        return 4;
    }
    return 0;
}

static uint32_t se_seq_cp(const uint8_t* s, int l)
{
    if (l == 2)
        return (uint32_t)(s[0] & 0x1F) << 6 | (s[1] & 0x3F);
    if (l == 3)
        return (uint32_t)(s[0] & 0x0F) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3F);
    return (uint32_t)(s[0] & 0x07) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 | (s[3] & 0x3F);
}

static JSValue se_new_string(JSContext* ctx, const uint8_t* s, size_t n)
{
    size_t i = 0, units = 0;
    int wide = 0, ascii = 1;
    JSValue v;
    char* b8;
    uint16_t* b16;

    if (n == 0)
        return JS_NewStringLen(ctx, "", 0);
    for (i = 0; i < n; i++) {
        if (s[i] >= 0x80) {
            ascii = 0;
            break;
        }
    }
    if (ascii) {
        v = JS_NewString8Buf(ctx, n, &b8);
        if (JS_IsException(v))
            return v;
        memcpy(b8, s, n);
        return v;
    }
    for (i = 0; i < n;) {
        int l = s[i] < 0x80 ? 1 : se_seq_len(s + i, n - i);
        if (l == 0) {
            wide = 1;
            units++;
            i++;
        } else {
            if (l == 4) {
                wide = 1;
                units += 2;
            } else {
                if (l == 3 || s[i] > 0xC3)
                    wide = 1;
                units++;
            }
            i += (size_t)l;
        }
    }
    if (!wide) {
        v = JS_NewString8Buf(ctx, units, &b8);
        if (JS_IsException(v))
            return v;
        for (i = 0; i < n;) {
            if (s[i] < 0x80) {
                *b8++ = (char)s[i++];
            } else {
                *b8++ = (char)se_seq_cp(s + i, 2);
                i += 2;
            }
        }
        return v;
    }
    v = JS_NewString16Buf(ctx, units, &b16);
    if (JS_IsException(v))
        return v;
    for (i = 0; i < n;) {
        int l = s[i] < 0x80 ? 1 : se_seq_len(s + i, n - i);
        if (l == 0) {
            *b16++ = (uint16_t)(0xDC00 + s[i]);
            i++;
        } else if (l == 1) {
            *b16++ = s[i++];
        } else {
            uint32_t cp = se_seq_cp(s + i, l);
            if (cp >= 0x10000) {
                cp -= 0x10000;
                *b16++ = (uint16_t)(0xD800 + (cp >> 10));
                *b16++ = (uint16_t)(0xDC00 + (cp & 0x3FF));
            } else {
                *b16++ = (uint16_t)cp;
            }
            i += (size_t)l;
        }
    }
    return v;
}

static int se_emit_wtf8(SeOut* o, const uint8_t* s, size_t n)
{
    size_t i = 0, run = 0;
    while (i < n) {
        const uint8_t* e = memchr(s + i, 0xED, n - i);
        size_t at = e ? (size_t)(e - s) : n;
        run = at - i;
        if (run && se_out_put(o, s + i, run) < 0)
            return -1;
        i = at;
        if (i >= n)
            break;
        if (i + 2 < n && s[i + 1] >= 0xA0 && s[i + 1] <= 0xBF && (s[i + 2] & 0xC0) == 0x80) {
            if (s[i + 1] == 0xB2 || s[i + 1] == 0xB3) {
                uint32_t cp = se_seq_cp(s + i, 3);
                uint8_t b = (uint8_t)(cp - 0xDC00);
                if (b >= 0x80) {
                    if (se_out_put(o, &b, 1) < 0)
                        return -1;
                    i += 3;
                    continue;
                }
            }
            if (se_out_put(o, "\xEF\xBF\xBD", 3) < 0)
                return -1;
            i += 3;
            continue;
        }
        if (se_out_put(o, s + i, 1) < 0)
            return -1;
        i++;
    }
    return 0;
}

static int se_put_value(JSContext* ctx, SeOut* o, JSValueConst val)
{
    JSValue s;
    const uint8_t* nb;
    size_t len = 0, i;
    int rc = 0;

    if (JS_IsNull(val) || JS_IsUndefined(val))
        return 0;
    if (JS_IsString(val)) {
        s = JS_DupValue(ctx, val);
    } else {
        s = JS_ToString(ctx, val);
        if (JS_IsException(s))
            return -1;
    }
    nb = JS_GetNarrowStringBytes(ctx, s, &len);
    if (nb) {
        for (i = 0; i < len && rc == 0;) {
            size_t j = i;
            while (j < len && nb[j] < 0x80)
                j++;
            if (j > i) {
                rc = se_out_put(o, nb + i, j - i);
                i = j;
            }
            if (rc == 0 && i < len) {
                uint8_t two[2];
                two[0] = (uint8_t)(0xC0 | (nb[i] >> 6));
                two[1] = (uint8_t)(0x80 | (nb[i] & 0x3F));
                rc = se_out_put(o, two, 2);
                i++;
            }
        }
    } else {
        const char* cs = JS_ToCStringLen2(ctx, &len, s, 0);
        if (!cs) {
            JS_FreeValue(ctx, s);
            return -1;
        }
        rc = se_emit_wtf8(o, (const uint8_t*)cs, len);
        JS_FreeCString(ctx, cs);
    }
    JS_FreeValue(ctx, s);
    if (rc < 0 && !JS_HasException(ctx)) {
        errno = o->err;
        JS_ThrowInternalError(ctx, "write failed: %s", dyn_errstr(o->err));
    }
    return rc;
}

static JSValue se_js_write(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv)
{
    int i;
    (void)this_val;
    for (i = 0; i < argc; i++) {
        if (se_put_value(ctx, se_cur_out, argv[i]) < 0)
            return JS_EXCEPTION;
    }
    return JS_UNDEFINED;
}

static int se_rd_grow(SeRd* r)
{
    size_t ncap;
    uint8_t* nb;
    if (r->cap >= DYN_MAX_INPUT) {
        errno = EFBIG;
        return -1;
    }
    ncap = r->cap * 2;
    if (ncap > DYN_MAX_INPUT)
        ncap = DYN_MAX_INPUT;
    nb = realloc(r->buf, ncap);
    if (!nb) {
        errno = ENOMEM;
        return -1;
    }
    r->buf = nb;
    r->cap = ncap;
    return 0;
}

static int se_rd_fill(SeRd* r)
{
    ssize_t n;
    if (r->pos == r->end) {
        r->pos = r->end = r->scan = 0;
    } else if (r->pos > 0 && r->cap - r->end < SE_BUFCAP / 2) {
        memmove(r->buf, r->buf + r->pos, r->end - r->pos);
        r->scan -= r->pos;
        r->end -= r->pos;
        r->pos = 0;
    }
    if (r->end == r->cap && se_rd_grow(r) < 0)
        return -1;
    for (;;) {
        n = read(r->fd, r->buf + r->end, r->cap - r->end);
        if (n < 0 && errno == EINTR)
            continue;
        break;
    }
    if (n < 0)
        return -1;
    if (n == 0)
        r->eof = 1;
    r->end += (size_t)n;
    return 0;
}

static int se_rd_next(SeRd* r, const uint8_t** rec, size_t* len)
{
    for (;;) {
        if (r->sepc >= 0) {
            const uint8_t* hit = r->scan < r->end ? memchr(r->buf + r->scan, r->sepc, r->end - r->scan) : NULL;
            if (hit) {
                size_t at = (size_t)(hit - r->buf) + 1;
                *rec = r->buf + r->pos;
                *len = at - r->pos;
                r->pos = r->scan = at;
                return 1;
            }
            r->scan = r->end;
        }
        if (r->eof) {
            if (r->sepc < 0 && !r->emitted) {
                r->emitted = 1;
                *rec = r->buf + r->pos;
                *len = r->end - r->pos;
                r->pos = r->scan = r->end;
                return 1;
            }
            if (r->end > r->pos) {
                *rec = r->buf + r->pos;
                *len = r->end - r->pos;
                r->pos = r->scan = r->end;
                return 1;
            }
            return 0;
        }
        if (se_rd_fill(r) < 0)
            return -1;
    }
}

static int se_set_global(SeRun* run, JSAtom a, JSValue v)
{
    JSValue g = JS_GetGlobalObject(run->ctx);
    int rc = JS_SetProperty(run->ctx, g, a, v);
    JS_FreeValue(run->ctx, g);
    return rc < 0 ? -1 : 0;
}

static int se_one_record(SeRun* run, const uint8_t* rec, size_t len)
{
    JSContext* ctx = run->ctx;
    JSValue line, ret, g, cur;
    int rc;

    line = se_new_string(ctx, rec, len);
    if (JS_IsException(line))
        return -1;
    if (run->o->autosplit) {
        JSValue fields = JS_Call(ctx, run->splitter, JS_UNDEFINED, 1, (JSValueConst*)&line);
        if (JS_IsException(fields)) {
            JS_FreeValue(ctx, line);
            return -1;
        }
        if (se_set_global(run, run->a_fields, fields) < 0) {
            JS_FreeValue(ctx, line);
            return -1;
        }
    }
    if (se_set_global(run, run->a_line, line) < 0)
        return -1;
    run->nrec++;
    if (se_set_global(run, run->a_n, JS_NewFloat64(ctx, (double)run->nrec)) < 0)
        return -1;
    ret = JS_Call(ctx, run->body, JS_UNDEFINED, 0, NULL);
    if (JS_IsException(ret))
        return -1;
    JS_FreeValue(ctx, ret);
    if (!run->o->print)
        return 0;
    g = JS_GetGlobalObject(ctx);
    cur = JS_GetProperty(ctx, g, run->a_line);
    JS_FreeValue(ctx, g);
    if (JS_IsException(cur))
        return -1;
    rc = se_put_value(ctx, run->out, cur);
    JS_FreeValue(ctx, cur);
    return rc;
}

static int se_stream(SeRun* run, int fd, const char* name)
{
    SeRd r;
    const uint8_t* rec;
    size_t len;
    int rc;
    JSValue fname;

    memset(&r, 0, sizeof(r));
    r.fd = fd;
    r.sepc = run->o->sepc;
    r.cap = SE_BUFCAP;
    if (r.sepc < 0) {
        struct stat st;
        if (fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0 && (uint64_t)st.st_size < DYN_MAX_INPUT)
            r.cap = (size_t)st.st_size + 1 > SE_BUFCAP ? (size_t)st.st_size + 1 : SE_BUFCAP;
    }
    r.buf = malloc(r.cap);
    if (!r.buf) {
        errno = ENOMEM;
        se_perr(name);
        return -1;
    }
    fname = JS_NewString(run->ctx, name);
    if (JS_IsException(fname) || se_set_global(run, run->a_file, fname) < 0) {
        free(r.buf);
        return -1;
    }
    while ((rc = se_rd_next(&r, &rec, &len)) > 0) {
        if (se_one_record(run, rec, len) < 0) {
            if (JS_HasException(run->ctx))
                js_std_dump_error(run->ctx);
            else if (run->out->err) {
                errno = run->out->err;
                se_perr("write");
            }
            free(r.buf);
            return -1;
        }
    }
    free(r.buf);
    if (rc < 0) {
        se_perr(name);
        return -1;
    }
    return 0;
}

static int se_split_path(const char* tgt, char* dir, size_t cap)
{
    const char* slash = strrchr(tgt, '/');
    size_t n = slash ? (size_t)(slash - tgt) : 0;
    if (!slash || n >= cap)
        return -1;
    if (n == 0)
        n = 1;
    memcpy(dir, tgt, n);
    dir[n] = '\0';
    return 0;
}

static int se_check_inplace(const char* path, char* tgt, size_t cap, struct stat* st)
{
    char dir[PATH_MAX];
    char real[PATH_MAX];
    if (!realpath(path, real)) {
        se_perr(path);
        return -1;
    }
    if (strlen(real) >= cap) {
        errno = ENAMETOOLONG;
        se_perr(path);
        return -1;
    }
    memcpy(tgt, real, strlen(real) + 1);
    if (stat(tgt, st) < 0) {
        se_perr(path);
        return -1;
    }
    if (!S_ISREG(st->st_mode)) {
        fprintf(stderr, "dynajs: %s: not a regular file\n", path);
        return -1;
    }
    if (faccessat(AT_FDCWD, tgt, R_OK, AT_EACCESS) < 0) {
        se_perr(path);
        return -1;
    }
    if (faccessat(AT_FDCWD, tgt, W_OK, AT_EACCESS) < 0) {
        se_perr(path);
        return -1;
    }
    if (se_split_path(tgt, dir, sizeof(dir)) < 0) {
        errno = ENAMETOOLONG;
        se_perr(path);
        return -1;
    }
    if (faccessat(AT_FDCWD, dir, W_OK | X_OK, AT_EACCESS) < 0) {
        se_perr(dir);
        return -1;
    }
    return 0;
}

static int se_sync_dir(const char* dir)
{
    int fd = open(dir, O_RDONLY | O_CLOEXEC);
    int rc;
    if (fd < 0)
        return -1;
    rc = fsync(fd);
    if (rc < 0 && (errno == EINVAL || errno == ENOTSUP))
        rc = 0;
    close(fd);
    return rc;
}

static int se_edit_file(SeRun* run, const char* path)
{
    char tgt[PATH_MAX], dir[PATH_MAX], bak[PATH_MAX], tmp[PATH_MAX];
    struct stat st;
    SeOut out;
    sigset_t sigs, old;
    int in = -1, tfd = -1, rc = -1, n;

    if (se_check_inplace(path, tgt, sizeof(tgt), &st) < 0)
        return -1;
    if (se_split_path(tgt, dir, sizeof(dir)) < 0)
        return -1;
    n = snprintf(tmp, sizeof(tmp), "%s/%s", strcmp(dir, "/") == 0 ? "" : dir, SE_TMP_TEMPLATE);
    if (n < 0 || (size_t)n >= sizeof(tmp)) {
        errno = ENAMETOOLONG;
        se_perr(path);
        return -1;
    }
    bak[0] = '\0';
    if (run->o->backup_ext && run->o->backup_ext[0]) {
        n = snprintf(bak, sizeof(bak), "%s%s", tgt, run->o->backup_ext);
        if (n < 0 || (size_t)n >= sizeof(bak)) {
            errno = ENAMETOOLONG;
            se_perr(path);
            return -1;
        }
    }
    in = open(tgt, O_RDONLY | O_CLOEXEC);
    if (in < 0) {
        se_perr(path);
        return -1;
    }
    se_hook_signals(&sigs);
    sigprocmask(SIG_BLOCK, &sigs, &old);
    tfd = mkstemp(tmp);
    if (tfd >= 0)
        snprintf(se_live_tmp, sizeof(se_live_tmp), "%s", tmp);
    n = errno;
    sigprocmask(SIG_SETMASK, &old, NULL);
    errno = n;
    if (tfd < 0) {
        se_perr(path);
        close(in);
        return -1;
    }
    fcntl(tfd, F_SETFD, FD_CLOEXEC);
    memset(&out, 0, sizeof(out));
    out.fd = tfd;
    out.buf = malloc(SE_BUFCAP);
    if (!out.buf) {
        errno = ENOMEM;
        se_perr(path);
        goto done;
    }
    if (fchown(tfd, st.st_uid, st.st_gid) < 0 && errno != EPERM) {
        se_perr(path);
        goto done;
    }
    if (fchmod(tfd, st.st_mode & 07777) < 0) {
        se_perr(path);
        goto done;
    }
    run->out = &out;
    se_cur_out = &out;
    if (se_stream(run, in, path) < 0)
        goto done;
    if (se_out_flush(&out) < 0) {
        errno = out.err;
        se_perr(path);
        goto done;
    }
    if (fsync(tfd) < 0) {
        se_perr(path);
        goto done;
    }
    if (bak[0] && link(tgt, bak) < 0) {
        if (errno != EEXIST || unlink(bak) < 0 || link(tgt, bak) < 0) {
            se_perr(bak);
            goto done;
        }
    }
    if (rename(tmp, tgt) < 0) {
        se_perr(path);
        goto done;
    }
    se_live_tmp[0] = '\0';
    rc = 0;
    if (se_sync_dir(dir) < 0) {
        se_perr(dir);
        rc = -1;
    }
done:
    run->out = &se_stdout_out;
    se_cur_out = &se_stdout_out;
    free(out.buf);
    close(tfd);
    close(in);
    se_cleanup_tmp();
    return rc;
}

static int se_check_readable(const char* path)
{
    struct stat st;
    if (stat(path, &st) < 0) {
        se_perr(path);
        return -1;
    }
    if (faccessat(AT_FDCWD, path, R_OK, AT_EACCESS) < 0) {
        se_perr(path);
        return -1;
    }
    return 0;
}

static int se_pass_stdio(SeRun* run, const char* path)
{
    int fd = 0, rc;
    if (strcmp(path, "-") != 0) {
        fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0) {
            se_perr(path);
            return -1;
        }
    }
    rc = se_stream(run, fd, path);
    if (fd != 0)
        close(fd);
    return rc;
}

static int se_run(JSContext* ctx, const SeOptions* o, const char* body, int nfiles, char** files)
{
    SeRun run;
    char* src;
    JSValue g, w, helper, args[2];
    char tgt[PATH_MAX];
    struct stat st;
    int i, rc = 1;
    size_t blen = strlen(body);

    memset(&run, 0, sizeof(run));
    run.ctx = ctx;
    run.o = o;
    run.body = JS_UNDEFINED;
    run.splitter = JS_UNDEFINED;
    run.out = &se_stdout_out;
    se_cur_out = &se_stdout_out;
    if (!o->inplace)
        signal(SIGPIPE, SIG_DFL);
    src = malloc(blen + 16);
    if (!src) {
        fprintf(stderr, "dynajs: out of memory\n");
        return 1;
    }
    memcpy(src, "(function(){", 12);
    memcpy(src + 12, body, blen);
    memcpy(src + 12 + blen, "\n})", 4);
    run.body = JS_Eval(ctx, src, blen + 15, "<cmdline>", JS_EVAL_TYPE_GLOBAL);
    free(src);
    if (JS_IsException(run.body)) {
        js_std_dump_error(ctx);
        return 1;
    }
    run.a_line = JS_NewAtom(ctx, "$_");
    run.a_n = JS_NewAtom(ctx, "$N");
    run.a_file = JS_NewAtom(ctx, "$FILE");
    run.a_fields = JS_NewAtom(ctx, "$F");
    if (run.a_line == JS_ATOM_NULL || run.a_n == JS_ATOM_NULL || run.a_file == JS_ATOM_NULL || run.a_fields == JS_ATOM_NULL) {
        js_std_dump_error(ctx);
        goto out;
    }
    if (o->autosplit) {
        static const char helper_src[] =
            "(function(sc,fs){var sep=sc<0?'':String.fromCharCode(sc<128?sc:0xDC00+sc);"
            "return function(s){if(sep!==''&&s.endsWith(sep))s=s.slice(0,s.length-sep.length);"
            "if(fs===null){s=s.replace(/^[ \\t\\n\\r\\v\\f]+|[ \\t\\n\\r\\v\\f]+$/g,'');"
            "return s===''?[]:s.split(/[ \\t\\n\\r\\v\\f]+/);}return s.split(fs);};})";
        helper = JS_Eval(ctx, helper_src, sizeof(helper_src) - 1, "<stredit>", JS_EVAL_TYPE_GLOBAL);
        if (JS_IsException(helper)) {
            js_std_dump_error(ctx);
            goto out;
        }
        args[0] = JS_NewInt32(ctx, o->sepc);
        args[1] = o->fsep ? JS_NewString(ctx, o->fsep) : JS_NULL;
        if (JS_IsException(args[1])) {
            JS_FreeValue(ctx, helper);
            js_std_dump_error(ctx);
            goto out;
        }
        run.splitter = JS_Call(ctx, helper, JS_UNDEFINED, 2, (JSValueConst*)args);
        JS_FreeValue(ctx, helper);
        JS_FreeValue(ctx, args[1]);
        if (JS_IsException(run.splitter)) {
            js_std_dump_error(ctx);
            goto out;
        }
    }
    g = JS_GetGlobalObject(ctx);
    w = JS_NewCFunction(ctx, se_js_write, "$write", 1);
    if (JS_IsException(w) || JS_DefinePropertyValueStr(ctx, g, "$write", w, JS_PROP_C_W_E) < 0) {
        JS_FreeValue(ctx, g);
        js_std_dump_error(ctx);
        goto out;
    }
    JS_FreeValue(ctx, g);
    atexit(se_cleanup_tmp);

    if (o->inplace) {
        if (nfiles == 0) {
            fprintf(stderr, "dynajs: --in-place needs at least one file\n");
            rc = 2;
            goto out;
        }
        for (i = 0; i < nfiles; i++) {
            if (strcmp(files[i], "-") == 0) {
                fprintf(stderr, "dynajs: --in-place cannot edit standard input\n");
                rc = 2;
                goto out;
            }
            if (se_check_inplace(files[i], tgt, sizeof(tgt), &st) < 0)
                goto out;
        }
        for (i = 0; i < nfiles; i++) {
            if (se_edit_file(&run, files[i]) < 0)
                goto out;
        }
    } else if (nfiles == 0) {
        if (se_stream(&run, 0, "-") < 0)
            goto out;
    } else {
        for (i = 0; i < nfiles; i++) {
            if (strcmp(files[i], "-") != 0 && se_check_readable(files[i]) < 0)
                goto out;
        }
        for (i = 0; i < nfiles; i++) {
            if (se_pass_stdio(&run, files[i]) < 0)
                goto out;
        }
    }
    if (fflush(stdout) != 0 || se_stdout_out.err) {
        errno = se_stdout_out.err ? se_stdout_out.err : errno;
        se_perr("write");
        goto out;
    }
    rc = 0;
out:
    JS_FreeAtom(ctx, run.a_line);
    JS_FreeAtom(ctx, run.a_n);
    JS_FreeAtom(ctx, run.a_file);
    JS_FreeAtom(ctx, run.a_fields);
    JS_FreeValue(ctx, run.body);
    JS_FreeValue(ctx, run.splitter);
    return rc;
}
