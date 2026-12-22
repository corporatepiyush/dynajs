#include "log-internal.h"
#include "dyna-aio.h"
#include "../../core/dyn-errstr.h"
#include "../../core/dyn-prng.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_LOG)

#define DYN_LOG_FILE_MODE 0640
#define DYN_LOG_DIR_MODE 0750
#define DYN_LOG_PATH_MAX 4096

// Refcounted file descriptor wrapper; closed only when all in-flight worker ops drop their ref.
struct dyn_log_fd {
    int fd;
    int refs;
};

enum {
    DYN_LOG_OP_WRITE = 0,
    DYN_LOG_OP_ROTATE = 1
};

// Serialized per-sink I/O operation; owned by the sink queue until popped and freed by the worker.
struct dyn_log_op {
    struct dyn_log_op* next;
    char* data;
    size_t len;
    size_t cap;
    int64_t now;
    int64_t period_ms;
    int kind;
    int pad;
};

// Offloaded worker job; holds one sink ref and one reactor ref until done or reactor reap.
typedef struct dyn_log_job {
    dyn_log_sink_t* sink;
    JSRuntime* rt;
    struct dyn_log_job* prev;
    struct dyn_log_job* next;
    int worked;
    int pad;
} dyn_log_job_t;

static dyn_log_sink_t* dyn_sinks DYN_GUARDED_BY(dyn_log_mu);
static _Thread_local dyn_log_job_t* dyn_log_jobs;

static inline void dyn_cond_wait(pthread_cond_t* cv, DynMutex* mu) DYN_REQUIRES(mu) DYN_NO_TSA
{
    pthread_cond_wait(cv, &mu->m);
}

static void dyn_log_fd_close_raw(int fd)
{
    if (fd >= 0)
        close(fd);
}

static dyn_log_fd_t* dyn_log_fd_new(int fd)
{
    dyn_log_fd_t* f = (dyn_log_fd_t*)malloc(sizeof *f);
    if (!f)
        return NULL;
    f->fd = fd;
    f->refs = 1;
    return f;
}

DYN_REQUIRES(dyn_log_mu) static int dyn_log_fd_release_locked(dyn_log_fd_t* f)
{
    int fd;
    if (!f)
        return -1;
    if (--f->refs > 0)
        return -1;
    fd = f->fd;
    free(f);
    return fd;
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_write_failed(dyn_log_sink_t* s, int fd)
{
    char msg[192];
    int w;
    s->write_errors++;
    if (s->write_errors != 1 || fd == STDERR_FILENO)
        return;
    w = snprintf(msg, sizeof msg,
        "dyna:log: write to %s failed (%s); log lines are being lost\n",
        s->active ? s->active : (s->path ? s->path : "?"),
        dyn_errstr(errno));
    if (w > 0)
        dyn_write_stderr(msg, (size_t)w);
}

static int dyn_mkdir_p(const char* path)
{
    char tmp[DYN_LOG_PATH_MAX];
    size_t n = strlen(path);
    char* p;
    if (n == 0 || n >= sizeof tmp) {
        errno = ENAMETOOLONG;
        return -1;
    }
    memcpy(tmp, path, n + 1);
    while (n > 1 && tmp[n - 1] == '/')
        tmp[--n] = '\0';
    for (p = tmp + 1; *p; p++) {
        if (*p == '/') {
            *p = '\0';
            if (mkdir(tmp, DYN_LOG_DIR_MODE) != 0 && errno != EEXIST)
                return -1;
            *p = '/';
        }
    }
    if (mkdir(tmp, DYN_LOG_DIR_MODE) != 0 && errno != EEXIST)
        return -1;
    return 0;
}

static const char* dyn_split_dir(const char* path, char* dir, size_t cap)
{
    const char* slash = strrchr(path, '/');
    size_t n;
    if (!slash) {
        dir[0] = '\0';
        return path;
    }
    n = (size_t)(slash - path);
    if (n >= cap)
        n = cap - 1;
    memcpy(dir, path, n);
    dir[n] = '\0';
    return slash + 1;
}

static int64_t dyn_period_of(int64_t freq_ms, int64_t now)
{
    return now - now % freq_ms;
}

static void dyn_fmt_date(int64_t period_ms, int hourly, char* out, size_t cap)
{
    time_t t = (time_t)(period_ms / 1000);
    struct tm tmv;
    if (!gmtime_r(&t, &tmv))
        memset(&tmv, 0, sizeof tmv);
    if (hourly)
        snprintf(out, cap, "%04d-%02d-%02dT%02d",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour);
    else
        snprintf(out, cap, "%04d-%02d-%02d",
            tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday);
}

static int dyn_sink_name(const dyn_log_sink_t* s, int64_t period_ms, unsigned n,
    char* out, size_t cap)
{
    char date[32];
    int w;
    date[0] = '\0';
    if (s->named_date)
        dyn_fmt_date(period_ms, s->freq_ms == 3600000, date, sizeof date);
    if (s->named_date && s->numbered)
        w = snprintf(out, cap, "%s.%s.%u%s", s->base, date, n, s->ext);
    else if (s->named_date)
        w = snprintf(out, cap, "%s.%s%s", s->base, date, s->ext);
    else if (s->numbered)
        w = snprintf(out, cap, "%s.%u%s", s->base, n, s->ext);
    else
        w = snprintf(out, cap, "%s%s", s->base, s->ext);
    return (w < 0 || (size_t)w >= cap) ? -1 : 0;
}

static unsigned dyn_sink_scan_max_n(const dyn_log_sink_t* s, int64_t period_ms)
{
    char dir[DYN_LOG_PATH_MAX];
    char date[32];
    const char* bn = dyn_split_dir(s->base, dir, sizeof dir);
    size_t bnl = strlen(bn), dl = 0;
    unsigned maxn = 0;
    DIR* d = opendir(dir[0] ? dir : ".");
    struct dirent* de;

    if (s->named_date) {
        dyn_fmt_date(period_ms, s->freq_ms == 3600000, date, sizeof date);
        dl = strlen(date);
    }
    if (!d)
        return 0;
    while ((de = readdir(d)) != NULL) {
        const char* mid = de->d_name + bnl;
        unsigned v = 0;
        int digits = 0;
        if (strncmp(de->d_name, bn, bnl) != 0 || *mid != '.')
            continue;
        mid++;
        if (dl) {
            if (strncmp(mid, date, dl) != 0 || mid[dl] != '.')
                continue;
            mid += dl + 1;
        }
        while (*mid >= '0' && *mid <= '9') {
            v = v * 10u + (unsigned)(*mid - '0');
            mid++;
            digits++;
        }
        if (digits && strcmp(mid, s->ext) == 0 && v > maxn)
            maxn = v;
    }
    closedir(d);
    return maxn;
}

static int dyn_sink_open_numbered(const dyn_log_sink_t* s, int64_t period_ms,
    char* out, size_t cap)
{
    unsigned start = dyn_sink_scan_max_n(s, period_ms);
    unsigned n;
    for (n = start + 1; n < start + 4096; n++) {
        int fd;
        if (dyn_sink_name(s, period_ms, n, out, cap) < 0)
            return -1;
        fd = open(out, O_WRONLY | O_CREAT | O_EXCL | O_APPEND | O_CLOEXEC | O_NOFOLLOW,
            DYN_LOG_FILE_MODE);
        if (fd >= 0)
            return fd;
        if (errno != EEXIST)
            return -1;
    }
    errno = EEXIST;
    return -1;
}

static void dyn_sink_update_symlink(const char* link_path, const char* active_path)
{
    char dir[DYN_LOG_PATH_MAX];
    char tmp_bn[512];
    const char* link_bn = dyn_split_dir(link_path, dir, sizeof dir);
    const char* target_bn = strrchr(active_path, '/');
    uint64_t rnd = 0;
    int dirfd, w;

    target_bn = target_bn ? target_bn + 1 : active_path;
    dirfd = open(dir[0] ? dir : ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dirfd < 0)
        return;
    if (dyn_os_entropy(&rnd, sizeof rnd) == 0) {
        w = snprintf(tmp_bn, sizeof tmp_bn, ".%s.%016llx.lnk",
            link_bn, (unsigned long long)rnd);
        if (w > 0 && (size_t)w < sizeof tmp_bn && symlinkat(target_bn, dirfd, tmp_bn) == 0) {
            if (renameat(dirfd, tmp_bn, dirfd, link_bn) != 0)
                (void)unlinkat(dirfd, tmp_bn, 0);
        }
    }
    close(dirfd);
}

static void dyn_sink_prune(const dyn_log_sink_t* s, const char* active_path)
{
    char dir[DYN_LOG_PATH_MAX];
    const char* bn;
    size_t bnl, extl;
    DIR* d;
    typedef struct {
        char* name;
        char date[32];
        long num;
    } dyn_rot_t;
    dyn_rot_t* ents = NULL;
    int cnt = 0, cap = 256, i, dfd = -1;
    struct dirent* de;
    const char* abn2 = active_path ? strrchr(active_path, '/') : NULL;

    if (!s->keep_count || !s->base)
        return;
    bn = dyn_split_dir(s->base, dir, sizeof dir);
    bnl = strlen(bn);
    extl = strlen(s->ext);
    abn2 = active_path ? (abn2 ? abn2 + 1 : active_path) : NULL;
    d = opendir(dir[0] ? dir : ".");
    if (d) {
        dfd = dirfd(d);
        ents = (dyn_rot_t*)calloc((size_t)cap, sizeof *ents);
        while ((de = readdir(d)) != NULL) {
            const char *mid, *dot;
            size_t mlen, k;
            if (ents && cnt >= cap) {
                dyn_rot_t* ne;
                if (cap >= 4096)
                    continue;
                ne = (dyn_rot_t*)realloc(ents, (size_t)(cap * 2) * sizeof *ne);
                if (!ne)
                    continue;
                ents = ne;
                cap *= 2;
            }
            if (abn2 && strcmp(de->d_name, abn2) == 0)
                continue;
            if (strncmp(de->d_name, bn, bnl) != 0 || de->d_name[bnl] != '.')
                continue;
            mlen = strlen(de->d_name);
            if (mlen < bnl + 1 + extl || strcmp(de->d_name + mlen - extl, s->ext) != 0)
                continue;
            mid = de->d_name + bnl + 1;
            mlen -= bnl + 1 + extl;
            if (!mlen)
                continue;
            for (k = 0; k < mlen; k++) {
                char c = mid[k];
                if (!((c >= '0' && c <= '9') || c == '-' || c == 'T' || c == '.'))
                    break;
            }
            if (k != mlen)
                continue;
            if (!ents)
                continue;
            dot = memchr(mid, '.', mlen);
            ents[cnt].name = strdup(de->d_name);
            if (!ents[cnt].name)
                continue;
            if (s->named_date && !s->numbered) {
                size_t dl = mlen;
                if (dl >= sizeof ents[cnt].date)
                    dl = sizeof ents[cnt].date - 1;
                memcpy(ents[cnt].date, mid, dl);
                ents[cnt].date[dl] = '\0';
                ents[cnt].num = 0;
            } else if (dot) {
                size_t dl = (size_t)(dot - mid);
                if (dl >= sizeof ents[cnt].date)
                    dl = sizeof ents[cnt].date - 1;
                memcpy(ents[cnt].date, mid, dl);
                ents[cnt].date[dl] = '\0';
                ents[cnt].num = strtol(dot + 1, NULL, 10);
            } else {
                ents[cnt].date[0] = '\0';
                ents[cnt].num = strtol(mid, NULL, 10);
            }
            cnt++;
        }
        if (ents && cnt > s->keep_count) {
            int over = cnt - s->keep_count;
            for (i = 1; i < cnt; i++) {
                dyn_rot_t key = ents[i];
                int j = i - 1;
                while (j >= 0 && (strcmp(ents[j].date, key.date) > 0 || (strcmp(ents[j].date, key.date) == 0 && ents[j].num > key.num))) {
                    ents[j + 1] = ents[j];
                    j--;
                }
                ents[j + 1] = key;
            }
            for (i = 0; i < over; i++) {
                if (!ents[i].name)
                    continue;
                if (dfd >= 0) {
                    (void)unlinkat(dfd, ents[i].name, 0);
                } else {
                    char full[DYN_LOG_PATH_MAX];
                    if (snprintf(full, sizeof full, "%s/%s",
                            dir[0] ? dir : ".", ents[i].name)
                        < (int)sizeof full)
                        unlink(full);
                }
            }
        }
        closedir(d);
    }
    if (ents) {
        for (i = 0; i < cnt; i++)
            free(ents[i].name);
        free(ents);
    }
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_write_direct_locked(dyn_log_sink_t* s,
    const char* data, size_t n)
{
    dyn_log_fd_t* f = s->fd_obj;
    int fd = STDERR_FILENO;
    int rc, err, dead_fd = -1;

    if (f) {
        f->refs++;
        fd = f->fd;
    }
    dyn_mutex_unlock(&dyn_log_mu);
    rc = dyn_write_all(fd, data, n);
    err = rc < 0 ? errno : 0;
    dyn_mutex_lock(&dyn_log_mu);
    if (rc < 0) {
        errno = err;
        dyn_sink_write_failed(s, fd);
    }
    if (f)
        dead_fd = dyn_log_fd_release_locked(f);
    if (dead_fd >= 0) {
        dyn_mutex_unlock(&dyn_log_mu);
        dyn_log_fd_close_raw(dead_fd);
        dyn_mutex_lock(&dyn_log_mu);
    }
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_rotate_exec(dyn_log_sink_t* s,
    int64_t now, int64_t period_ms)
{
    char path[DYN_LOG_PATH_MAX];
    int fd, dead_fd;
    dyn_log_fd_t* new_f;
    char* new_active;

    dead_fd = dyn_log_fd_release_locked(s->fd_obj);
    s->fd_obj = NULL;
    free(s->active);
    s->active = NULL;
    dyn_mutex_unlock(&dyn_log_mu);

    dyn_log_fd_close_raw(dead_fd);
    if (s->numbered) {
        fd = dyn_sink_open_numbered(s, period_ms, path, sizeof path);
    } else if (dyn_sink_name(s, period_ms, 0, path, sizeof path) < 0) {
        fd = -1;
    } else {
        fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW,
            DYN_LOG_FILE_MODE);
    }
    if (fd < 0) {
        dyn_mutex_lock(&dyn_log_mu);
        s->fd_failed = 1;
        s->last_retry = now;
        return;
    }
    new_f = dyn_log_fd_new(fd);
    if (!new_f) {
        dyn_log_fd_close_raw(fd);
        dyn_mutex_lock(&dyn_log_mu);
        s->fd_failed = 1;
        s->last_retry = now;
        return;
    }
    new_active = strdup(path);
    if (s->use_symlink && new_active)
        dyn_sink_update_symlink(s->path, new_active);
    dyn_sink_prune(s, new_active);

    dyn_mutex_lock(&dyn_log_mu);
    s->fd_obj = new_f;
    s->active = new_active;
    s->fd_failed = 0;
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_run_queue(dyn_log_sink_t* s)
{
    while (s->q_head) {
        dyn_log_op_t* op = s->q_head;
        s->q_head = op->next;
        if (!s->q_head)
            s->q_tail = NULL;
        if (op->kind == DYN_LOG_OP_WRITE) {
            dyn_sink_write_direct_locked(s, op->data, op->len);
            if (op->cap && op->cap == s->bufcap && !s->spare_buf)
                s->spare_buf = op->data;
            else
                free(op->data);
        } else {
            dyn_sink_rotate_exec(s, op->now, op->period_ms);
        }
        free(op);
    }
    s->worker_active = 0;
    pthread_cond_broadcast(&s->drain_cv);
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_wait_drain_locked(dyn_log_sink_t* s)
{
    for (;;) {
        while (s->worker_active)
            dyn_cond_wait(&s->drain_cv, &dyn_log_mu);
        if (!s->q_head)
            break;
        s->worker_active = 1;
        dyn_sink_run_queue(s);
    }
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_push_op_locked(dyn_log_sink_t* s,
    dyn_log_op_t* op)
{
    op->next = NULL;
    if (s->q_tail)
        s->q_tail->next = op;
    else
        s->q_head = op;
    s->q_tail = op;
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_enqueue_buf_locked(dyn_log_sink_t* s)
{
    dyn_log_op_t* op;
    char* next_buf;
    int next_owned = 0;

    if (!s->buf || !s->bufn)
        return;
    op = (dyn_log_op_t*)malloc(sizeof *op);
    if (s->spare_buf) {
        next_buf = s->spare_buf;
    } else {
        next_buf = (char*)malloc(s->bufcap);
        next_owned = 1;
    }
    if (op && next_buf) {
        if (!next_owned)
            s->spare_buf = NULL;
        op->kind = DYN_LOG_OP_WRITE;
        op->data = s->buf;
        op->len = s->bufn;
        op->cap = s->bufcap;
        op->now = 0;
        op->period_ms = 0;
        s->buf = next_buf;
        s->bufn = 0;
        dyn_sink_push_op_locked(s, op);
        return;
    }
    free(op);
    if (next_owned)
        free(next_buf);
    dyn_sink_wait_drain_locked(s);
    if (s->buf && s->bufn) {
        size_t n = s->bufn;
        int fd = s->fd_obj ? s->fd_obj->fd : STDERR_FILENO;
        // Keep dyn_log_mu held on OOM fallback so concurrent writers cannot overwrite s->buf.
        s->bufn = 0;
        if (dyn_write_all(fd, s->buf, n) < 0)
            dyn_sink_write_failed(s, fd);
    }
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_enqueue_copy_locked(dyn_log_sink_t* s,
    const char* data, size_t n)
{
    dyn_log_op_t* op = (dyn_log_op_t*)malloc(sizeof *op);
    char* copy = (char*)malloc(n);
    if (op && copy) {
        memcpy(copy, data, n);
        op->kind = DYN_LOG_OP_WRITE;
        op->data = copy;
        op->len = n;
        op->cap = 0;
        op->now = 0;
        op->period_ms = 0;
        dyn_sink_push_op_locked(s, op);
        return;
    }
    free(op);
    free(copy);
    dyn_sink_wait_drain_locked(s);
    dyn_sink_write_direct_locked(s, data, n);
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_enqueue_rotate_locked(dyn_log_sink_t* s,
    int64_t now, int64_t period_ms)
{
    dyn_log_op_t* op = (dyn_log_op_t*)malloc(sizeof *op);
    if (op) {
        op->kind = DYN_LOG_OP_ROTATE;
        op->data = NULL;
        op->len = 0;
        op->cap = 0;
        op->now = now;
        op->period_ms = period_ms;
        dyn_sink_push_op_locked(s, op);
        return;
    }
    dyn_sink_wait_drain_locked(s);
    dyn_sink_rotate_exec(s, now, period_ms);
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_destroy_locked(dyn_log_sink_t* s)
{
    pthread_cond_destroy(&s->drain_cv);
    free(s->buf);
    free(s->spare_buf);
    free(s->path);
    free(s->base);
    free(s->ext);
    free(s->active);
    free(s);
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_job_unref_locked(dyn_log_sink_t* s)
{
    if (--s->refs <= 0)
        dyn_sink_destroy_locked(s);
}

DYN_EXCLUDES(dyn_log_mu) static void dyn_sink_job_unref(dyn_log_sink_t* s)
{
    dyn_mutex_lock(&dyn_log_mu);
    dyn_sink_job_unref_locked(s);
    dyn_mutex_unlock(&dyn_log_mu);
}

static void dyn_log_job_unlink(dyn_log_job_t* j)
{
    if (j->prev)
        j->prev->next = j->next;
    else if (dyn_log_jobs == j)
        dyn_log_jobs = j->next;
    if (j->next)
        j->next->prev = j->prev;
    j->prev = NULL;
    j->next = NULL;
}

static void dyn_log_jobs_reap(void)
{
    while (dyn_log_jobs) {
        dyn_log_job_t* j = dyn_log_jobs;
        dyn_log_jobs = j->next;
        if (dyn_log_jobs)
            dyn_log_jobs->prev = NULL;
        j->prev = NULL;
        j->next = NULL;
        dyn_mutex_lock(&dyn_log_mu);
        if (!j->worked)
            dyn_sink_run_queue(j->sink);
        dyn_sink_job_unref_locked(j->sink);
        dyn_mutex_unlock(&dyn_log_mu);
        free(j);
    }
}

static void dyn_log_io_work(void* arg)
{
    dyn_log_job_t* j = (dyn_log_job_t*)arg;
    dyn_mutex_lock(&dyn_log_mu);
    j->worked = 1;
    dyn_sink_run_queue(j->sink);
    dyn_mutex_unlock(&dyn_log_mu);
}

static void dyn_log_io_done(void* arg)
{
    dyn_log_job_t* j = (dyn_log_job_t*)arg;
    JSRuntime* rt = j->rt;
    dyn_log_sink_t* s = j->sink;
    dyn_log_job_unlink(j);
    free(j);
    dyn_net_reactor_release_rt(rt);
    dyn_sink_job_unref(s);
}

// Submits a background worker for s->q_head, or drains synchronously if offload is unavailable.
DYN_REQUIRES(dyn_log_mu) DYN_RELEASE(dyn_log_mu) static void dyn_sink_kick_and_unlock(
    JSContext* ctx, dyn_log_sink_t* s)
{
    s->worker_active = 1;
    s->refs++;
    dyn_mutex_unlock(&dyn_log_mu);

    if (ctx) {
        dyn_log_job_t* j = (dyn_log_job_t*)calloc(1, sizeof *j);
        dyn_aio_t* aio = j ? dyn_net_reactor_acquire(ctx) : NULL;
        if (j && aio && dyn_net_on_reactor_free(dyn_log_jobs_reap) == 0) {
            int rc;
            j->sink = s;
            j->rt = JS_GetRuntime(ctx);
            j->next = dyn_log_jobs;
            if (dyn_log_jobs)
                dyn_log_jobs->prev = j;
            dyn_log_jobs = j;
            rc = dyn_aio_offload(aio, dyn_log_io_work, dyn_log_io_done, j);
            if (rc >= 0)
                return;
            dyn_log_job_unlink(j);
            dyn_net_reactor_release_rt(j->rt);
            free(j);
        } else {
            if (aio)
                dyn_net_reactor_release_rt(JS_GetRuntime(ctx));
            free(j);
        }
    }

    dyn_mutex_lock(&dyn_log_mu);
    dyn_sink_run_queue(s);
    dyn_sink_job_unref_locked(s);
    dyn_mutex_unlock(&dyn_log_mu);
}

DYN_REQUIRES(dyn_log_mu) static void dyn_sink_flush_locked(dyn_log_sink_t* s)
{
    if (s->buf && s->bufn)
        dyn_sink_enqueue_buf_locked(s);
    dyn_sink_wait_drain_locked(s);
}

void dyn_sink_flush_sync(dyn_log_sink_t* s)
{
    if (!s)
        return;
    dyn_mutex_lock(&dyn_log_mu);
    dyn_sink_flush_locked(s);
    dyn_mutex_unlock(&dyn_log_mu);
}

void dyn_sink_write(JSContext* ctx, dyn_log_sink_t* s, int64_t now,
    const char* data, size_t n)
{
    int need_kick = 0;

    dyn_mutex_lock(&dyn_log_mu);
    if (!s) {
        dyn_write_stderr(data, n);
        dyn_mutex_unlock(&dyn_log_mu);
        return;
    }
    if (!s->buf) {
        dyn_sink_wait_drain_locked(s);
        if (s->max_size || s->freq_ms) {
            if (s->fd_failed) {
                if (now >= s->last_retry && now - s->last_retry >= 1000) {
                    s->last_retry = now;
                    if (s->freq_ms)
                        s->period_ms = dyn_period_of(s->freq_ms, now);
                    s->written = 0;
                    dyn_sink_rotate_exec(s, now, s->period_ms);
                }
            } else if ((s->freq_ms && now >= s->period_ms + s->freq_ms) || (s->max_size && s->written > 0 && s->written + n > s->max_size)) {
                if (s->freq_ms)
                    s->period_ms = dyn_period_of(s->freq_ms, now);
                s->written = 0;
                dyn_sink_rotate_exec(s, now, s->period_ms);
            }
        }
        dyn_sink_write_direct_locked(s, data, n);
        if (!s->fd_failed)
            s->written += n;
        dyn_mutex_unlock(&dyn_log_mu);
        return;
    }

    if (s->max_size || s->freq_ms) {
        int do_rot = 0;
        if (s->fd_failed) {
            if (now >= s->last_retry && now - s->last_retry >= 1000) {
                s->last_retry = now;
                do_rot = 1;
            }
        } else if ((s->freq_ms && now >= s->period_ms + s->freq_ms) || (s->max_size && s->written > 0 && s->written + n > s->max_size)) {
            do_rot = 1;
        }
        if (do_rot) {
            if (s->bufn)
                dyn_sink_enqueue_buf_locked(s);
            if (s->freq_ms)
                s->period_ms = dyn_period_of(s->freq_ms, now);
            s->written = 0;
            dyn_sink_enqueue_rotate_locked(s, now, s->period_ms);
            need_kick = 1;
        }
    }

    if (s->bufn && s->bufn + n > s->bufcap) {
        dyn_sink_enqueue_buf_locked(s);
        need_kick = 1;
    }
    if (n > s->bufcap) {
        dyn_sink_enqueue_copy_locked(s, data, n);
        s->written += n;
        need_kick = 1;
    } else {
        memcpy(s->buf + s->bufn, data, n);
        s->bufn += n;
        s->written += n;
        if (s->bufn == s->bufcap) {
            dyn_sink_enqueue_buf_locked(s);
            need_kick = 1;
        }
    }

    if (need_kick && s->q_head && !s->worker_active) {
        dyn_sink_kick_and_unlock(ctx, s);
        return;
    }
    dyn_mutex_unlock(&dyn_log_mu);
}

void dyn_sink_ref(dyn_log_sink_t* s)
{
    if (!s)
        return;
    dyn_mutex_lock(&dyn_log_mu);
    s->logger_refs++;
    dyn_mutex_unlock(&dyn_log_mu);
}

void dyn_sink_unref(dyn_log_sink_t* s)
{
    int dead_fd = -1;
    dyn_log_sink_t** pp;
    if (!s)
        return;
    dyn_mutex_lock(&dyn_log_mu);
    if (--s->logger_refs > 0) {
        dyn_mutex_unlock(&dyn_log_mu);
        return;
    }
    for (pp = &dyn_sinks; *pp; pp = &(*pp)->next)
        if (*pp == s) {
            *pp = s->next;
            break;
        }
    dyn_sink_flush_locked(s);
    dead_fd = dyn_log_fd_release_locked(s->fd_obj);
    s->fd_obj = NULL;
    dyn_sink_job_unref_locked(s);
    dyn_mutex_unlock(&dyn_log_mu);
    dyn_log_fd_close_raw(dead_fd);
}

static void dyn_sinks_atexit(void)
{
    dyn_log_sink_t* stack_buf[32];
    dyn_log_sink_t** snap = stack_buf;
    size_t n = 0, cap = 32, i;
    dyn_log_sink_t* s;

    dyn_mutex_lock(&dyn_log_mu);
    for (s = dyn_sinks; s; s = s->next) {
        if (n == cap) {
            size_t ncap = cap * 2;
            dyn_log_sink_t** ns = (snap == stack_buf)
                ? (dyn_log_sink_t**)malloc(ncap * sizeof *ns)
                : (dyn_log_sink_t**)realloc(snap, ncap * sizeof *ns);
            if (!ns)
                break;
            if (snap == stack_buf)
                memcpy(ns, stack_buf, n * sizeof *ns);
            snap = ns;
            cap = ncap;
        }
        s->refs++;
        snap[n++] = s;
    }
    for (i = 0; i < n; i++) {
        dyn_sink_flush_locked(snap[i]);
        dyn_sink_job_unref_locked(snap[i]);
    }
    dyn_mutex_unlock(&dyn_log_mu);
    if (snap != stack_buf)
        free(snap);
}

static dyn_log_sink_t* dyn_sink_new_locked(JSContext* ctx, const char* path,
    uint64_t max_size, int64_t freq_ms,
    int named_date, int keep_count,
    int use_symlink, size_t bufcap, int do_mkdir) DYN_REQUIRES(dyn_log_mu);

dyn_log_sink_t* dyn_sink_new(JSContext* ctx, const char* path,
    uint64_t max_size, int64_t freq_ms,
    int named_date, int keep_count,
    int use_symlink, size_t bufcap, int do_mkdir)
{
    dyn_log_sink_t* s;
    dyn_mutex_lock(&dyn_log_mu);
    s = dyn_sink_new_locked(ctx, path, max_size, freq_ms, named_date,
        keep_count, use_symlink, bufcap, do_mkdir);
    dyn_mutex_unlock(&dyn_log_mu);
    return s;
}

static dyn_log_sink_t* dyn_sink_new_locked(JSContext* ctx, const char* path,
    uint64_t max_size, int64_t freq_ms,
    int named_date, int keep_count,
    int use_symlink, size_t bufcap, int do_mkdir)
{
    dyn_log_sink_t *s, *found;
    int rotation, fd = -1;
    int64_t now;
    struct stat st;

    for (found = dyn_sinks; found; found = found->next) {
        if (strcmp(found->path, path) == 0)
            break;
    }
    if (found) {
        const char* which = NULL;
        if (found->max_size != max_size)
            which = "rollover.size";
        else if (found->freq_ms != freq_ms)
            which = "rollover.frequency";
        else if (found->named_date != named_date)
            which = "rollover.frequency";
        else if (found->keep_count != keep_count)
            which = "rollover.count";
        else if (found->use_symlink != use_symlink)
            which = "rollover.symlink";
        else if (found->bufcap != bufcap)
            which = "buffer";
        if (which) {
            JS_ThrowRangeError(ctx,
                "Logger: dest is already open with a different %s", which);
            return NULL;
        }
        found->logger_refs++;
        return found;
    }

    s = (dyn_log_sink_t*)calloc(1, sizeof *s);
    if (!s) {
        JS_ThrowOutOfMemory(ctx);
        return NULL;
    }
    pthread_cond_init(&s->drain_cv, NULL);
    s->path = strdup(path);
    if (!s->path) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    s->max_size = max_size;
    s->freq_ms = freq_ms;
    s->named_date = named_date;
    s->numbered = max_size != 0 || (freq_ms != 0 && !named_date);
    s->keep_count = keep_count;
    s->use_symlink = use_symlink;
    rotation = max_size != 0 || freq_ms != 0;

    if (do_mkdir) {
        char dir[DYN_LOG_PATH_MAX];
        dyn_split_dir(path, dir, sizeof dir);
        if (dir[0] && dyn_mkdir_p(dir) != 0) {
            JS_ThrowRangeError(ctx, "Logger: cannot mkdir %s: %s", dir,
                dyn_errstr(errno));
            goto fail;
        }
    }

    now = log_now_ms();
    if (rotation) {
        const char* slash = strrchr(path, '/');
        const char* dot = strrchr(slash ? slash : path, '.');
        const char* bn0 = slash ? slash + 1 : path;
        size_t bl;
        char p0[DYN_LOG_PATH_MAX];
        if (dot && dot > bn0) {
            bl = (size_t)(dot - path);
            s->ext = strdup(dot);
        } else {
            bl = strlen(path);
            s->ext = strdup(".log");
        }
        s->base = (char*)malloc(bl + 1);
        if (!s->base || !s->ext) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        memcpy(s->base, path, bl);
        s->base[bl] = '\0';
        if (freq_ms)
            s->period_ms = dyn_period_of(freq_ms, now);
        if (s->numbered) {
            fd = dyn_sink_open_numbered(s, s->period_ms, p0, sizeof p0);
            if (fd < 0) {
                JS_ThrowRangeError(ctx, "Logger: cannot open %s: %s", p0,
                    dyn_errstr(errno));
                goto fail;
            }
        } else {
            if (dyn_sink_name(s, s->period_ms, 0, p0, sizeof p0) < 0) {
                JS_ThrowRangeError(ctx, "Logger: dest path too long");
                goto fail;
            }
            fd = open(p0, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW,
                DYN_LOG_FILE_MODE);
            if (fd < 0) {
                JS_ThrowRangeError(ctx, "Logger: cannot open %s: %s", p0,
                    dyn_errstr(errno));
                goto fail;
            }
        }
        s->active = strdup(p0);
        if (!s->active) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    } else {
        s->base = strdup(path);
        if (!s->base) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC | O_NOFOLLOW,
            DYN_LOG_FILE_MODE);
        if (fd < 0) {
            JS_ThrowRangeError(ctx, "Logger: cannot open %s: %s", path,
                dyn_errstr(errno));
            goto fail;
        }
        s->active = strdup(path);
        if (!s->active) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
    }

    s->fd_obj = dyn_log_fd_new(fd);
    if (!s->fd_obj) {
        JS_ThrowOutOfMemory(ctx);
        goto fail;
    }
    fd = -1;

    if (fstat(s->fd_obj->fd, &st) == 0)
        s->written = (uint64_t)st.st_size;
    if (rotation) {
        if (s->use_symlink && s->active)
            dyn_sink_update_symlink(s->path, s->active);
        dyn_sink_prune(s, s->active);
    }
    if (bufcap) {
        s->buf = (char*)malloc(bufcap);
        if (!s->buf) {
            JS_ThrowOutOfMemory(ctx);
            goto fail;
        }
        s->bufcap = bufcap;
    }
    s->refs = 1;
    s->logger_refs = 1;
    s->next = dyn_sinks;
    dyn_sinks = s;
    {
        static int atexit_done;
        if (!atexit_done) {
            atexit_done = 1;
            atexit(dyn_sinks_atexit);
        }
    }
    return s;

fail:
    dyn_log_fd_close_raw(fd);
    if (s->fd_obj) {
        int dead_fd = dyn_log_fd_release_locked(s->fd_obj);
        s->fd_obj = NULL;
        dyn_log_fd_close_raw(dead_fd);
    }
    dyn_sink_destroy_locked(s);
    return NULL;
}

#endif
