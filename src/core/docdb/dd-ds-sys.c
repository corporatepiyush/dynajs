#include "dd-ds-sys.h"

#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdlib.h>
#include <sys/file.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/uio.h>
#include <unistd.h>

#if defined(__linux__)
#include <sys/syscall.h>
#include <sys/vfs.h>
#if defined(__has_include)
#if __has_include(<linux/mman.h>)
#include <linux/mman.h>
#endif
#if __has_include(<linux/fs.h>)
#include <linux/fs.h>
#endif
#endif
#endif

#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
#include <arm_acle.h>
#define DDDS_HW_CRC32C 1
#elif (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE4_2__)
#include <nmmintrin.h>
#define DDDS_HW_CRC32C 1
#endif

#ifndef DDDS_HW_CRC32C
// Software Castagnoli CRC32C table fallback (lazy-initialized once via atomic flag)
static uint32_t ddds_crc32c_tab[256];
static _Atomic int ddds_crc32c_ready;

static void ddds_crc32c_init_tab(void)
{
    if (atomic_load_explicit(&ddds_crc32c_ready, memory_order_acquire) == 2)
        return;
    int expected = 0;
    if (atomic_compare_exchange_strong_explicit(
            &ddds_crc32c_ready, &expected, 1, memory_order_acq_rel, memory_order_acquire)) {
        for (uint32_t i = 0; i < 256u; i++) {
            uint32_t c = i;
            for (int k = 0; k < 8; k++)
                c = (c & 1u) ? (0x82F63B78u ^ (c >> 1)) : (c >> 1);
            ddds_crc32c_tab[i] = c;
        }
        atomic_store_explicit(&ddds_crc32c_ready, 2, memory_order_release);
    } else {
        while (atomic_load_explicit(&ddds_crc32c_ready, memory_order_acquire) != 2) {
#if defined(__aarch64__)
            __asm__ volatile("yield");
#elif defined(__x86_64__) || defined(_M_X64)
            __asm__ volatile("pause");
#else
            sched_yield();
#endif
        }
    }
}
#endif

uint32_t ddds_crc32c_update(uint32_t crc, const void* data, size_t len)
{
    if (!data || len == 0)
        return crc;
    const uint8_t* p = (const uint8_t*)data;
    uint32_t c = ~crc;
#if defined(__aarch64__) && defined(__ARM_FEATURE_CRC32)
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        c = __crc32cd(c, w);
        p += 8;
        len -= 8;
    }
    while (len > 0) {
        c = __crc32cb(c, *p++);
        len--;
    }
#elif (defined(__x86_64__) || defined(_M_X64)) && defined(__SSE4_2__)
    uint64_t c64 = c;
    while (len >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        c64 = _mm_crc32_u64(c64, w);
        p += 8;
        len -= 8;
    }
    c = (uint32_t)c64;
    while (len > 0) {
        c = _mm_crc32_u8(c, *p++);
        len--;
    }
#else
    ddds_crc32c_init_tab();
    while (len > 0) {
        c = ddds_crc32c_tab[(c ^ *p++) & 0xFFu] ^ (c >> 8);
        len--;
    }
#endif
    return ~c;
}

uint32_t ddds_crc32c(const void* data, size_t len)
{
    return ddds_crc32c_update(0u, data, len);
}

size_t ddds_sys_pagesize(void)
{
    long ps = sysconf(_SC_PAGESIZE);
    return (ps > 0) ? (size_t)ps : 4096u;
}

int ddds_sys_mkdir_p(const char* path)
{
    if (!path || !path[0])
        return DDDS_ERR_INVALID;
    size_t len = strlen(path);
    if (len >= PATH_MAX)
        return DDDS_ERR_INVALID;
    char buf[PATH_MAX];
    memcpy(buf, path, len + 1);
    while (len > 1 && buf[len - 1] == '/')
        buf[--len] = '\0';
    for (size_t i = 1; i < len; i++) {
        if (buf[i] == '/') {
            buf[i] = '\0';
            if (mkdir(buf, 0755) != 0 && errno != EEXIST)
                return DDDS_ERR_IO;
            buf[i] = '/';
        }
    }
    if (mkdir(buf, 0755) != 0 && errno != EEXIST)
        return DDDS_ERR_IO;
    struct stat st;
    if (stat(buf, &st) != 0 || !S_ISDIR(st.st_mode))
        return DDDS_ERR_IO;
    return DDDS_OK;
}

int ddds_sys_lock_fd(int fd, int read_only)
{
#ifdef F_OFD_SETLK
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = read_only ? F_RDLCK : F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = 0;
    fl.l_len = 0;
    int rc;
    do {
        rc = fcntl(fd, F_OFD_SETLK, &fl);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0)
        return DDDS_OK;
    if (errno == EACCES || errno == EAGAIN)
        return DDDS_ERR_LOCKED;
    if (errno != EINVAL && errno != ENOTSUP && errno != EOPNOTSUPP)
        return DDDS_ERR_IO;
#endif
    int op = (read_only ? LOCK_SH : LOCK_EX) | LOCK_NB;
    int rc2;
    do {
        rc2 = flock(fd, op);
    } while (rc2 < 0 && errno == EINTR);
    if (rc2 == 0)
        return DDDS_OK;
    if (errno == EWOULDBLOCK || errno == EAGAIN)
        return DDDS_ERR_LOCKED;
    return DDDS_ERR_IO;
}

void ddds_sys_unlock_fd(int fd)
{
    if (fd < 0)
        return;
#ifdef F_OFD_SETLK
    struct flock fl;
    memset(&fl, 0, sizeof(fl));
    fl.l_type = F_UNLCK;
    fl.l_whence = SEEK_SET;
    int rc;
    do {
        rc = fcntl(fd, F_OFD_SETLK, &fl);
    } while (rc < 0 && errno == EINTR);
    if (rc == 0)
        return;
#endif
    int rc2;
    do {
        rc2 = flock(fd, LOCK_UN);
    } while (rc2 < 0 && errno == EINTR);
}

int ddds_sys_prealloc_extend(int fd, uint64_t cur_bytes, uint64_t new_bytes)
{
    if (new_bytes <= cur_bytes)
        return DDDS_OK;
    uint64_t delta = new_bytes - cur_bytes;
#if defined(__APPLE__) && defined(F_PREALLOCATE)
    fstore_t fs;
    memset(&fs, 0, sizeof(fs));
    fs.fst_flags = F_ALLOCATECONTIG;
    fs.fst_posmode = F_PEOFPOSMODE;
    fs.fst_offset = 0;
    fs.fst_length = (off_t)delta;
    if (fcntl(fd, F_PREALLOCATE, &fs) < 0) {
        fs.fst_flags = F_ALLOCATEALL;
        if (fcntl(fd, F_PREALLOCATE, &fs) < 0 && (errno == ENOSPC || errno == EDQUOT || errno == EFBIG))
            return DDDS_ERR_IO;
    }
#elif defined(__linux__)
    struct statfs sfs;
    // Skip fallocate on tmpfs/ramfs (eagerly populates RAM) and avoid glibc posix_fallocate zero-write fallback
    if (fstatfs(fd, &sfs) == 0 && (unsigned long)sfs.f_type != 0x01021994ul
        && (unsigned long)sfs.f_type != 0x858458f6ul) {
        int frc;
        do {
            frc = fallocate(fd, 0, (off_t)cur_bytes, (off_t)delta);
        } while (frc < 0 && errno == EINTR);
        if (frc == 0)
            return DDDS_OK;
        if (errno == ENOSPC || errno == EFBIG || errno == EDQUOT)
            return DDDS_ERR_IO;
    }
#endif
    int rc;
    do {
        rc = ftruncate(fd, (off_t)new_bytes);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDDS_OK : DDDS_ERR_IO;
}

void* ddds_sys_map_file_reserve(int fd, size_t committed_bytes, size_t max_bytes, int read_only)
{
    if (max_bytes == 0 || committed_bytes > max_bytes)
        return NULL;
    int res_flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    res_flags |= MAP_NORESERVE;
#endif
    void* base = mmap(NULL, max_bytes, PROT_NONE, res_flags, -1, 0);
    if (base == MAP_FAILED)
        return NULL;
    if (committed_bytes > 0) {
        int prot = read_only ? PROT_READ : (PROT_READ | PROT_WRITE);
        int flags = (read_only ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED;
#if defined(__APPLE__) && defined(MAP_RESILIENT_MEDIA)
        if (read_only)
            flags |= MAP_RESILIENT_MEDIA;
#endif
        void* p = mmap(base, committed_bytes, prot, flags, fd, 0);
        if (p == MAP_FAILED) {
#if defined(__APPLE__) && defined(MAP_RESILIENT_MEDIA)
            if (read_only) {
                flags &= ~MAP_RESILIENT_MEDIA;
                p = mmap(base, committed_bytes, prot, flags, fd, 0);
            }
#endif
            if (p == MAP_FAILED) {
                munmap(base, max_bytes);
                return NULL;
            }
        }
    }
    return base;
}

int ddds_sys_map_file_grow(void* base, int fd, size_t old_bytes, size_t new_bytes, size_t max_bytes, int read_only)
{
    if (!base || new_bytes <= old_bytes || new_bytes > max_bytes)
        return DDDS_ERR_INVALID;
    size_t pg = ddds_sys_pagesize();
    size_t aligned_old = old_bytes & ~(pg - 1u);
    size_t aligned_new = (new_bytes + pg - 1u) & ~(pg - 1u);
    if (aligned_new > max_bytes)
        aligned_new = max_bytes;
    int prot = read_only ? PROT_READ : (PROT_READ | PROT_WRITE);
    int flags = (read_only ? MAP_PRIVATE : MAP_SHARED) | MAP_FIXED;
#if defined(__APPLE__) && defined(MAP_RESILIENT_MEDIA)
    if (read_only)
        flags |= MAP_RESILIENT_MEDIA;
#endif
    size_t add = aligned_new - aligned_old;
    void* target = (uint8_t*)base + aligned_old;
    void* p = mmap(target, add, prot, flags, fd, (off_t)aligned_old);
    if (p == MAP_FAILED) {
#if defined(__APPLE__) && defined(MAP_RESILIENT_MEDIA)
        if (read_only) {
            flags &= ~MAP_RESILIENT_MEDIA;
            p = mmap(target, add, prot, flags, fd, (off_t)aligned_old);
        }
#endif
        if (p == MAP_FAILED)
            return DDDS_ERR_IO;
    }
    return DDDS_OK;
}

void* ddds_sys_map_anon_reserve(size_t committed_bytes, size_t max_bytes)
{
    if (max_bytes == 0 || committed_bytes > max_bytes)
        return NULL;
    int flags = MAP_PRIVATE | MAP_ANON;
#ifdef MAP_NORESERVE
    flags |= MAP_NORESERVE;
#endif
    void* base = mmap(NULL, max_bytes, PROT_NONE, flags, -1, 0);
    if (base == MAP_FAILED)
        return NULL;
    if (committed_bytes > 0) {
        if (mprotect(base, committed_bytes, PROT_READ | PROT_WRITE) != 0) {
            munmap(base, max_bytes);
            return NULL;
        }
    }
    return base;
}

int ddds_sys_map_anon_grow(void* base, size_t old_bytes, size_t new_bytes, size_t max_bytes)
{
    if (!base || new_bytes <= old_bytes || new_bytes > max_bytes)
        return DDDS_ERR_INVALID;
    size_t pg = ddds_sys_pagesize();
    size_t aligned_old = old_bytes & ~(pg - 1u);
    size_t aligned_new = (new_bytes + pg - 1u) & ~(pg - 1u);
    if (aligned_new > max_bytes)
        aligned_new = max_bytes;
    if (mprotect((uint8_t*)base + aligned_old, aligned_new - aligned_old, PROT_READ | PROT_WRITE) != 0)
        return DDDS_ERR_OOM;
    return DDDS_OK;
}

void ddds_sys_unmap(void* base, size_t reserved_bytes)
{
    if (base && reserved_bytes > 0)
        (void)munmap(base, reserved_bytes);
}

void ddds_sys_advise_random(int fd, void* base, size_t len)
{
#if defined(__APPLE__) && defined(F_RDAHEAD)
    if (fd >= 0)
        (void)fcntl(fd, F_RDAHEAD, 0);
#elif defined(__linux__)
    if (fd >= 0)
        (void)posix_fadvise(fd, 0, 0, POSIX_FADV_RANDOM);
#else
    (void)fd;
#endif
    if (base && len > 0)
        (void)madvise(base, len, MADV_RANDOM);
}

void ddds_sys_advise_sequential(int fd, void* base, size_t len)
{
#if defined(__APPLE__) && defined(F_RDAHEAD)
    if (fd >= 0)
        (void)fcntl(fd, F_RDAHEAD, 1);
#elif defined(__linux__)
    if (fd >= 0)
        (void)posix_fadvise(fd, 0, 0, POSIX_FADV_SEQUENTIAL);
#else
    (void)fd;
#endif
    if (base && len > 0)
        (void)madvise(base, len, MADV_SEQUENTIAL);
}

void ddds_sys_advise_hugepage(void* base, size_t len, int collapse)
{
    if (!base || len < (2u * 1024u * 1024u))
        return;
#if defined(__linux__)
#ifdef MADV_HUGEPAGE
    (void)madvise(base, len, MADV_HUGEPAGE);
#endif
#ifdef MADV_COLLAPSE
    if (collapse)
        (void)madvise(base, len, MADV_COLLAPSE);
#else
    (void)collapse;
#endif
#else
    (void)collapse;
#endif
}

void ddds_sys_prefetch_vec(int fd, void* base, const uint64_t* offs, const uint32_t* lens, size_t n, int keep_hot)
{
    if (!offs || !lens || n == 0)
        return;
#if defined(__APPLE__) && defined(F_RDADVISEV)
    if (fd >= 0) {
        size_t pos = 0;
        while (pos < n) {
            size_t chunk = n - pos;
            if (chunk > READ_ADVISE_RANGES_MAX)
                chunk = READ_ADVISE_RANGES_MAX;
            struct radvisory ranges[READ_ADVISE_RANGES_MAX];
            for (size_t i = 0; i < chunk; i++) {
                ranges[i].ra_offset = (off_t)offs[pos + i];
                ranges[i].ra_count = (int)lens[pos + i];
            }
            struct radvisoryv rav;
            rav.rav_flags = keep_hot ? F_RDADVISEV_NOAGE : 0u;
            rav.rav_count = (unsigned int)chunk;
            rav.rav_ranges = ranges;
            if (fcntl(fd, F_RDADVISEV, &rav) == 0) {
                pos += chunk;
                continue;
            }
            break;
        }
        if (pos == n)
            return;
    }
#elif defined(__linux__) && defined(__NR_process_madvise) && defined(PIDFD_SELF)
    (void)fd;
    (void)keep_hot;
    if (base) {
        size_t pos = 0;
        while (pos < n) {
            size_t chunk = n - pos;
            if (chunk > 64u)
                chunk = 64u;
            struct iovec iov[64];
            for (size_t i = 0; i < chunk; i++) {
                iov[i].iov_base = (uint8_t*)base + offs[pos + i];
                iov[i].iov_len = lens[pos + i];
            }
            long rc = syscall(__NR_process_madvise, PIDFD_SELF, iov, chunk, MADV_WILLNEED, 0u);
            if (rc >= 0) {
                pos += chunk;
                continue;
            }
            break;
        }
        if (pos == n)
            return;
    }
#else
    (void)fd;
    (void)keep_hot;
#endif
    if (base) {
        for (size_t i = 0; i < n; i++)
            (void)madvise((uint8_t*)base + offs[i], lens[i], MADV_WILLNEED);
    }
}

int ddds_sys_preload(int fd, void* base, size_t len, int writable)
{
    if (!base || len == 0)
        return DDDS_OK;
#if defined(__linux__)
    (void)fd;
#ifdef MADV_POPULATE_WRITE
    int adv = writable ? MADV_POPULATE_WRITE : MADV_POPULATE_READ;
    if (madvise(base, len, adv) == 0)
        return DDDS_OK;
    if (errno == ENOMEM)
        return DDDS_ERR_OOM;
#else
    (void)writable;
#endif
    (void)madvise(base, len, MADV_WILLNEED);
    return DDDS_OK;
#elif defined(__APPLE__) && defined(F_RDADVISEV)
    (void)writable;
    if (fd >= 0 && len <= (size_t)INT_MAX) {
        struct radvisory r;
        r.ra_offset = 0;
        r.ra_count = (int)len;
        struct radvisoryv rav;
        rav.rav_flags = F_RDADVISEV_NOAGE;
        rav.rav_count = 1;
        rav.rav_ranges = &r;
        if (fcntl(fd, F_RDADVISEV, &rav) == 0)
            return DDDS_OK;
    }
    (void)madvise(base, len, MADV_WILLNEED);
    return DDDS_OK;
#else
    (void)fd;
    (void)writable;
    (void)madvise(base, len, MADV_WILLNEED);
    return DDDS_OK;
#endif
}

void ddds_sys_evict_cold(void* base, size_t len, int is_file, int hard)
{
    if (!base || len == 0)
        return;
#if defined(__linux__)
    (void)is_file;
#ifdef MADV_PAGEOUT
    if (hard) {
        if (madvise(base, len, MADV_PAGEOUT) == 0)
            return;
    }
#else
    (void)hard;
#endif
#ifdef MADV_COLD
    (void)madvise(base, len, MADV_COLD);
#else
    if (is_file)
        (void)madvise(base, len, MADV_DONTNEED);
#endif
#elif defined(__APPLE__)
    (void)hard;
    if (is_file) {
        // XNU MADV_PAGEOUT is kernel-internal (EPERM); file-backed cold eviction uses MADV_DONTNEED.
        // Anonymous memory must NOT use MADV_FREE_REUSABLE because XNU can zero live pages.
        (void)madvise(base, len, MADV_DONTNEED);
    }
#else
    (void)hard;
    if (is_file)
        (void)madvise(base, len, MADV_DONTNEED);
#endif
}

void ddds_sys_zero_anon(void* base, size_t len)
{
    if (!base || len == 0)
        return;
    size_t pg = ddds_sys_pagesize();
    if (pg > 0u && ((uintptr_t)base & (pg - 1u)) == 0u && (len & (pg - 1u)) == 0u) {
#if defined(__APPLE__)
        int zflags = MAP_PRIVATE | MAP_ANON | MAP_FIXED;
#ifdef MAP_NORESERVE
        zflags |= MAP_NORESERVE;
#endif
        if (mmap(base, len, PROT_READ | PROT_WRITE, zflags, -1, 0) != MAP_FAILED)
            return;
#elif defined(__linux__)
        if (madvise(base, len, MADV_DONTNEED) == 0)
            return;
#endif
    }
    memset(base, 0, len);
}

void ddds_sys_bg_writeback(int fd, void* base, size_t off, size_t len)
{
    if (len == 0)
        return;
#if defined(__linux__)
    (void)base;
    if (fd >= 0)
        (void)sync_file_range(fd, (off64_t)off, (off64_t)len, SYNC_FILE_RANGE_WRITE);
#else
    (void)fd;
    if (base) {
        size_t pg = ddds_sys_pagesize();
        size_t aoff = pg ? (off & ~(pg - 1u)) : off;
        size_t alen = len + (off - aoff);
        (void)msync((uint8_t*)base + aoff, alen, MS_ASYNC);
    }
#endif
}

int ddds_sys_persist_range(int fd, void* base, size_t off, size_t len)
{
    (void)fd;
    if (!base || len == 0)
        return DDDS_OK;
    size_t pg = ddds_sys_pagesize();
    size_t aoff = pg ? (off & ~(pg - 1u)) : off;
    size_t alen = len + (off - aoff);
    int rc;
    do {
        rc = msync((uint8_t*)base + aoff, alen, MS_SYNC);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDDS_OK : DDDS_ERR_IO;
}

int ddds_sys_barrier(int fd, int full)
{
    if (fd < 0)
        return DDDS_OK;
    int rc;
#if defined(__APPLE__)
    if (full) {
#ifdef F_FULLFSYNC
        do {
            rc = fcntl(fd, F_FULLFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return DDDS_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return DDDS_ERR_IO;
#endif
    } else {
#ifdef F_BARRIERFSYNC
        do {
            rc = fcntl(fd, F_BARRIERFSYNC);
        } while (rc < 0 && errno == EINTR);
        if (rc == 0)
            return DDDS_OK;
        if (errno != ENOTSUP && errno != EINVAL && errno != ENOTTY && errno != EOPNOTSUPP)
            return DDDS_ERR_IO;
#endif
    }
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDDS_OK : DDDS_ERR_IO;
#elif defined(__linux__)
    do {
        rc = full ? fsync(fd) : fdatasync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDDS_OK : DDDS_ERR_IO;
#else
    (void)full;
    do {
        rc = fsync(fd);
    } while (rc < 0 && errno == EINTR);
    return (rc == 0) ? DDDS_OK : DDDS_ERR_IO;
#endif
}

uint64_t ddds_sys_resident_bytes(int fd, void* base, size_t len, int is_file)
{
    if (!base || len == 0)
        return 0;
    size_t ps = ddds_sys_pagesize();
#if defined(__linux__) && defined(__NR_cachestat)
    if (is_file && fd >= 0) {
        struct {
            uint64_t off;
            uint64_t len;
        } range = { 0, (uint64_t)len };
        struct {
            uint64_t nr_cache;
            uint64_t nr_dirty;
            uint64_t nr_writeback;
            uint64_t nr_evicted;
            uint64_t nr_recently_evicted;
        } cs;
        memset(&cs, 0, sizeof(cs));
        if (syscall(__NR_cachestat, fd, &range, &cs, 0u) == 0)
            return cs.nr_cache * (uint64_t)ps;
    }
#else
    (void)fd;
    (void)is_file;
#endif
    size_t npages = (len + ps - 1u) / ps;
    uint64_t res = 0;
#if defined(__APPLE__)
    char stack_vec[1024];
#else
    unsigned char stack_vec[1024];
#endif
    size_t p = 0;
    while (p < npages) {
        size_t chunk = npages - p;
        if (chunk > sizeof(stack_vec))
            chunk = sizeof(stack_vec);
        size_t clen = chunk * ps;
        if (p * ps + clen > len)
            clen = len - p * ps;
        if (mincore((uint8_t*)base + p * ps, clen, stack_vec) == 0) {
            for (size_t i = 0; i < chunk; i++) {
                if (stack_vec[i] & 1)
                    res += (uint64_t)ps;
            }
        }
        p += chunk;
    }
    return res;
}
