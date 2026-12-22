#ifndef ARROWK_INTERNAL_H
#define ARROWK_INTERNAL_H

#include "arrowk.h"
#include <string.h>

static inline uint16_t arrowk_rd16(const uint8_t* p)
{
    uint16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int16_t arrowk_rdi16(const uint8_t* p)
{
    int16_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint32_t arrowk_rd32(const uint8_t* p)
{
    uint32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int32_t arrowk_rdi32(const uint8_t* p)
{
    int32_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline uint64_t arrowk_rd64(const uint8_t* p)
{
    uint64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline int64_t arrowk_rdi64(const uint8_t* p)
{
    int64_t v;
    memcpy(&v, p, sizeof(v));
    return v;
}

static inline void arrowk_wr16(uint8_t* p, uint16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void arrowk_wri16(uint8_t* p, int16_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void arrowk_wr32(uint8_t* p, uint32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void arrowk_wri32(uint8_t* p, int32_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void arrowk_wr64(uint8_t* p, uint64_t v)
{
    memcpy(p, &v, sizeof(v));
}

static inline void arrowk_wri64(uint8_t* p, int64_t v)
{
    memcpy(p, &v, sizeof(v));
}

#define ARROWK_FB_MAX_SLOTS 16u

typedef struct {
    const uint8_t* buf;
    size_t len;
    size_t pos;
    size_t vtable_pos;
    uint16_t vtable_len;
    uint16_t obj_len;
} arrowk_fb_table_t;

typedef struct {
    uint8_t* buf;
    size_t cap;
    size_t head;
    uint32_t fields[ARROWK_FB_MAX_SLOTS];
    uint32_t nslots;
    uint32_t table_start;
    size_t min_align;
    int in_table;
} arrowk_fb_builder_t;

arrowk_err_t arrowk_fb_root_table(const uint8_t* buf, size_t len, arrowk_fb_table_t* out);
arrowk_err_t arrowk_fb_table_at(const uint8_t* buf, size_t len, size_t pos, arrowk_fb_table_t* out);

/* Return 1 if present, 0 if absent, -1 if out-of-bounds. */
int arrowk_fb_field_pos(const arrowk_fb_table_t* t, uint16_t slot, size_t size, size_t* out_pos);

arrowk_err_t arrowk_fb_get_u8(const arrowk_fb_table_t* t, uint16_t slot, uint8_t def, uint8_t* out);
arrowk_err_t arrowk_fb_get_i8(const arrowk_fb_table_t* t, uint16_t slot, int8_t def, int8_t* out);
arrowk_err_t arrowk_fb_get_i16(const arrowk_fb_table_t* t, uint16_t slot, int16_t def, int16_t* out);
arrowk_err_t arrowk_fb_get_i32(const arrowk_fb_table_t* t, uint16_t slot, int32_t def, int32_t* out);
arrowk_err_t arrowk_fb_get_i64(const arrowk_fb_table_t* t, uint16_t slot, int64_t def, int64_t* out);
arrowk_err_t arrowk_fb_get_table(const arrowk_fb_table_t* t, uint16_t slot,
    arrowk_fb_table_t* out, int* present);
arrowk_err_t arrowk_fb_get_string(const arrowk_fb_table_t* t, uint16_t slot,
    const char** out_ptr, size_t* out_len, int* present);
arrowk_err_t arrowk_fb_get_vector(const arrowk_fb_table_t* t, uint16_t slot, size_t elem_size,
    size_t* out_data_pos, uint32_t* out_len, int* present);
arrowk_err_t arrowk_fb_vec_table_at(const uint8_t* buf, size_t len, size_t data_pos,
    uint32_t idx, arrowk_fb_table_t* out);

void arrowk_fb_init(arrowk_fb_builder_t* b);
void arrowk_fb_free(arrowk_fb_builder_t* b);
uint32_t arrowk_fb_offset(const arrowk_fb_builder_t* b);
arrowk_err_t arrowk_fb_prep(arrowk_fb_builder_t* b, size_t align, size_t extra);
arrowk_err_t arrowk_fb_push_bytes(arrowk_fb_builder_t* b, const void* src, size_t n);
arrowk_err_t arrowk_fb_create_string(arrowk_fb_builder_t* b, const char* s, size_t len, uint32_t* out_off);
arrowk_err_t arrowk_fb_create_uoffset_vec(arrowk_fb_builder_t* b, const uint32_t* offs,
    uint32_t count, uint32_t* out_off);
arrowk_err_t arrowk_fb_create_struct_vec(arrowk_fb_builder_t* b, const void* data,
    uint32_t count, size_t elem_size, size_t elem_align, uint32_t* out_off);

arrowk_err_t arrowk_fb_start_table(arrowk_fb_builder_t* b, uint32_t nslots);
arrowk_err_t arrowk_fb_add_u8(arrowk_fb_builder_t* b, uint32_t slot, uint8_t v, uint8_t def);
arrowk_err_t arrowk_fb_add_i8(arrowk_fb_builder_t* b, uint32_t slot, int8_t v, int8_t def);
arrowk_err_t arrowk_fb_add_i16(arrowk_fb_builder_t* b, uint32_t slot, int16_t v, int16_t def);
arrowk_err_t arrowk_fb_add_i32(arrowk_fb_builder_t* b, uint32_t slot, int32_t v, int32_t def);
arrowk_err_t arrowk_fb_add_i64(arrowk_fb_builder_t* b, uint32_t slot, int64_t v, int64_t def);
arrowk_err_t arrowk_fb_add_uoffset(arrowk_fb_builder_t* b, uint32_t slot, uint32_t off);
arrowk_err_t arrowk_fb_end_table(arrowk_fb_builder_t* b, uint32_t* out_off);
arrowk_err_t arrowk_fb_finish(arrowk_fb_builder_t* b, uint32_t root_off);

#endif
