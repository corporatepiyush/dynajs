#ifndef DYN_PTY_PTY_H
#define DYN_PTY_PTY_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DYN_PTY_MAX_ARGC 65535u
#define DYN_PTY_MAX_ENVC 8193u
#define DYN_PTY_MAX_ARGBYTES (1u << 20)
#define DYN_PTY_MAX_DIM 65535u
#define DYN_PTY_MAX_LIVE 4096
#define DYN_PTY_DEFAULT_BUF (1u << 20)
#define DYN_PTY_MAX_BUF (1u << 30)

#define DYN_PTY_MODE_CANON 1u
#define DYN_PTY_MODE_ECHO 2u
#define DYN_PTY_MODE_ISIG 4u
#define DYN_PTY_MODE_OPOST 8u

#define DYN_PTY_F_RAW 1u

typedef struct dyn_pty dyn_pty_t;

typedef struct {
    const char* file;
    char* const* argv;
    char* const* envp;
    const char* cwd;
    uint32_t rows, cols, xpix, ypix;
    size_t rbuf_max, wbuf_max;
    unsigned flags;
} dyn_pty_spawn_t;

/* Forks file on the slave of a new pty (own session, controlling tty, fds above 2 closed); 0 or -errno.
   argv, envp are NULL-terminated; file without '/' is searched in envp PATH; limits above give -E2BIG/-EINVAL. */
int dyn_pty_spawn(dyn_pty_t** out, const dyn_pty_spawn_t* o);

/* Master fd (non-blocking, close-on-exec), owned by the handle; -1 once closed. */
int dyn_pty_fd(const dyn_pty_t* p);

/* Read end of the exec status pipe, owned by the handle; -1 once dyn_pty_exec_done has settled. */
int dyn_pty_exec_fd(const dyn_pty_t* p);

/* 0 exec still pending, 1 exec succeeded, -errno exec or chdir or setup failed in the child (it exits 127). */
int dyn_pty_exec_done(dyn_pty_t* p);

pid_t dyn_pty_pid(const dyn_pty_t* p);

/* 0 on success; rows and cols 1..65535, pixel sizes 0..65535, else -EINVAL. */
int dyn_pty_resize(dyn_pty_t* p, uint32_t rows, uint32_t cols, uint32_t xpix, uint32_t ypix);

int dyn_pty_size(dyn_pty_t* p, uint32_t* rows, uint32_t* cols, uint32_t* xpix, uint32_t* ypix);

/* Line discipline of the slave as DYN_PTY_MODE_* bits; 0 or -errno. */
int dyn_pty_mode(dyn_pty_t* p, unsigned* bits);

/* Drains the master into the bounded read buffer until EAGAIN, a full buffer or a work cap; returns 1 at EOF.
   Hangup is EOF on every OS (Linux EIO and macOS 0 are folded); -errno on a real failure. */
int dyn_pty_pump(dyn_pty_t* p);

/* Bytes buffered, free room, and whether the master reached EOF. */
size_t dyn_pty_buffered(const dyn_pty_t* p);
size_t dyn_pty_room(const dyn_pty_t* p);
int dyn_pty_eof(const dyn_pty_t* p);

/* Copies up to n buffered bytes to dst, else reads the master straight into dst; n > 0 bytes, 0 at EOF, -EAGAIN, -errno. */
ptrdiff_t dyn_pty_read(dyn_pty_t* p, void* dst, size_t n);

/* Takes n bytes: tries the master at once, queues the rest; 0, -ENOBUFS over the write cap (nothing sent), -EIO hangup, -ENOMEM. */
int dyn_pty_write(dyn_pty_t* p, const void* src, size_t n);

/* Writes the queue until EAGAIN; returns bytes still queued or -errno (-EIO after hangup). */
ptrdiff_t dyn_pty_flush(dyn_pty_t* p);

/* Monotonic byte counters: accepted by dyn_pty_write, delivered to the master. */
uint64_t dyn_pty_accepted(const dyn_pty_t* p);
uint64_t dyn_pty_delivered(const dyn_pty_t* p);
size_t dyn_pty_queued(const dyn_pty_t* p);

/* Signals the child's process group (then the pid); -ESRCH once reaped. */
int dyn_pty_kill(dyn_pty_t* p, int sig);

/* Non-blocking wait: 1 reaped (code, sig set; sig 0 on a normal exit), 0 running, -errno. Idempotent after the first 1. */
int dyn_pty_reap(dyn_pty_t* p, int* code, int* sig);

/* Closes the master now (hangup for the child; frees a child blocked draining its output on macOS). */
void dyn_pty_close_master(dyn_pty_t* p);

/* Closes the master, kills and reaps the child (or hands it to the orphan list), frees the handle; safe in a fork child. */
void dyn_pty_free(dyn_pty_t* p);

/* Children dyn_pty_free handed to the background reaper that are not reaped yet. */
int dyn_pty_orphans(void);

/* Handles currently open in this process. */
int dyn_pty_live(void);

#ifdef __cplusplus
}
#endif

#endif
