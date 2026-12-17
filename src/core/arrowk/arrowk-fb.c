#include "arrowk-internal.h"
#include <stdlib.h>

#define ARROWK_FB_MAX_SIZE ((size_t)0x7ffffff0u)

arrowk_err_t arrowk_fb_table_at(const uint8_t* buf, size_t len, size_t pos, arrowk_fb_table_t* out)
{
    int32_t voff_rel;
    size_t vtable_pos;
    uint16_t vtable_len;
    uint16_t obj_len;

    if (!buf || !out)
        return ARROWK_ERR_INVAL;
    if (pos > len || len - pos < 4u)
        return ARROWK_ERR_PROTO;
    voff_rel = arrowk_rdi32(buf + pos);
    if (voff_rel >= 0) {
        size_t back = (size_t)voff_rel;
        if (back > pos)
            return ARROWK_ERR_PROTO;
        vtable_pos = pos - back;
    } else {
        uint64_t fwd = (uint64_t)(-(int64_t)voff_rel);
        if (fwd > (uint64_t)(len - pos))
            return ARROWK_ERR_PROTO;
        vtable_pos = pos + (size_t)fwd;
    }
    if (vtable_pos > len || len - vtable_pos < 4u)
        return ARROWK_ERR_PROTO;
    vtable_len = arrowk_rd16(buf + vtable_pos);
    obj_len = arrowk_rd16(buf + vtable_pos + 2u);
    if (vtable_len < 4u || (vtable_len & 1u) != 0u || (size_t)vtable_len > len - vtable_pos)
        return ARROWK_ERR_PROTO;
    if (obj_len < 4u || (size_t)obj_len > len - pos)
        return ARROWK_ERR_PROTO;
    out->buf = buf;
    out->len = len;
    out->pos = pos;
    out->vtable_pos = vtable_pos;
    out->vtable_len = vtable_len;
    out->obj_len = obj_len;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_root_table(const uint8_t* buf, size_t len, arrowk_fb_table_t* out)
{
    uint32_t root;

    if (!buf || !out || len < 4u)
        return ARROWK_ERR_PROTO;
    root = arrowk_rd32(buf);
    return arrowk_fb_table_at(buf, len, (size_t)root, out);
}

int arrowk_fb_field_pos(const arrowk_fb_table_t* t, uint16_t slot, size_t size, size_t* out_pos)
{
    size_t vslot = 4u + (size_t)slot * 2u;
    uint16_t foff;

    if (vslot + 2u > (size_t)t->vtable_len)
        return 0;
    foff = arrowk_rd16(t->buf + t->vtable_pos + vslot);
    if (foff == 0u)
        return 0;
    if ((size_t)foff > (size_t)t->obj_len || (size_t)t->obj_len - (size_t)foff < size)
        return -1;
    *out_pos = t->pos + (size_t)foff;
    return 1;
}

arrowk_err_t arrowk_fb_get_u8(const arrowk_fb_table_t* t, uint16_t slot, uint8_t def, uint8_t* out)
{
    size_t pos = 0;
    int rc = arrowk_fb_field_pos(t, slot, 1u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    *out = rc ? t->buf[pos] : def;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_i8(const arrowk_fb_table_t* t, uint16_t slot, int8_t def, int8_t* out)
{
    size_t pos = 0;
    int rc = arrowk_fb_field_pos(t, slot, 1u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    *out = rc ? (int8_t)t->buf[pos] : def;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_i16(const arrowk_fb_table_t* t, uint16_t slot, int16_t def, int16_t* out)
{
    size_t pos = 0;
    int rc = arrowk_fb_field_pos(t, slot, 2u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    *out = rc ? arrowk_rdi16(t->buf + pos) : def;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_i32(const arrowk_fb_table_t* t, uint16_t slot, int32_t def, int32_t* out)
{
    size_t pos = 0;
    int rc = arrowk_fb_field_pos(t, slot, 4u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    *out = rc ? arrowk_rdi32(t->buf + pos) : def;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_i64(const arrowk_fb_table_t* t, uint16_t slot, int64_t def, int64_t* out)
{
    size_t pos = 0;
    int rc = arrowk_fb_field_pos(t, slot, 8u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    *out = rc ? arrowk_rdi64(t->buf + pos) : def;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_table(const arrowk_fb_table_t* t, uint16_t slot,
    arrowk_fb_table_t* out, int* present)
{
    size_t pos = 0;
    uint32_t rel;
    int rc = arrowk_fb_field_pos(t, slot, 4u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    if (rc == 0) {
        if (present)
            *present = 0;
        return ARROWK_OK;
    }
    rel = arrowk_rd32(t->buf + pos);
    if ((size_t)rel > t->len - pos)
        return ARROWK_ERR_PROTO;
    if (present)
        *present = 1;
    return arrowk_fb_table_at(t->buf, t->len, pos + (size_t)rel, out);
}

arrowk_err_t arrowk_fb_get_string(const arrowk_fb_table_t* t, uint16_t slot,
    const char** out_ptr, size_t* out_len, int* present)
{
    size_t pos = 0;
    uint32_t rel;
    size_t spos;
    uint32_t slen;
    int rc = arrowk_fb_field_pos(t, slot, 4u, &pos);

    if (rc < 0)
        return ARROWK_ERR_PROTO;
    if (rc == 0) {
        *out_ptr = NULL;
        *out_len = 0;
        if (present)
            *present = 0;
        return ARROWK_OK;
    }
    rel = arrowk_rd32(t->buf + pos);
    if ((size_t)rel > t->len - pos)
        return ARROWK_ERR_PROTO;
    spos = pos + (size_t)rel;
    if (t->len - spos < 4u)
        return ARROWK_ERR_PROTO;
    slen = arrowk_rd32(t->buf + spos);
    if ((size_t)slen > t->len - spos - 4u)
        return ARROWK_ERR_PROTO;
    *out_ptr = (const char*)(t->buf + spos + 4u);
    *out_len = (size_t)slen;
    if (present)
        *present = 1;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_get_vector(const arrowk_fb_table_t* t, uint16_t slot, size_t elem_size,
    size_t* out_data_pos, uint32_t* out_len, int* present)
{
    size_t pos = 0;
    uint32_t rel;
    size_t vpos;
    uint32_t vlen;
    int rc = arrowk_fb_field_pos(t, slot, 4u, &pos);

    if (elem_size == 0u)
        return ARROWK_ERR_INVAL;
    if (rc < 0)
        return ARROWK_ERR_PROTO;
    if (rc == 0) {
        *out_data_pos = 0;
        *out_len = 0;
        if (present)
            *present = 0;
        return ARROWK_OK;
    }
    rel = arrowk_rd32(t->buf + pos);
    if ((size_t)rel > t->len - pos)
        return ARROWK_ERR_PROTO;
    vpos = pos + (size_t)rel;
    if (t->len - vpos < 4u)
        return ARROWK_ERR_PROTO;
    vlen = arrowk_rd32(t->buf + vpos);
    if ((size_t)vlen > (t->len - vpos - 4u) / elem_size)
        return ARROWK_ERR_PROTO;
    *out_data_pos = vpos + 4u;
    *out_len = vlen;
    if (present)
        *present = 1;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_vec_table_at(const uint8_t* buf, size_t len, size_t data_pos,
    uint32_t idx, arrowk_fb_table_t* out)
{
    size_t elem_pos;
    uint32_t rel;

    if (!buf || !out)
        return ARROWK_ERR_INVAL;
    if ((size_t)idx > (len - data_pos) / 4u)
        return ARROWK_ERR_PROTO;
    elem_pos = data_pos + (size_t)idx * 4u;
    if (len - elem_pos < 4u)
        return ARROWK_ERR_PROTO;
    rel = arrowk_rd32(buf + elem_pos);
    if ((size_t)rel > len - elem_pos)
        return ARROWK_ERR_PROTO;
    return arrowk_fb_table_at(buf, len, elem_pos + (size_t)rel, out);
}

void arrowk_fb_init(arrowk_fb_builder_t* b)
{
    memset(b, 0, sizeof(*b));
    b->min_align = 1u;
}

void arrowk_fb_free(arrowk_fb_builder_t* b)
{
    if (!b)
        return;
    free(b->buf);
    memset(b, 0, sizeof(*b));
}

uint32_t arrowk_fb_offset(const arrowk_fb_builder_t* b)
{
    return (uint32_t)(b->cap - b->head);
}

static arrowk_err_t fb_ensure(arrowk_fb_builder_t* b, size_t need)
{
    size_t used;
    size_t new_cap;
    uint8_t* nb;

    if (b->head >= need)
        return ARROWK_OK;
    used = b->cap - b->head;
    if (need > ARROWK_FB_MAX_SIZE || used > ARROWK_FB_MAX_SIZE - need)
        return ARROWK_ERR_OVERFLOW;
    new_cap = b->cap ? b->cap : 256u;
    while (new_cap < used + need) {
        if (new_cap > ARROWK_FB_MAX_SIZE / 2u) {
            new_cap = ARROWK_FB_MAX_SIZE;
            break;
        }
        new_cap *= 2u;
    }
    if (new_cap < used + need)
        return ARROWK_ERR_OVERFLOW;
    nb = (uint8_t*)malloc(new_cap);
    if (!nb)
        return ARROWK_ERR_NOMEM;
    if (used > 0u)
        memcpy(nb + (new_cap - used), b->buf + b->head, used);
    free(b->buf);
    b->buf = nb;
    b->head = new_cap - used;
    b->cap = new_cap;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_prep(arrowk_fb_builder_t* b, size_t align, size_t extra)
{
    size_t used;
    size_t pad;
    arrowk_err_t err;

    if (align == 0u || (align & (align - 1u)) != 0u)
        return ARROWK_ERR_INVAL;
    if (align > b->min_align)
        b->min_align = align;
    used = b->cap - b->head;
    if (extra > ARROWK_FB_MAX_SIZE || used > ARROWK_FB_MAX_SIZE - extra)
        return ARROWK_ERR_OVERFLOW;
    pad = (align - ((used + extra) & (align - 1u))) & (align - 1u);
    if (pad > ARROWK_FB_MAX_SIZE - extra)
        return ARROWK_ERR_OVERFLOW;
    err = fb_ensure(b, pad + extra);
    if (err != ARROWK_OK)
        return err;
    if (pad > 0u) {
        b->head -= pad;
        memset(b->buf + b->head, 0, pad);
    }
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_push_bytes(arrowk_fb_builder_t* b, const void* src, size_t n)
{
    arrowk_err_t err;

    if (n == 0u)
        return ARROWK_OK;
    err = fb_ensure(b, n);
    if (err != ARROWK_OK)
        return err;
    b->head -= n;
    memcpy(b->buf + b->head, src, n);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_create_string(arrowk_fb_builder_t* b, const char* s, size_t len, uint32_t* out_off)
{
    arrowk_err_t err;
    uint8_t nul = 0u;

    if (len > ARROWK_FB_MAX_SIZE - 8u)
        return ARROWK_ERR_OVERFLOW;
    err = arrowk_fb_prep(b, 4u, 4u + len + 1u);
    if (err != ARROWK_OK)
        return err;
    err = arrowk_fb_push_bytes(b, &nul, 1u);
    if (err != ARROWK_OK)
        return err;
    if (len > 0u) {
        err = arrowk_fb_push_bytes(b, s, len);
        if (err != ARROWK_OK)
            return err;
    }
    b->head -= 4u;
    arrowk_wr32(b->buf + b->head, (uint32_t)len);
    *out_off = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_create_uoffset_vec(arrowk_fb_builder_t* b, const uint32_t* offs,
    uint32_t count, uint32_t* out_off)
{
    arrowk_err_t err;
    uint32_t i;

    if (count > (ARROWK_FB_MAX_SIZE - 4u) / 4u)
        return ARROWK_ERR_OVERFLOW;
    err = arrowk_fb_prep(b, 4u, 4u + (size_t)count * 4u);
    if (err != ARROWK_OK)
        return err;
    for (i = count; i > 0u; i--) {
        uint32_t target = offs[i - 1u];
        uint32_t cur;
        b->head -= 4u;
        cur = arrowk_fb_offset(b);
        if (target > cur)
            return ARROWK_ERR_INVAL;
        arrowk_wr32(b->buf + b->head, cur - target);
    }
    b->head -= 4u;
    arrowk_wr32(b->buf + b->head, count);
    *out_off = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_create_struct_vec(arrowk_fb_builder_t* b, const void* data,
    uint32_t count, size_t elem_size, size_t elem_align, uint32_t* out_off)
{
    arrowk_err_t err;
    size_t payload;

    if (elem_size == 0u || elem_align == 0u)
        return ARROWK_ERR_INVAL;
    if ((size_t)count > (ARROWK_FB_MAX_SIZE - 8u) / elem_size)
        return ARROWK_ERR_OVERFLOW;
    payload = (size_t)count * elem_size;
    err = arrowk_fb_prep(b, elem_align, payload);
    if (err != ARROWK_OK)
        return err;
    if (payload > 0u) {
        b->head -= payload;
        memcpy(b->buf + b->head, data, payload);
    }
    err = fb_ensure(b, 4u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 4u;
    arrowk_wr32(b->buf + b->head, count);
    *out_off = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_start_table(arrowk_fb_builder_t* b, uint32_t nslots)
{
    if (b->in_table || nslots > ARROWK_FB_MAX_SLOTS)
        return ARROWK_ERR_INVAL;
    memset(b->fields, 0, sizeof(b->fields));
    b->nslots = nslots;
    b->table_start = arrowk_fb_offset(b);
    b->min_align = 1u;
    b->in_table = 1;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_add_u8(arrowk_fb_builder_t* b, uint32_t slot, uint8_t v, uint8_t def)
{
    arrowk_err_t err;

    if (!b->in_table || slot >= b->nslots)
        return ARROWK_ERR_INVAL;
    if (v == def)
        return ARROWK_OK;
    err = arrowk_fb_prep(b, 1u, 1u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 1u;
    b->buf[b->head] = v;
    b->fields[slot] = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_add_i8(arrowk_fb_builder_t* b, uint32_t slot, int8_t v, int8_t def)
{
    return arrowk_fb_add_u8(b, slot, (uint8_t)v, (uint8_t)def);
}

arrowk_err_t arrowk_fb_add_i16(arrowk_fb_builder_t* b, uint32_t slot, int16_t v, int16_t def)
{
    arrowk_err_t err;

    if (!b->in_table || slot >= b->nslots)
        return ARROWK_ERR_INVAL;
    if (v == def)
        return ARROWK_OK;
    err = arrowk_fb_prep(b, 2u, 2u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 2u;
    arrowk_wri16(b->buf + b->head, v);
    b->fields[slot] = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_add_i32(arrowk_fb_builder_t* b, uint32_t slot, int32_t v, int32_t def)
{
    arrowk_err_t err;

    if (!b->in_table || slot >= b->nslots)
        return ARROWK_ERR_INVAL;
    if (v == def)
        return ARROWK_OK;
    err = arrowk_fb_prep(b, 4u, 4u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 4u;
    arrowk_wri32(b->buf + b->head, v);
    b->fields[slot] = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_add_i64(arrowk_fb_builder_t* b, uint32_t slot, int64_t v, int64_t def)
{
    arrowk_err_t err;

    if (!b->in_table || slot >= b->nslots)
        return ARROWK_ERR_INVAL;
    if (v == def)
        return ARROWK_OK;
    err = arrowk_fb_prep(b, 8u, 8u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 8u;
    arrowk_wri64(b->buf + b->head, v);
    b->fields[slot] = arrowk_fb_offset(b);
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_add_uoffset(arrowk_fb_builder_t* b, uint32_t slot, uint32_t off)
{
    arrowk_err_t err;
    uint32_t cur;

    if (!b->in_table || slot >= b->nslots)
        return ARROWK_ERR_INVAL;
    if (off == 0u)
        return ARROWK_OK;
    err = arrowk_fb_prep(b, 4u, 4u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 4u;
    cur = arrowk_fb_offset(b);
    if (off > cur)
        return ARROWK_ERR_INVAL;
    arrowk_wr32(b->buf + b->head, cur - off);
    b->fields[slot] = cur;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_end_table(arrowk_fb_builder_t* b, uint32_t* out_off)
{
    arrowk_err_t err;
    size_t align;
    uint32_t table_off;
    uint32_t obj_sz;
    uint32_t used_slots;
    uint32_t vt_sz;
    uint32_t vtable_off;
    uint32_t i;

    if (!b->in_table)
        return ARROWK_ERR_INVAL;
    align = b->min_align < 4u ? 4u : b->min_align;
    err = arrowk_fb_prep(b, align, 4u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 4u;
    arrowk_wr32(b->buf + b->head, 0u);
    table_off = arrowk_fb_offset(b);
    obj_sz = table_off - b->table_start;
    if (obj_sz > 0xffffu)
        return ARROWK_ERR_OVERFLOW;
    used_slots = b->nslots;
    while (used_slots > 0u && b->fields[used_slots - 1u] == 0u)
        used_slots--;
    vt_sz = 4u + used_slots * 2u;
    if (vt_sz > 0xffffu)
        return ARROWK_ERR_OVERFLOW;
    err = arrowk_fb_prep(b, 2u, vt_sz);
    if (err != ARROWK_OK)
        return err;
    for (i = used_slots; i > 0u; i--) {
        uint32_t fpos = b->fields[i - 1u];
        uint16_t foff = fpos ? (uint16_t)(table_off - fpos) : 0u;
        b->head -= 2u;
        arrowk_wr16(b->buf + b->head, foff);
    }
    b->head -= 2u;
    arrowk_wr16(b->buf + b->head, (uint16_t)obj_sz);
    b->head -= 2u;
    arrowk_wr16(b->buf + b->head, (uint16_t)vt_sz);
    vtable_off = arrowk_fb_offset(b);
    arrowk_wri32(b->buf + (b->cap - table_off), (int32_t)(vtable_off - table_off));
    b->in_table = 0;
    *out_off = table_off;
    return ARROWK_OK;
}

arrowk_err_t arrowk_fb_finish(arrowk_fb_builder_t* b, uint32_t root_off)
{
    arrowk_err_t err;
    uint32_t cur;

    if (b->in_table)
        return ARROWK_ERR_INVAL;
    err = arrowk_fb_prep(b, 8u, 4u);
    if (err != ARROWK_OK)
        return err;
    b->head -= 4u;
    cur = arrowk_fb_offset(b);
    if (root_off > cur)
        return ARROWK_ERR_INVAL;
    arrowk_wr32(b->buf + b->head, cur - root_off);
    return ARROWK_OK;
}
