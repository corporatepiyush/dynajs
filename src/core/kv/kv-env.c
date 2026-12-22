#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#if defined(__APPLE__) && !defined(_DARWIN_C_SOURCE)
#define _DARWIN_C_SOURCE
#endif

#include "kv-int.h"
#include "../dyn-fsync.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

#if defined(__linux__) && defined(__has_include)
#if __has_include(<linux/mman.h>)
#include <linux/mman.h>
#endif
#endif

static int px_fd(const void* f)
{
    return *(const int*)f;
}

static void* px_fail(int fd, void* mem, int err)
{
    if (fd >= 0)
        close(fd);
    free(mem);
    errno = err;
    return NULL;
}

static int* px_handle(const char* path, int flags)
{
    struct stat st;
    int fd, *h;
    h = (int*)malloc(sizeof *h);
    if (!h)
        return (int*)px_fail(-1, NULL, ENOMEM);
    fd = open(path, flags | O_CLOEXEC | O_NONBLOCK, 0600);
    if (fd < 0)
        return (int*)px_fail(-1, h, errno);
    if (fstat(fd, &st) != 0)
        return (int*)px_fail(fd, h, errno);
    if (!S_ISREG(st.st_mode))
        return (int*)px_fail(fd, h, EINVAL);
    *h = fd;
    return h;
}

static void* px_open(void* ud, const char* path)
{
    int* h = px_handle(path, O_RDWR | O_CREAT);
    (void)ud;
    if (h && flock(*h, LOCK_EX | LOCK_NB) != 0)
        return px_fail(*h, h, errno);
    return h;
}

static void* px_open_read(void* ud, const char* path)
{
    (void)ud;
    return px_handle(path, O_RDONLY);
}

static int px_size(void* ud, void* f, uint64_t* out)
{
    struct stat st;
    (void)ud;
    if (fstat(px_fd(f), &st) != 0)
        return -1;
    *out = (uint64_t)st.st_size;
    return 0;
}

static ptrdiff_t px_pread(void* ud, void* f, void* buf, size_t n, uint64_t off)
{
    (void)ud;
    return (ptrdiff_t)pread(px_fd(f), buf, n, (off_t)off);
}

static ptrdiff_t px_pwrite(void* ud, void* f, const void* buf, size_t n, uint64_t off)
{
    (void)ud;
    return (ptrdiff_t)pwrite(px_fd(f), buf, n, (off_t)off);
}

static int px_sync(void* ud, void* f)
{
    (void)ud;
#ifdef __linux__
    return fdatasync(px_fd(f));
#else
    return dyn_full_fsync(px_fd(f));
#endif
}

static int px_truncate(void* ud, void* f, uint64_t len)
{
    (void)ud;
    return ftruncate(px_fd(f), (off_t)len);
}

static void px_close(void* ud, void* f)
{
    (void)ud;
    close(px_fd(f));
    free(f);
}

static int px_sync_dir(void* ud, const char* path)
{
    const char* slash = strrchr(path, '/');
    size_t n = slash ? (size_t)(slash - path) : 0;
    char* dir = (char*)malloc(n + 2);
    int fd, rc, err;
    (void)ud;
    if (!dir) {
        errno = ENOMEM;
        return -1;
    }
    if (n)
        memcpy(dir, path, n);
    else
        dir[n++] = slash ? '/' : '.';
    dir[n] = 0;
    fd = open(dir, O_RDONLY | O_CLOEXEC);
    free(dir);
    if (fd < 0)
        return -1;
    rc = dyn_full_fsync(fd);
    err = errno;
    close(fd);
    errno = err;
    return rc != 0 && err != EINVAL ? -1 : 0;
}

static int px_remove(void* ud, const char* path)
{
    (void)ud;
    return unlink(path);
}

static int px_rename(void* ud, const char* from, const char* to)
{
    (void)ud;
    return rename(from, to);
}

const kv_env_t* kv_env_posix(void)
{
    static const kv_env_t env = { NULL, px_open, px_size, px_pread, px_pwrite, px_sync, px_truncate, px_close,
        px_sync_dir, px_open_read, px_remove, px_rename };
    return &env;
}

char* kv_path(const char* dir, uint64_t num, const char* ext)
{
    size_t n = strlen(dir), e = strlen(ext), d = 0, i;
    char digits[24], *p;
    uint64_t v;
    for (v = num; v; v /= 10)
        digits[d++] = (char)('0' + v % 10);
    while (num && d < 6)
        digits[d++] = '0';
    p = (char*)malloc(n + 1 + d + e + 1);
    if (!p)
        return NULL;
    memcpy(p, dir, n);
    p[n++] = '/';
    for (i = d; i; i--)
        p[n++] = digits[i - 1];
    memcpy(p + n, ext, e + 1);
    return p;
}

int kv_entropy(uint64_t* out)
{
    return getentropy(out, sizeof *out) == 0 ? KV_OK : KV_EIO;
}

int kv_io_write(const kv_env_t* env, void* file, const uint8_t* p, size_t n, uint64_t off)
{
    while (n) {
        ptrdiff_t r = env->pwrite(env->ud, file, p, n, off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (!r)
                errno = EIO;
            return KV_EIO;
        }
        p += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return KV_OK;
}

int kv_io_read(const kv_env_t* env, void* file, uint8_t* p, size_t n, uint64_t off)
{
    while (n) {
        ptrdiff_t r = env->pread(env->ud, file, p, n, off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (!r)
                errno = EIO;
            return KV_EIO;
        }
        p += r;
        off += (uint64_t)r;
        n -= (size_t)r;
    }
    return KV_OK;
}

int kv_env_is_pow2_u32(uint32_t v)
{
    return v != 0u && (v & (v - 1u)) == 0u;
}

void* kv_env_mmap_ro(const kv_env_t* env, void* file, uint64_t* out_size)
{
    struct stat st;
    void* map;
    size_t sz;
    if (env != kv_env_posix() || !file)
        return NULL;
    if (fstat(px_fd(file), &st) != 0 || !S_ISREG(st.st_mode) || st.st_size <= 0)
        return NULL;
    if ((uint64_t)st.st_size > SIZE_MAX)
        return NULL;
    sz = (size_t)st.st_size;
    map = mmap(NULL, sz, PROT_READ, MAP_PRIVATE, px_fd(file), 0);
    if (map == MAP_FAILED)
        return NULL;
    (void)madvise(map, sz, MADV_RANDOM);
    *out_size = (uint64_t)sz;
    return map;
}

void kv_env_munmap_ro(void* map, size_t size)
{
    if (map && size)
        (void)munmap(map, size);
}

void kv_env_madvise_ro(void* map, size_t size, int sequential)
{
    if (map && size)
        (void)madvise(map, size, sequential ? MADV_SEQUENTIAL : MADV_RANDOM);
}

void kv_env_madvise_cold(void* map, size_t size)
{
    if (!map || !size)
        return;
#if defined(__linux__)
#ifdef MADV_PAGEOUT
    if (madvise(map, size, MADV_PAGEOUT) == 0)
        return;
#endif
#ifdef MADV_COLD
    if (madvise(map, size, MADV_COLD) == 0)
        return;
#endif
#endif
    (void)madvise(map, size, MADV_DONTNEED);
}

void kv_env_madvise_preload(void* map, size_t size)
{
    if (!map || !size)
        return;
#if defined(__linux__) && defined(MADV_POPULATE_READ)
    if (madvise(map, size, MADV_POPULATE_READ) == 0)
        return;
#endif
    (void)madvise(map, size, MADV_WILLNEED);
}

uint64_t kv_env_resident_bytes(const void* map, size_t size)
{
    long ps_l;
    size_t ps, npages, p = 0;
    uint64_t res = 0;
#if defined(__APPLE__)
    char vec[1024];
#else
    unsigned char vec[1024];
#endif
    if (!map || !size)
        return 0;
    ps_l = sysconf(_SC_PAGESIZE);
    ps = ps_l > 0 ? (size_t)ps_l : 4096u;
    npages = (size + ps - 1u) / ps;
    while (p < npages) {
        size_t chunk = npages - p;
        size_t clen;
        if (chunk > sizeof vec)
            chunk = sizeof vec;
        clen = chunk * ps;
        if (p * ps + clen > size)
            clen = size - p * ps;
        if (mincore(DYN_UNCONST((const uint8_t*)map + p * ps), clen, vec) == 0) {
            for (size_t i = 0; i < chunk; i++) {
                if (vec[i] & 1)
                    res += (uint64_t)ps;
            }
        }
        p += chunk;
    }
    return res;
}

int kv_env_sync_fd(int fd, int full)
{
    int rc;
    if (fd < 0)
        return KV_EINVAL;
#if defined(__APPLE__)
    if (full) {
#ifdef F_FULLFSYNC
        do {
            rc = fcntl(fd, F_FULLFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return KV_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return KV_EIO;
#endif
    } else {
#ifdef F_BARRIERFSYNC
        do {
            rc = fcntl(fd, F_BARRIERFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return KV_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return KV_EIO;
#endif
    }
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? KV_OK : KV_EIO;
#elif defined(__linux__)
    do {
        rc = full ? fsync(fd) : fdatasync(fd);
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? KV_OK : KV_EIO;
#else
    (void)full;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return rc == 0 ? KV_OK : KV_EIO;
#endif
}

int kv_env_sync_barrier(const kv_env_t* env, void* file, int full)
{
    if (!file)
        return KV_EINVAL;
    if (!env || env == kv_env_posix())
        return kv_env_sync_fd(px_fd(file), full);
    return env->sync(env->ud, file) == 0 ? KV_OK : KV_EIO;
}

int kv_env_mkdir_p(const char* dir)
{
    size_t len;
    char buf[PATH_MAX];
    struct stat st;
    if (!dir || !*dir)
        return KV_EINVAL;
    len = strlen(dir);
    if (len >= PATH_MAX)
        return KV_EINVAL;
    memcpy(buf, dir, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = '\0';
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST)
                return KV_EIO;
            buf[i] = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST)
        return KV_EIO;
    if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode))
        return KV_EIO;
    return KV_OK;
}

int kv_env_open_meta_fd(const char* path, int read_only, int create, int* out_fd)
{
    int flags = O_CLOEXEC | O_NONBLOCK;
    int fd, rc;
    struct stat st;
    if (!path || !*path || !out_fd)
        return KV_EINVAL;
    *out_fd = -1;
    if (read_only)
        flags |= O_RDONLY;
    else
        flags |= O_RDWR | (create ? O_CREAT : 0);
    fd = open(path, flags, 0600);
    if (fd < 0) {
        if (errno == ENOENT)
            return KV_NOTFOUND;
        return KV_EIO;
    }
    if (fstat(fd, &st) != 0 || !S_ISREG(st.st_mode)) {
        close(fd);
        return KV_EIO;
    }
    do {
        rc = flock(fd, (read_only ? LOCK_SH : LOCK_EX) | LOCK_NB);
    } while (rc < 0 && errno == EINTR);
    if (rc != 0) {
        int err = errno;
        close(fd);
        errno = err;
        return (err == EWOULDBLOCK || err == EAGAIN) ? KV_EBUSY : KV_EIO;
    }
    *out_fd = fd;
    return KV_OK;
}

int kv_env_sync_dir_path(const char* dir, int full)
{
    int fd, rc, err;
    if (!dir || !*dir)
        return KV_EINVAL;
    fd = open(dir, O_RDONLY | O_CLOEXEC);
    if (fd < 0)
        return KV_EIO;
    rc = kv_env_sync_fd(fd, full);
    err = errno;
    close(fd);
    errno = err;
    return (rc != KV_OK && err != EINVAL && err != ENOTSUP) ? KV_EIO : KV_OK;
}

int kv_env_pwrite_all(int fd, const void* buf, size_t len, uint64_t off)
{
    const uint8_t* p = (const uint8_t*)buf;
    while (len) {
        ssize_t r = pwrite(fd, p, len, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r <= 0) {
            if (!r)
                errno = EIO;
            return KV_EIO;
        }
        p += r;
        off += (uint64_t)r;
        len -= (size_t)r;
    }
    return KV_OK;
}

int kv_env_pread_all(int fd, void* buf, size_t len, uint64_t off)
{
    uint8_t* p = (uint8_t*)buf;
    while (len) {
        ssize_t r = pread(fd, p, len, (off_t)off);
        if (r < 0 && errno == EINTR)
            continue;
        if (r < 0)
            return KV_EIO;
        if (r == 0)
            return KV_ECORRUPT;
        p += r;
        off += (uint64_t)r;
        len -= (size_t)r;
    }
    return KV_OK;
}

int kv_env_sync_file_path(const kv_env_t* env, const char* path, int full)
{
    if (!path || !*path)
        return KV_EINVAL;
    if (!env || env == kv_env_posix()) {
        int fd = open(path, O_RDWR | O_CLOEXEC);
        int rc;
        if (fd < 0 && (errno == EACCES || errno == EROFS))
            fd = open(path, O_RDONLY | O_CLOEXEC);
        if (fd < 0)
            return KV_EIO;
        rc = kv_env_sync_fd(fd, full);
        close(fd);
        return rc;
    }
    {
        void* f = env->open_read ? env->open_read(env->ud, path) : env->open(env->ud, path);
        int rc;
        if (!f)
            return KV_EIO;
        rc = env->sync(env->ud, f) == 0 ? KV_OK : KV_EIO;
        env->close(env->ud, f);
        return rc;
    }
}
