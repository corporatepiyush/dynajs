#ifndef MDS_SYS_H
#define MDS_SYS_H

#include "mds-common.h"

#ifdef __cplusplus
extern "C" {
#endif

size_t mds_sys_pagesize(void);
int mds_sys_mkdir_p(const char* path);
int mds_sys_lock_fd(int fd, int read_only);
void mds_sys_unlock_fd(int fd);

// Preallocates storage before extending file size to prevent disk-full SIGBUS
int mds_sys_prealloc_extend(int fd, uint64_t cur_bytes, uint64_t new_bytes);

// Reserves max_bytes VA (0 RSS) and maps committed_bytes of fd at base; base never moves up to max_bytes
void* mds_sys_map_file_reserve(int fd, size_t committed_bytes, size_t max_bytes, int read_only);
int mds_sys_map_file_grow(void* base, int fd, size_t old_bytes, size_t new_bytes, size_t max_bytes, int read_only);

// Reserves max_bytes anonymous VA (0 RSS) and commits committed_bytes via mprotect
void* mds_sys_map_anon_reserve(size_t committed_bytes, size_t max_bytes);
int mds_sys_map_anon_grow(void* base, size_t old_bytes, size_t new_bytes, size_t max_bytes);

void mds_sys_unmap(void* base, size_t reserved_bytes);

// Access pattern and prefetch hints (Linux 6.15+ PIDFD_SELF / macOS F_RDADVISEV + F_RDAHEAD)
void mds_sys_advise_random(int fd, void* base, size_t len);
void mds_sys_advise_sequential(int fd, void* base, size_t len);
void mds_sys_advise_hugepage(void* base, size_t len, int collapse);
void mds_sys_prefetch_vec(int fd, void* base, const uint64_t* offs, const uint32_t* lens, size_t n, int keep_hot);
int mds_sys_preload(int fd, void* base, size_t len, int writable);

// Cold eviction (Linux MADV_COLD/MADV_PAGEOUT; macOS file MADV_DONTNEED / anon MADV_FREE_REUSABLE)
void mds_sys_evict_cold(void* base, size_t len, int is_file, int hard);
void mds_sys_zero_anon(void* base, size_t len);

// Tier 1 non-blocking OS writeback hint (NEVER hard-syncs)
void mds_sys_bg_writeback(int fd, void* base, size_t off, size_t len);

// User-only persist primitives (ONLY called from mds_store_persist)
int mds_sys_persist_range(int fd, void* base, size_t off, size_t len);
int mds_sys_barrier(int fd, int full);

// Best-effort resident bytes query (Linux cachestat / macOS mincore)
uint64_t mds_sys_resident_bytes(int fd, void* base, size_t len, int is_file);

#ifdef __cplusplus
}
#endif

#endif
