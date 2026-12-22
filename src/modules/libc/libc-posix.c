#include "libc-internal.h"

#define JS_PX_SLEEP_SLICE_NS 20000000LL

void free_rw_handler(JSRuntime* rt, JSOSRWHandler* rh)
{
    int i;
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    if (ts) {
        ts->rw_gen++;
#if !defined(_WIN32)
        if (!JS_IsNull(rh->rw_func[0]) || !JS_IsNull(rh->rw_func[1]))
            ts->n_rw_active--;
        if (ts->watch_fd >= 0 && (rh->watch_mask & JS_WATCH_RW))
            js_watch_apply(ts, rh, 0);
        else if (rh->watch_mask & JS_WATCH_DIRECT)
            ts->n_rw_direct--;
        rw_fd_map_set(ts, rh->fd, NULL);
        ts->rw_dirty = 1;
#endif
    }
    list_del(&rh->link);
    for (i = 0; i < 2; i++)
        JS_FreeValueRT(rt, rh->rw_func[i]);
    js_free_rt(rt, rh);
}

int js_px_open(const char* path, int flags, int mode)
{
    int fd;
#if defined(_WIN32)
    if (!(flags & O_TEXT))
        flags |= O_BINARY;
    fd = open(path, flags, mode);
#else
    do
        fd = open(path, flags | O_CLOEXEC, mode);
    while (fd < 0 && errno == EINTR);
#endif
    return fd < 0 ? -errno : fd;
}

int64_t js_px_rw(int fd, int is_write, uint8_t* buf, size_t len, int64_t pos)
{
    ssize_t r;
    if (is_write && (fd == 1 || fd == 2))
        dyn_stdio_sync();
    if (pos >= 0) {
        r = is_write ? pwrite(fd, buf, len, (off_t)pos) : pread(fd, buf, len, (off_t)pos);
        if (r < 0 && errno == ESPIPE)
            r = is_write ? write(fd, buf, len) : read(fd, buf, len);
    } else {
        r = is_write ? write(fd, buf, len) : read(fd, buf, len);
    }
    return r < 0 ? -(int64_t)errno : (int64_t)r;
}

int64_t js_px_seek(int fd, int64_t off, int whence)
{
    off_t r = lseek(fd, (off_t)off, whence);
    return r == (off_t)-1 ? -(int64_t)errno : (int64_t)r;
}

static void js_px_clear_handler(JSContext* ctx, int fd)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSOSRWHandler* rh = ts ? find_rh(ts, fd) : NULL;
    if (rh)
        free_rw_handler(rt, rh);
}

int js_px_close(JSContext* ctx, int fd)
{
    if (fd == 1 || fd == 2)
        dyn_stdio_sync();
    js_px_clear_handler(ctx, fd);
    return close(fd) < 0 ? -errno : 0;
}

#if !defined(_WIN32)
int js_px_dup(int fd)
{
    int r = fcntl(fd, F_DUPFD_CLOEXEC, 3);
    return r < 0 ? -errno : r;
}

int js_px_dup2(JSContext* ctx, int fd, int fd2)
{
    int r;
    if (fd != fd2)
        js_px_clear_handler(ctx, fd2);
    if (fd2 == 1 || fd2 == 2)
        dyn_stdio_sync();
    do
        r = dup2(fd, fd2);
    while (r < 0 && errno == EINTR);
    return r < 0 ? -errno : r;
}

int js_px_pipe(int fds[2])
{
    return dyn_pipe_cloexec(fds) < 0 ? -errno : 0;
}

int js_px_waitpid(int pid, int* status, int options)
{
    int r = waitpid(pid, status, options);
    if (r < 0) {
        *status = 0;
        return -errno;
    }
    return r;
}

int js_px_kill(int pid, int sig)
{
    if (pid == 0 || pid == -1)
        return JS_PX_KILL_ALL;
    if (sig < 0 || sig >= NSIG)
        return JS_PX_KILL_SIG;
    return kill(pid, sig) < 0 ? -errno : 0;
}
#endif

int js_px_isatty(int fd)
{
    return isatty(fd) ? 1 : -errno;
}

#if defined(_WIN32)
int js_px_winsize(int fd, int* cols, int* rows)
{
    CONSOLE_SCREEN_BUFFER_INFO info;
    HANDLE handle = (HANDLE)_get_osfhandle(fd);
    if (!GetConsoleScreenBufferInfo(handle, &info))
        return -ENOTTY;
    *cols = info.dwSize.X;
    *rows = info.dwSize.Y;
    return 0;
}

#define JS_PX_VT_OUT 0x0004
#define JS_PX_VT_IN 0x0200

int js_px_tty_raw(int fd, int raw)
{
    HANDLE handle = (HANDLE)_get_osfhandle(fd);
    if (!raw)
        return 0;
    SetConsoleMode(handle, ENABLE_WINDOW_INPUT | JS_PX_VT_IN);
    _setmode(fd, _O_BINARY);
    if (fd == 0) {
        handle = (HANDLE)_get_osfhandle(1);
        SetConsoleMode(handle, ENABLE_PROCESSED_OUTPUT | ENABLE_WRAP_AT_EOL_OUTPUT | JS_PX_VT_OUT);
    }
    return 0;
}
#else
int js_px_winsize(int fd, int* cols, int* rows)
{
    struct winsize ws;
    if (ioctl(fd, TIOCGWINSZ, &ws) < 0)
        return -errno;
    *cols = ws.ws_col;
    *rows = ws.ws_row;
    return 0;
}

static pthread_mutex_t js_px_tty_mu = PTHREAD_MUTEX_INITIALIZER;
static struct termios js_px_oldtty;
static int js_px_tty_fd = -1;
static int js_px_term_armed;

static void js_px_term_exit(void)
{
    int fd;
    dyn_stdio_sync();
    pthread_mutex_lock(&js_px_tty_mu);
    fd = js_px_tty_fd;
    if (fd >= 0) {
        if (isatty(1)) {
            ssize_t n = write(1, "\x1b[?2004l", 8);
            (void)n;
        }
        tcsetattr(fd, TCSANOW, &js_px_oldtty);
        js_px_tty_fd = -1;
    }
    pthread_mutex_unlock(&js_px_tty_mu);
}

int js_px_tty_raw(int fd, int raw)
{
    struct termios tty;
    int r = 0;
    pthread_mutex_lock(&js_px_tty_mu);
    if (!raw) {
        if (js_px_tty_fd == fd) {
            if (tcsetattr(fd, TCSANOW, &js_px_oldtty) < 0)
                r = -errno;
            else
                js_px_tty_fd = -1;
        } else if (!isatty(fd)) {
            r = -errno;
        }
        pthread_mutex_unlock(&js_px_tty_mu);
        return r;
    }
    if (tcgetattr(fd, &tty) < 0) {
        r = -errno;
        pthread_mutex_unlock(&js_px_tty_mu);
        return r;
    }
    if (js_px_tty_fd < 0) {
        js_px_oldtty = tty;
        js_px_tty_fd = fd;
    }
    tty.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON);
    tty.c_oflag |= OPOST;
    tty.c_lflag &= ~(ECHO | ECHONL | ICANON | IEXTEN);
    tty.c_cflag &= ~(CSIZE | PARENB);
    tty.c_cflag |= CS8;
    tty.c_cc[VMIN] = 1;
    tty.c_cc[VTIME] = 0;
    if (tcsetattr(fd, TCSANOW, &tty) < 0)
        r = -errno;
    if (!js_px_term_armed) {
        js_px_term_armed = 1;
        atexit(js_px_term_exit);
    }
    pthread_mutex_unlock(&js_px_tty_mu);
    return r;
}
#endif

double js_px_now_ms(void)
{
    uint64_t ns = (uint64_t)get_time_ns();
    ns = (ns / 1000) * 1000;
    return (double)ns / 1e6;
}

int js_px_signal_pending(JSContext* ctx)
{
    if (!ctx || !is_main_thread(JS_GetRuntime(ctx)))
        return 0;
    return atomic_load_explicit(&os_pending_signals, memory_order_relaxed) != 0;
}

int js_px_sleep(JSContext* ctx, double ms, int stop_on_signal)
{
    int64_t end, left;
    if (!(ms > 0))
        return ctx && JS_CheckInterrupt(ctx) ? -1 : 0;
    end = get_time_ns() + (int64_t)(ms * 1e6);
    dyn_stdio_idle();
    for (;;) {
        left = end - get_time_ns();
        if (left <= 0)
            return 0;
        if (left > JS_PX_SLEEP_SLICE_NS)
            left = JS_PX_SLEEP_SLICE_NS;
#if defined(_WIN32)
        Sleep((DWORD)((left + 999999) / 1000000));
#else
        {
            struct timespec ts;
            ts.tv_sec = (time_t)(left / 1000000000LL);
            ts.tv_nsec = (long)(left % 1000000000LL);
            nanosleep(&ts, NULL);
        }
#endif
        if (ctx && JS_CheckInterrupt(ctx))
            return -1;
        if (stop_on_signal && js_px_signal_pending(ctx))
            return 1;
    }
}

int js_px_set_fd_handler(JSContext* ctx, int fd, int is_write, JSValueConst func,
    const char* who)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSOSRWHandler* rh;
    int magic = is_write ? 1 : 0;

    if (!ts) {
        JS_ThrowTypeError(ctx, "%s: no event loop in this context", who);
        return -1;
    }
    if (JS_IsNull(func)) {
        rh = find_rh(ts, fd);
        if (rh) {
            JS_FreeValue(ctx, rh->rw_func[magic]);
            rh->rw_func[magic] = JS_NULL;
            ts->rw_gen++;
#if !defined(_WIN32)
            ts->rw_dirty = 1;
#endif
            if (JS_IsNull(rh->rw_func[0]) && JS_IsNull(rh->rw_func[1])) {
#if !defined(_WIN32)
                ts->n_rw_active--;
#endif
                free_rw_handler(rt, rh);
            }
        }
        return 0;
    }
    if (!JS_IsFunction(ctx, func)) {
        JS_ThrowTypeError(ctx, "%s: not a function", who);
        return -1;
    }
    rh = find_rh(ts, fd);
    if (!rh) {
        rh = js_mallocz(ctx, sizeof(*rh));
        if (!rh)
            return -1;
        rh->fd = fd;
        rh->poll_fd_index = -1;
        rh->rw_func[0] = JS_NULL;
        rh->rw_func[1] = JS_NULL;
        list_add_tail(&rh->link, &ts->os_rw_handlers);
#if !defined(_WIN32)
        rw_fd_map_set(ts, fd, rh);
        ts->n_rw_active++;
#endif
    }
    JS_FreeValue(ctx, rh->rw_func[magic]);
    rh->rw_func[magic] = JS_DupValue(ctx, func);
    ts->rw_gen++;
#if !defined(_WIN32)
    ts->rw_dirty = 1;
#endif
    return 0;
}

static void js_px_signal_handler(int sig_num)
{
    int fd;
    atomic_fetch_or_explicit(&os_pending_signals,
        (uint64_t)1 << sig_num, memory_order_relaxed);
#if !defined(_WIN32)
    fd = atomic_load_explicit(&js_main_wake_wfd, memory_order_relaxed);
    if (fd >= 0) {
        int saved = errno;
        ssize_t w = write(fd, "", 1);
        (void)w;
        errno = saved;
    }
#else
    (void)fd;
#endif
}

#if !defined(_WIN32)
static int js_px_signal_install(uint32_t sig_num, sighandler_t handler)
{
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART;
    return sigaction((int)sig_num, &sa, NULL) < 0 ? errno : 0;
}
#else
static int js_px_signal_install(uint32_t sig_num, sighandler_t handler)
{
    return signal((int)sig_num, handler) == SIG_ERR ? errno : 0;
}
#endif

int js_px_set_signal(JSContext* ctx, uint32_t sig_num, int mode, JSValueConst func,
    const char* who)
{
    JSRuntime* rt = JS_GetRuntime(ctx);
    JSThreadState* ts = JS_GetRuntimeOpaque(rt);
    JSOSSignalHandler* sh;
    int e;

    if (!ts || !is_main_thread(rt)) {
        JS_ThrowTypeError(ctx, "%s: signal handler can only be set in the main thread", who);
        return -1;
    }
    if (sig_num >= 64) {
        JS_ThrowRangeError(ctx, "%s: invalid signal number", who);
        return -1;
    }
    if (mode != JS_PX_SIG_HANDLER) {
        e = js_px_signal_install(sig_num, mode == JS_PX_SIG_DEFAULT ? SIG_DFL : SIG_IGN);
        if (e)
            return e;
        sh = find_sh(ts, sig_num);
        if (sh)
            free_sh(rt, sh);
        return 0;
    }
    if (!JS_IsFunction(ctx, func)) {
        JS_ThrowTypeError(ctx, "%s: not a function", who);
        return -1;
    }
    sh = find_sh(ts, sig_num);
    if (!sh) {
        sh = js_mallocz(ctx, sizeof(*sh));
        if (!sh)
            return -1;
        sh->sig_num = sig_num;
        sh->func = JS_UNDEFINED;
        e = js_px_signal_install(sig_num, js_px_signal_handler);
        if (e) {
            js_free(ctx, sh);
            return e;
        }
        list_add_tail(&sh->link, &ts->os_signal_handlers);
    } else {
        e = js_px_signal_install(sig_num, js_px_signal_handler);
        if (e)
            return e;
    }
    JS_FreeValue(ctx, sh->func);
    sh->func = JS_DupValue(ctx, func);
    (void)js_loop_poster_ensure(ts);
    return 0;
}

void js_px_loop_stats(JSContext* ctx, uint64_t vals[9])
{
    JSThreadState* ts = JS_GetRuntimeOpaque(JS_GetRuntime(ctx));
    int i;
    for (i = 0; i < 9; i++)
        vals[i] = 0;
    if (!ts)
        return;
    vals[0] = ts->stat_waits;
    vals[1] = ts->stat_timers;
    vals[2] = ts->stat_fd_events;
    vals[3] = ts->stat_messages;
    vals[4] = ts->stat_posts;
    vals[5] = ts->stat_signals;
#ifdef CONFIG_NATIVE_MODULES
    dyn_evloop_thread_stats(&vals[7], &vals[8]);
#endif
#if !defined(_WIN32)
    if (ts->watch_fd >= 0)
        vals[6] = (uint64_t)(ts->n_rw_watched > 0 ? ts->n_rw_watched : 0);
#endif
}

JSValue js_px_loop_stats_object(JSContext* ctx)
{
    static const char* const names[] = { "waits", "timers", "fdEvents", "messages", "posts", "signals", "watched", "ioWaits", "ioChanges" };
    uint64_t vals[9];
    JSValue o = JS_NewObject(ctx);
    int i;

    if (JS_IsException(o))
        return o;
    js_px_loop_stats(ctx, vals);
    for (i = 0; i < 9; i++) {
        if (JS_DefinePropertyValueStr(ctx, o, names[i], JS_NewInt64(ctx, (int64_t)vals[i]), JS_PROP_C_W_E) < 0) {
            JS_FreeValue(ctx, o);
            return JS_EXCEPTION;
        }
    }
    return o;
}

void js_px_exit(int status)
{
    dyn_stdio_sync();
    if (dyn_stdio_report_unreported() && status == 0)
        status = 1;
    exit(status);
}
