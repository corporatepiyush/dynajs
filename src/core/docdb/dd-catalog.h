#ifndef DYN_DOCDB_DD_CATALOG_H
#define DYN_DOCDB_DD_CATALOG_H

#include <stddef.h>
#include <stdint.h>

#include "dd-cat-sys.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DD_CAT_MAGIC "DYNADB01"
#define DD_CAT_VERSION 1u
#define DD_CAT_DIRTY (1u << 0)
#define DD_CAT_MAX_NAME 255u
#define DD_CAT_MAX_COLLS 65536u
#define DD_CAT_MAX_INDEXES 256u
#define DD_CAT_MAX_VECS 32u

typedef struct {
    uint8_t magic[8];
    uint32_t format_version;
    uint32_t endian_tag;
    uint32_t flags;
    uint32_t partition_size;
    uint64_t max_resident_bytes;
    uint32_t ring_default;
    uint32_t next_coll_id;
    uint32_t ncoll;
    uint32_t body_bytes;
    uint32_t body_crc32c;
    uint32_t hdr_crc32c;
    uint64_t clean_gen;
    uint32_t name_len;
    uint32_t meta_partition_size;
    uint8_t db_name[256];
    uint8_t reserved_pad[4096 - 72 - 256];
} dd_cat_hdr_t;

_Static_assert(sizeof(dd_cat_hdr_t) == 4096, "dd_cat_hdr_t must be 4096 bytes");

typedef struct {
    uint32_t ix_id;
    uint32_t spec_len;
    uint8_t* spec;
} dd_cat_ix_t;

typedef struct {
    uint32_t vec_id;
    uint32_t dim;
    uint32_t path_len;
    char* path;
} dd_cat_vec_t;

typedef struct {
    uint32_t coll_id;
    uint32_t next_ix_id;
    uint32_t next_vec_id;
    uint32_t ring_cap;
    uint32_t name_len;
    char* name;
    uint32_t opts_len;
    uint8_t* opts;
    uint32_t nix;
    dd_cat_ix_t* ix;
    uint32_t nvec;
    dd_cat_vec_t* vec;
} dd_cat_coll_t;

typedef struct {
    char* dir_path;
    int lock_fd;
    uint8_t is_disk;
    uint8_t read_only;
    uint8_t dirty;
    uint8_t pad0;
    uint32_t partition_size;
    uint32_t meta_partition_size;
    uint64_t max_resident_bytes;
    uint32_t ring_default;
    uint32_t next_coll_id;
    uint64_t clean_gen;
    char* db_name;
    size_t db_name_len;
    uint64_t persist_count;
} dd_catalog_t;

int dd_cat_create(dd_catalog_t* cat, const char* dir_path, const char* db_name, size_t db_name_len,
    uint32_t partition_size, uint32_t meta_partition_size, uint64_t max_resident_bytes, uint32_t ring_default);

int dd_cat_open(dd_catalog_t* cat, const char* dir_path, uint32_t expect_part_size, uint32_t expect_meta_part_size,
    uint64_t max_resident_bytes, int read_only, dd_cat_coll_t** out_colls, uint32_t* out_ncoll);

void dd_cat_colls_free(dd_cat_coll_t* colls, uint32_t ncoll);

int dd_cat_mark_dirty(dd_catalog_t* cat);

int dd_cat_set_name(dd_catalog_t* cat, const char* name, size_t len);

int dd_cat_write(dd_catalog_t* cat, const dd_cat_coll_t* colls, uint32_t ncoll, int clear_dirty, int persist_mode);

int dd_cat_verify(const dd_catalog_t* cat);

void dd_cat_close(dd_catalog_t* cat);

int dd_rmdir_rf(const char* path);

#ifdef __cplusplus
}
#endif

#endif
