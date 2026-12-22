#include "grpck.h"

#include <stdlib.h>
#include <string.h>

#define GRPCK_HPACK_STATIC_COUNT 61u
#define GRPCK_HPACK_ENTRY_OVERHEAD 32u

typedef struct {
    const char* name;
    uint8_t name_len;
    const char* value;
    uint8_t value_len;
} hpack_static_t;

static const hpack_static_t hpack_static_table[GRPCK_HPACK_STATIC_COUNT] = {
    { ":authority", 10, "", 0 },
    { ":method", 7, "GET", 3 },
    { ":method", 7, "POST", 4 },
    { ":path", 5, "/", 1 },
    { ":path", 5, "/index.html", 11 },
    { ":scheme", 7, "http", 4 },
    { ":scheme", 7, "https", 5 },
    { ":status", 7, "200", 3 },
    { ":status", 7, "204", 3 },
    { ":status", 7, "206", 3 },
    { ":status", 7, "304", 3 },
    { ":status", 7, "400", 3 },
    { ":status", 7, "404", 3 },
    { ":status", 7, "500", 3 },
    { "accept-charset", 14, "", 0 },
    { "accept-encoding", 15, "gzip, deflate", 13 },
    { "accept-language", 15, "", 0 },
    { "accept-ranges", 13, "", 0 },
    { "accept", 6, "", 0 },
    { "access-control-allow-origin", 27, "", 0 },
    { "age", 3, "", 0 },
    { "allow", 5, "", 0 },
    { "authorization", 13, "", 0 },
    { "cache-control", 13, "", 0 },
    { "content-disposition", 19, "", 0 },
    { "content-encoding", 16, "", 0 },
    { "content-language", 16, "", 0 },
    { "content-length", 14, "", 0 },
    { "content-location", 16, "", 0 },
    { "content-range", 13, "", 0 },
    { "content-type", 12, "", 0 },
    { "cookie", 6, "", 0 },
    { "date", 4, "", 0 },
    { "etag", 4, "", 0 },
    { "expect", 6, "", 0 },
    { "expires", 7, "", 0 },
    { "from", 4, "", 0 },
    { "host", 4, "", 0 },
    { "if-match", 8, "", 0 },
    { "if-modified-since", 17, "", 0 },
    { "if-none-match", 13, "", 0 },
    { "if-range", 8, "", 0 },
    { "if-unmodified-since", 19, "", 0 },
    { "last-modified", 13, "", 0 },
    { "link", 4, "", 0 },
    { "location", 8, "", 0 },
    { "max-forwards", 12, "", 0 },
    { "proxy-authenticate", 18, "", 0 },
    { "proxy-authorization", 19, "", 0 },
    { "range", 5, "", 0 },
    { "referer", 7, "", 0 },
    { "refresh", 7, "", 0 },
    { "retry-after", 11, "", 0 },
    { "server", 6, "", 0 },
    { "set-cookie", 10, "", 0 },
    { "strict-transport-security", 25, "", 0 },
    { "transfer-encoding", 17, "", 0 },
    { "user-agent", 10, "", 0 },
    { "vary", 4, "", 0 },
    { "via", 3, "", 0 },
    { "www-authenticate", 16, "", 0 }
};

static const uint32_t huff_codes[256] = {
    0x1ff8u, 0x7fffd8u, 0xfffffe2u, 0xfffffe3u, 0xfffffe4u, 0xfffffe5u, 0xfffffe6u, 0xfffffe7u,
    0xfffffe8u, 0xffffeau, 0x3ffffffcu, 0xfffffe9u, 0xfffffeau, 0x3ffffffdu, 0xfffffebu, 0xfffffecu,
    0xfffffedu, 0xfffffeeu, 0xfffffefu, 0xffffff0u, 0xffffff1u, 0xffffff2u, 0x3ffffffeu, 0xffffff3u,
    0xffffff4u, 0xffffff5u, 0xffffff6u, 0xffffff7u, 0xffffff8u, 0xffffff9u, 0xffffffau, 0xffffffbu,
    0x14u, 0x3f8u, 0x3f9u, 0xffau, 0x1ff9u, 0x15u, 0xf8u, 0x7fau,
    0x3fau, 0x3fbu, 0xf9u, 0x7fbu, 0xfau, 0x16u, 0x17u, 0x18u,
    0x0u, 0x1u, 0x2u, 0x19u, 0x1au, 0x1bu, 0x1cu, 0x1du,
    0x1eu, 0x1fu, 0x5cu, 0xfbu, 0x7ffcu, 0x20u, 0xffbu, 0x3fcu,
    0x1ffau, 0x21u, 0x5du, 0x5eu, 0x5fu, 0x60u, 0x61u, 0x62u,
    0x63u, 0x64u, 0x65u, 0x66u, 0x67u, 0x68u, 0x69u, 0x6au,
    0x6bu, 0x6cu, 0x6du, 0x6eu, 0x6fu, 0x70u, 0x71u, 0x72u,
    0xfcu, 0x73u, 0xfdu, 0x1ffbu, 0x7fff0u, 0x1ffcu, 0x3ffcu, 0x22u,
    0x7ffdu, 0x3u, 0x23u, 0x4u, 0x24u, 0x5u, 0x25u, 0x26u,
    0x27u, 0x6u, 0x74u, 0x75u, 0x28u, 0x29u, 0x2au, 0x7u,
    0x2bu, 0x76u, 0x2cu, 0x8u, 0x9u, 0x2du, 0x77u, 0x78u,
    0x79u, 0x7au, 0x7bu, 0x7ffeu, 0x7fcu, 0x3ffdu, 0x1ffdu, 0xffffffcu,
    0xfffe6u, 0x3fffd2u, 0xfffe7u, 0xfffe8u, 0x3fffd3u, 0x3fffd4u, 0x3fffd5u, 0x7fffd9u,
    0x3fffd6u, 0x7fffdau, 0x7fffdbu, 0x7fffdcu, 0x7fffddu, 0x7fffdeu, 0xffffebu, 0x7fffdfu,
    0xffffecu, 0xffffedu, 0x3fffd7u, 0x7fffe0u, 0xffffeeu, 0x7fffe1u, 0x7fffe2u, 0x7fffe3u,
    0x7fffe4u, 0x1fffdcu, 0x3fffd8u, 0x7fffe5u, 0x3fffd9u, 0x7fffe6u, 0x7fffe7u, 0xffffefu,
    0x3fffdau, 0x1fffddu, 0xfffe9u, 0x3fffdbu, 0x3fffdcu, 0x7fffe8u, 0x7fffe9u, 0x1fffdeu,
    0x7fffeau, 0x3fffddu, 0x3fffdeu, 0xfffff0u, 0x1fffdfu, 0x3fffdfu, 0x7fffebu, 0x7fffecu,
    0x1fffe0u, 0x1fffe1u, 0x3fffe0u, 0x1fffe2u, 0x7fffedu, 0x3fffe1u, 0x7fffeeu, 0x7fffefu,
    0xfffeau, 0x3fffe2u, 0x3fffe3u, 0x3fffe4u, 0x7ffff0u, 0x3fffe5u, 0x3fffe6u, 0x7ffff1u,
    0x3ffffe0u, 0x3ffffe1u, 0xfffebu, 0x7fff1u, 0x3fffe7u, 0x7ffff2u, 0x3fffe8u, 0x1ffffecu,
    0x3ffffe2u, 0x3ffffe3u, 0x3ffffe4u, 0x7ffffdeu, 0x7ffffdfu, 0x3ffffe5u, 0xfffff1u, 0x1ffffedu,
    0x7fff2u, 0x1fffe3u, 0x3ffffe6u, 0x7ffffe0u, 0x7ffffe1u, 0x3ffffe7u, 0x7ffffe2u, 0xfffff2u,
    0x1fffe4u, 0x1fffe5u, 0x3ffffe8u, 0x3ffffe9u, 0xffffffdu, 0x7ffffe3u, 0x7ffffe4u, 0x7ffffe5u,
    0xfffecu, 0xfffff3u, 0xfffedu, 0x1fffe6u, 0x3fffe9u, 0x1fffe7u, 0x1fffe8u, 0x7ffff3u,
    0x3fffeau, 0x3fffebu, 0x1ffffeeu, 0x1ffffefu, 0xfffff4u, 0xfffff5u, 0x3ffffeau, 0x7ffff4u,
    0x3ffffebu, 0x7ffffe6u, 0x3ffffecu, 0x3ffffedu, 0x7ffffe7u, 0x7ffffe8u, 0x7ffffe9u, 0x7ffffeau,
    0x7ffffebu, 0xffffffeu, 0x7ffffecu, 0x7ffffedu, 0x7ffffeeu, 0x7ffffefu, 0x7fffff0u, 0x3ffffeeu
};

static const uint8_t huff_lens[256] = {
    13, 23, 28, 28, 28, 28, 28, 28, 28, 24, 30, 28, 28, 30, 28, 28,
    28, 28, 28, 28, 28, 28, 30, 28, 28, 28, 28, 28, 28, 28, 28, 28,
    6, 10, 10, 12, 13, 6, 8, 11, 10, 10, 8, 11, 8, 6, 6, 6,
    5, 5, 5, 6, 6, 6, 6, 6, 6, 6, 7, 8, 15, 6, 12, 10,
    13, 6, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7, 7,
    7, 7, 7, 7, 7, 7, 7, 7, 8, 7, 8, 13, 19, 13, 14, 6,
    15, 5, 6, 5, 6, 5, 6, 6, 6, 5, 7, 7, 6, 6, 6, 5,
    6, 7, 6, 5, 5, 6, 7, 7, 7, 7, 7, 15, 11, 14, 13, 28,
    20, 22, 20, 20, 22, 22, 22, 23, 22, 23, 23, 23, 23, 23, 24, 23,
    24, 24, 22, 23, 24, 23, 23, 23, 23, 21, 22, 23, 22, 23, 23, 24,
    22, 21, 20, 22, 22, 23, 23, 21, 23, 22, 22, 24, 21, 22, 23, 23,
    21, 21, 22, 21, 23, 22, 23, 23, 20, 22, 22, 22, 23, 22, 22, 23,
    26, 26, 20, 19, 22, 23, 22, 25, 26, 26, 26, 27, 27, 26, 24, 25,
    19, 21, 26, 27, 27, 26, 27, 24, 21, 21, 26, 26, 28, 27, 27, 27,
    20, 24, 20, 21, 22, 21, 21, 23, 22, 22, 25, 25, 24, 24, 26, 23,
    26, 27, 26, 26, 27, 27, 27, 27, 27, 28, 27, 27, 27, 27, 27, 26
};

static const uint32_t huff_first_code[31] = {
    0x0u, 0x0u, 0x0u, 0x0u, 0x0u, 0x0u, 0x14u, 0x5cu,
    0xf8u, 0x1fcu, 0x3f8u, 0x7fau, 0xffau, 0x1ff8u, 0x3ffcu, 0x7ffcu,
    0xfffeu, 0x1fffcu, 0x3fff8u, 0x7fff0u, 0xfffe6u, 0x1fffdcu, 0x3fffd2u, 0x7fffd8u,
    0xffffeau, 0x1ffffecu, 0x3ffffe0u, 0x7ffffdeu, 0xfffffe2u, 0x1ffffffeu, 0x3ffffffcu
};

static const uint8_t huff_count[31] = {
    0u, 0u, 0u, 0u, 0u, 10u, 26u, 32u,
    6u, 0u, 5u, 3u, 2u, 6u, 2u, 3u,
    0u, 0u, 0u, 3u, 8u, 13u, 26u, 29u,
    12u, 4u, 15u, 19u, 29u, 0u, 4u
};

static const uint16_t huff_offset[31] = {
    0u, 0u, 0u, 0u, 0u, 0u, 10u, 36u,
    68u, 74u, 74u, 79u, 82u, 84u, 90u, 92u,
    95u, 95u, 95u, 95u, 98u, 106u, 119u, 145u,
    174u, 186u, 190u, 205u, 224u, 253u, 253u
};

static const uint16_t huff_syms[257] = {
    48u, 49u, 50u, 97u, 99u, 101u, 105u, 111u, 115u, 116u, 32u, 37u, 45u, 46u, 47u, 51u,
    52u, 53u, 54u, 55u, 56u, 57u, 61u, 65u, 95u, 98u, 100u, 102u, 103u, 104u, 108u, 109u,
    110u, 112u, 114u, 117u, 58u, 66u, 67u, 68u, 69u, 70u, 71u, 72u, 73u, 74u, 75u, 76u,
    77u, 78u, 79u, 80u, 81u, 82u, 83u, 84u, 85u, 86u, 87u, 89u, 106u, 107u, 113u, 118u,
    119u, 120u, 121u, 122u, 38u, 42u, 44u, 59u, 88u, 90u, 33u, 34u, 40u, 41u, 63u, 39u,
    43u, 124u, 35u, 62u, 0u, 36u, 64u, 91u, 93u, 126u, 94u, 125u, 60u, 96u, 123u, 92u,
    195u, 208u, 128u, 130u, 131u, 162u, 184u, 194u, 224u, 226u, 153u, 161u, 167u, 172u, 176u, 177u,
    179u, 209u, 216u, 217u, 227u, 229u, 230u, 129u, 132u, 133u, 134u, 136u, 146u, 154u, 156u, 160u,
    163u, 164u, 169u, 170u, 173u, 178u, 181u, 185u, 186u, 187u, 189u, 190u, 196u, 198u, 228u, 232u,
    233u, 1u, 135u, 137u, 138u, 139u, 140u, 141u, 143u, 147u, 149u, 150u, 151u, 152u, 155u, 157u,
    158u, 165u, 166u, 168u, 174u, 175u, 180u, 182u, 183u, 188u, 191u, 197u, 231u, 239u, 9u, 142u,
    144u, 145u, 148u, 159u, 171u, 206u, 215u, 225u, 236u, 237u, 199u, 207u, 234u, 235u, 192u, 193u,
    200u, 201u, 202u, 205u, 210u, 213u, 218u, 219u, 238u, 240u, 242u, 243u, 255u, 203u, 204u, 211u,
    212u, 214u, 221u, 222u, 223u, 241u, 244u, 245u, 246u, 247u, 248u, 250u, 251u, 252u, 253u, 254u,
    2u, 3u, 4u, 5u, 6u, 7u, 8u, 11u, 12u, 14u, 15u, 16u, 17u, 18u, 19u, 20u,
    21u, 23u, 24u, 25u, 26u, 27u, 28u, 29u, 30u, 31u, 127u, 220u, 249u, 10u, 13u, 22u,
    256u
};

static char* hpack_dup_bytes(const char* s, size_t len)
{
    char* p = (char*)malloc(len + 1u);
    if (!p)
        return NULL;
    if (len > 0u)
        memcpy(p, s, len);
    p[len] = '\0';
    return p;
}

static size_t hpack_entry_size(size_t name_len, size_t value_len)
{
    if (name_len > SIZE_MAX - GRPCK_HPACK_ENTRY_OVERHEAD)
        return SIZE_MAX;
    if (value_len > SIZE_MAX - GRPCK_HPACK_ENTRY_OVERHEAD - name_len)
        return SIZE_MAX;
    return name_len + value_len + GRPCK_HPACK_ENTRY_OVERHEAD;
}

void grpck_hlist_init(grpck_hlist_t* l)
{
    if (!l)
        return;
    l->items = NULL;
    l->len = 0;
    l->cap = 0;
    l->total_bytes = 0;
}

void grpck_hlist_free(grpck_hlist_t* l)
{
    size_t i;
    if (!l)
        return;
    for (i = 0; i < l->len; i++) {
        free(l->items[i].name);
        free(l->items[i].value);
    }
    free(l->items);
    l->items = NULL;
    l->len = 0;
    l->cap = 0;
    l->total_bytes = 0;
}

grpck_err_t grpck_hlist_add(grpck_hlist_t* l, const char* name, size_t name_len,
    const char* value, size_t value_len)
{
    char* ncopy;
    char* vcopy;
    size_t esz;

    if (!l || (name_len > 0 && !name) || (value_len > 0 && !value))
        return GRPCK_ERR_INVAL;
    esz = hpack_entry_size(name_len, value_len);
    if (esz == SIZE_MAX || esz > SIZE_MAX - l->total_bytes)
        return GRPCK_ERR_OVERFLOW;

    if (l->len == l->cap) {
        size_t ncap = l->cap ? l->cap * 2u : 8u;
        grpck_header_t* nitems;
        if (ncap < l->cap || ncap > SIZE_MAX / sizeof(grpck_header_t))
            return GRPCK_ERR_OVERFLOW;
        nitems = (grpck_header_t*)realloc(l->items, ncap * sizeof(grpck_header_t));
        if (!nitems)
            return GRPCK_ERR_NOMEM;
        l->items = nitems;
        l->cap = ncap;
    }

    ncopy = hpack_dup_bytes(name, name_len);
    if (!ncopy)
        return GRPCK_ERR_NOMEM;
    vcopy = hpack_dup_bytes(value, value_len);
    if (!vcopy) {
        free(ncopy);
        return GRPCK_ERR_NOMEM;
    }

    l->items[l->len].name = ncopy;
    l->items[l->len].name_len = name_len;
    l->items[l->len].value = vcopy;
    l->items[l->len].value_len = value_len;
    l->len++;
    l->total_bytes += esz;
    return GRPCK_OK;
}

void grpck_hpack_init(grpck_hpack_t* h, size_t max_table_size)
{
    if (!h)
        return;
    h->entries = NULL;
    h->cap = 0;
    h->head = 0;
    h->count = 0;
    h->size = 0;
    h->max_size = max_table_size;
    h->settings_max_size = max_table_size;
}

void grpck_hpack_free(grpck_hpack_t* h)
{
    size_t i;
    if (!h)
        return;
    for (i = 0; i < h->count; i++) {
        size_t slot = (h->head + i) % h->cap;
        free(h->entries[slot].name);
        free(h->entries[slot].value);
    }
    free(h->entries);
    h->entries = NULL;
    h->cap = 0;
    h->head = 0;
    h->count = 0;
    h->size = 0;
    h->max_size = 0;
    h->settings_max_size = 0;
}

static void hpack_dyn_evict_to(grpck_hpack_t* h, size_t target_size)
{
    while (h->count > 0 && h->size > target_size) {
        grpck_header_t* e = &h->entries[h->head];
        size_t esz = hpack_entry_size(e->name_len, e->value_len);
        free(e->name);
        free(e->value);
        e->name = NULL;
        e->value = NULL;
        e->name_len = 0;
        e->value_len = 0;
        h->head = (h->head + 1u) % h->cap;
        h->count--;
        h->size = (h->size >= esz) ? (h->size - esz) : 0u;
    }
}

void grpck_hpack_set_max_size(grpck_hpack_t* h, size_t sz)
{
    if (!h)
        return;
    h->settings_max_size = sz;
    if (h->max_size > sz)
        h->max_size = sz;
    hpack_dyn_evict_to(h, h->max_size);
}

static grpck_err_t hpack_dyn_insert(grpck_hpack_t* h, const char* name,
    size_t name_len, const char* value, size_t value_len)
{
    size_t esz = hpack_entry_size(name_len, value_len);
    char* ncopy;
    char* vcopy;
    size_t tail;

    if (esz > h->max_size) {
        hpack_dyn_evict_to(h, 0u);
        return GRPCK_OK;
    }

    hpack_dyn_evict_to(h, h->max_size - esz);

    if (h->count == h->cap) {
        size_t ncap = h->cap ? h->cap * 2u : 16u;
        grpck_header_t* nentries;
        size_t i;
        if (ncap < h->cap || ncap > SIZE_MAX / sizeof(grpck_header_t))
            return GRPCK_ERR_OVERFLOW;
        nentries = (grpck_header_t*)malloc(ncap * sizeof(grpck_header_t));
        if (!nentries)
            return GRPCK_ERR_NOMEM;
        for (i = 0; i < h->count; i++)
            nentries[i] = h->entries[(h->head + i) % h->cap];
        free(h->entries);
        h->entries = nentries;
        h->head = 0;
        h->cap = ncap;
    }

    ncopy = hpack_dup_bytes(name, name_len);
    if (!ncopy)
        return GRPCK_ERR_NOMEM;
    vcopy = hpack_dup_bytes(value, value_len);
    if (!vcopy) {
        free(ncopy);
        return GRPCK_ERR_NOMEM;
    }

    tail = (h->head + h->count) % h->cap;
    h->entries[tail].name = ncopy;
    h->entries[tail].name_len = name_len;
    h->entries[tail].value = vcopy;
    h->entries[tail].value_len = value_len;
    h->count++;
    h->size += esz;
    return GRPCK_OK;
}

static const grpck_header_t* hpack_dyn_get(const grpck_hpack_t* h, size_t dyn_idx)
{
    size_t slot;
    if (!h || dyn_idx >= h->count)
        return NULL;
    slot = (h->head + (h->count - 1u - dyn_idx)) % h->cap;
    return &h->entries[slot];
}

grpck_err_t grpck_hpack_int_encode(grpck_buf_t* out, uint8_t prefix_mask,
    uint8_t prefix_bits, uint64_t val)
{
    uint8_t max_prefix;
    uint8_t high_mask;
    grpck_err_t err;

    if (!out || prefix_bits < 1u || prefix_bits > 8u)
        return GRPCK_ERR_INVAL;
    max_prefix = (uint8_t)((1u << prefix_bits) - 1u);
    high_mask = (uint8_t)(prefix_mask & (uint8_t)(~max_prefix));

    if (val < max_prefix)
        return grpck_buf_put_u8(out, (uint8_t)(high_mask | (uint8_t)val));

    err = grpck_buf_put_u8(out, (uint8_t)(high_mask | max_prefix));
    if (err != GRPCK_OK)
        return err;
    val -= max_prefix;
    while (val >= 128u) {
        err = grpck_buf_put_u8(out, (uint8_t)((val & 0x7fu) | 0x80u));
        if (err != GRPCK_OK)
            return err;
        val >>= 7u;
    }
    return grpck_buf_put_u8(out, (uint8_t)val);
}

grpck_err_t grpck_hpack_int_decode(const uint8_t* p, size_t len,
    uint8_t prefix_bits, uint64_t* out_val, size_t* consumed)
{
    uint8_t max_prefix;
    uint64_t val;
    size_t pos;
    unsigned shift;

    if (!p || !out_val || !consumed || prefix_bits < 1u || prefix_bits > 8u)
        return GRPCK_ERR_INVAL;
    if (len == 0u)
        return GRPCK_ERR_HPACK;

    max_prefix = (uint8_t)((1u << prefix_bits) - 1u);
    val = (uint64_t)(p[0] & max_prefix);
    pos = 1u;

    if (val < max_prefix) {
        *out_val = val;
        *consumed = pos;
        return GRPCK_OK;
    }

    shift = 0u;
    while (pos < len) {
        uint8_t b = p[pos++];
        uint64_t chunk = (uint64_t)(b & 0x7fu);
        uint64_t add;
        if (shift >= 64u || (shift == 63u && chunk > 1u))
            return GRPCK_ERR_OVERFLOW;
        add = chunk << shift;
        if (add > UINT64_MAX - val)
            return GRPCK_ERR_OVERFLOW;
        val += add;
        if ((b & 0x80u) == 0u) {
            *out_val = val;
            *consumed = pos;
            return GRPCK_OK;
        }
        shift += 7u;
    }
    return GRPCK_ERR_HPACK;
}

static grpck_err_t hpack_huffman_decode_lim(const uint8_t* in, size_t in_len,
    int has_limit, size_t max_out, grpck_buf_t* out)
{
    uint32_t acc = 0u;
    unsigned blen = 0u;
    size_t i;
    size_t start_len;
    grpck_err_t err;

    if (!out || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;

    start_len = out->len;
    if (in_len > 0u) {
        if (in_len > SIZE_MAX / 2u)
            return GRPCK_ERR_NOMEM;
        size_t est = in_len * 2u;
        if (has_limit && est > max_out)
            est = max_out;
        if (est > 0u) {
            err = grpck_buf_reserve(out, est);
            if (err != GRPCK_OK)
                return err;
        }
    }

    for (i = 0; i < in_len; i++) {
        uint8_t byte = in[i];
        int bit_idx;
        for (bit_idx = 7; bit_idx >= 0; bit_idx--) {
            acc = (acc << 1u) | (uint32_t)((byte >> bit_idx) & 1u);
            blen++;
            if (blen >= 5u) {
                uint8_t cnt = huff_count[blen];
                if (cnt > 0u) {
                    uint32_t fc = huff_first_code[blen];
                    if (acc >= fc && acc - fc < (uint32_t)cnt) {
                        uint16_t sym = huff_syms[huff_offset[blen] + (acc - fc)];
                        if (sym == 256u)
                            return GRPCK_ERR_HPACK;
                        if (has_limit && (out->len - start_len) >= max_out)
                            return GRPCK_ERR_LIMIT;
                        out->p[out->len++] = (uint8_t)sym;
                        acc = 0u;
                        blen = 0u;
                        continue;
                    }
                }
                if (blen >= 30u)
                    return GRPCK_ERR_HPACK;
            }
        }
    }

    if (blen > 7u)
        return GRPCK_ERR_HPACK;
    if (blen > 0u && acc != ((1u << blen) - 1u))
        return GRPCK_ERR_HPACK;
    return GRPCK_OK;
}

grpck_err_t grpck_hpack_huffman_decode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out)
{
    return hpack_huffman_decode_lim(in, in_len, 0, 0u, out);
}

grpck_err_t grpck_hpack_huffman_encode(const uint8_t* in, size_t in_len,
    grpck_buf_t* out)
{
    uint64_t acc = 0u;
    unsigned blen = 0u;
    size_t i;
    grpck_err_t err;

    if (!out || (in_len > 0u && !in))
        return GRPCK_ERR_INVAL;

    for (i = 0; i < in_len; i++) {
        uint8_t sym = in[i];
        uint32_t code = huff_codes[sym];
        unsigned clen = huff_lens[sym];
        acc = (acc << clen) | (uint64_t)code;
        blen += clen;
        while (blen >= 8u) {
            blen -= 8u;
            err = grpck_buf_put_u8(out, (uint8_t)((acc >> blen) & 0xffu));
            if (err != GRPCK_OK)
                return err;
        }
    }

    if (blen > 0u) {
        uint8_t pad = (uint8_t)((1u << (8u - blen)) - 1u);
        uint8_t last = (uint8_t)(((acc << (8u - blen)) & 0xffu) | pad);
        err = grpck_buf_put_u8(out, last);
        if (err != GRPCK_OK)
            return err;
    }
    return GRPCK_OK;
}

static grpck_err_t hpack_encode_str(grpck_buf_t* out, const char* s, size_t len)
{
    grpck_err_t err = grpck_hpack_int_encode(out, 0x00u, 7u, (uint64_t)len);
    if (err != GRPCK_OK)
        return err;
    return grpck_buf_put_bytes(out, s, len);
}

static size_t hpack_find_match(const grpck_hpack_t* h, const char* name,
    size_t name_len, const char* value, size_t value_len, int* exact_out)
{
    size_t name_idx = 0u;
    size_t i;

    *exact_out = 0;
    for (i = 0; i < GRPCK_HPACK_STATIC_COUNT; i++) {
        const hpack_static_t* e = &hpack_static_table[i];
        if (e->name_len == name_len && memcmp(e->name, name, name_len) == 0) {
            if (e->value_len == value_len
                && (value_len == 0u || memcmp(e->value, value, value_len) == 0)) {
                *exact_out = 1;
                return i + 1u;
            }
            if (name_idx == 0u)
                name_idx = i + 1u;
        }
    }

    if (h && h->count > 0u) {
        for (i = 0; i < h->count; i++) {
            const grpck_header_t* e = hpack_dyn_get(h, i);
            if (e->name_len == name_len && memcmp(e->name, name, name_len) == 0) {
                if (e->value_len == value_len
                    && (value_len == 0u || memcmp(e->value, value, value_len) == 0)) {
                    *exact_out = 1;
                    return GRPCK_HPACK_STATIC_COUNT + 1u + i;
                }
                if (name_idx == 0u)
                    name_idx = GRPCK_HPACK_STATIC_COUNT + 1u + i;
            }
        }
    }
    return name_idx;
}

grpck_err_t grpck_hpack_encode(grpck_hpack_t* h, const grpck_header_t* hdrs,
    size_t nhdrs, grpck_buf_t* out)
{
    size_t i;
    grpck_err_t err;

    if (!out || (nhdrs > 0u && !hdrs))
        return GRPCK_ERR_INVAL;

    for (i = 0; i < nhdrs; i++) {
        const grpck_header_t* hdr = &hdrs[i];
        int exact = 0;
        size_t idx;

        if ((hdr->name_len > 0u && !hdr->name) || (hdr->value_len > 0u && !hdr->value))
            return GRPCK_ERR_INVAL;

        idx = hpack_find_match(h, hdr->name, hdr->name_len,
            hdr->value, hdr->value_len, &exact);
        if (exact) {
            err = grpck_hpack_int_encode(out, 0x80u, 7u, (uint64_t)idx);
            if (err != GRPCK_OK)
                return err;
        } else if (idx > 0u) {
            err = grpck_hpack_int_encode(out, 0x00u, 4u, (uint64_t)idx);
            if (err != GRPCK_OK)
                return err;
            err = hpack_encode_str(out, hdr->value, hdr->value_len);
            if (err != GRPCK_OK)
                return err;
        } else {
            err = grpck_buf_put_u8(out, 0x00u);
            if (err != GRPCK_OK)
                return err;
            err = hpack_encode_str(out, hdr->name, hdr->name_len);
            if (err != GRPCK_OK)
                return err;
            err = hpack_encode_str(out, hdr->value, hdr->value_len);
            if (err != GRPCK_OK)
                return err;
        }
    }
    return GRPCK_OK;
}

static grpck_err_t hpack_lookup(const grpck_hpack_t* h, uint64_t idx,
    const char** name, size_t* name_len, const char** value, size_t* value_len)
{
    if (idx == 0u)
        return GRPCK_ERR_HPACK;
    if (idx <= GRPCK_HPACK_STATIC_COUNT) {
        const hpack_static_t* e = &hpack_static_table[idx - 1u];
        *name = e->name;
        *name_len = e->name_len;
        *value = e->value;
        *value_len = e->value_len;
        return GRPCK_OK;
    }
    if (idx - GRPCK_HPACK_STATIC_COUNT - 1u >= h->count)
        return GRPCK_ERR_HPACK;
    {
        const grpck_header_t* e = hpack_dyn_get(h, (size_t)(idx - GRPCK_HPACK_STATIC_COUNT - 1u));
        if (!e)
            return GRPCK_ERR_HPACK;
        *name = e->name;
        *name_len = e->name_len;
        *value = e->value;
        *value_len = e->value_len;
    }
    return GRPCK_OK;
}

static grpck_err_t hpack_decode_str(const uint8_t* block, size_t len,
    size_t* pos, int has_limit, size_t max_out, grpck_buf_t* scratch,
    const char** out_p, size_t* out_len)
{
    uint8_t huff;
    uint64_t slen = 0u;
    size_t consumed = 0u;
    grpck_err_t err;

    if (*pos >= len)
        return GRPCK_ERR_HPACK;

    huff = (uint8_t)((block[*pos] & 0x80u) != 0u);
    err = grpck_hpack_int_decode(block + *pos, len - *pos, 7u, &slen, &consumed);
    if (err != GRPCK_OK)
        return (err == GRPCK_ERR_OVERFLOW) ? GRPCK_ERR_HPACK : err;
    *pos += consumed;

    if (slen > (uint64_t)(len - *pos))
        return GRPCK_ERR_HPACK;

    if (!huff) {
        if (has_limit && slen > (uint64_t)max_out)
            return GRPCK_ERR_LIMIT;
        *out_p = (const char*)(block + *pos);
        *out_len = (size_t)slen;
        *pos += (size_t)slen;
        return GRPCK_OK;
    }

    grpck_buf_reset(scratch);
    err = hpack_huffman_decode_lim(block + *pos, (size_t)slen, has_limit, max_out, scratch);
    if (err != GRPCK_OK)
        return err;
    *pos += (size_t)slen;
    *out_p = (const char*)(scratch->p ? (const void*)scratch->p : (const void*)"");
    *out_len = scratch->len;
    return GRPCK_OK;
}

static grpck_err_t hpack_check_list_limit(const grpck_hlist_t* out,
    size_t max_list_bytes, size_t name_len, size_t value_len)
{
    size_t esz;
    if (max_list_bytes == 0u)
        return GRPCK_OK;
    esz = hpack_entry_size(name_len, value_len);
    if (esz == SIZE_MAX || esz > max_list_bytes
        || out->total_bytes > max_list_bytes - esz)
        return GRPCK_ERR_LIMIT;
    return GRPCK_OK;
}

grpck_err_t grpck_hpack_decode(grpck_hpack_t* h, const uint8_t* block,
    size_t len, size_t max_list_bytes, grpck_hlist_t* out)
{
    size_t pos = 0u;
    int allow_size_update = 1;
    grpck_buf_t name_buf;
    grpck_buf_t val_buf;
    grpck_err_t err = GRPCK_OK;

    if (!h || !out || (len > 0u && !block))
        return GRPCK_ERR_INVAL;

    grpck_buf_init(&name_buf);
    grpck_buf_init(&val_buf);

    while (pos < len) {
        uint8_t b = block[pos];
        size_t consumed = 0u;
        uint64_t idx = 0u;

        if ((b & 0x80u) != 0u) {
            const char* name = NULL;
            const char* val = NULL;
            size_t nlen = 0u;
            size_t vlen = 0u;

            allow_size_update = 0;
            err = grpck_hpack_int_decode(block + pos, len - pos, 7u, &idx, &consumed);
            if (err != GRPCK_OK) {
                err = (err == GRPCK_ERR_OVERFLOW) ? GRPCK_ERR_HPACK : err;
                break;
            }
            pos += consumed;

            err = hpack_lookup(h, idx, &name, &nlen, &val, &vlen);
            if (err != GRPCK_OK)
                break;
            err = hpack_check_list_limit(out, max_list_bytes, nlen, vlen);
            if (err != GRPCK_OK)
                break;
            err = grpck_hlist_add(out, name, nlen, val, vlen);
            if (err != GRPCK_OK)
                break;
        } else if ((b & 0x40u) != 0u || (b & 0xe0u) == 0x00u) {
            int incremental = (b & 0x40u) != 0u;
            uint8_t pbits = incremental ? 6u : 4u;
            const char* name = NULL;
            const char* val = NULL;
            size_t nlen = 0u;
            size_t vlen = 0u;
            size_t rem_cap = 0u;

            allow_size_update = 0;
            err = grpck_hpack_int_decode(block + pos, len - pos, pbits, &idx, &consumed);
            if (err != GRPCK_OK) {
                err = (err == GRPCK_ERR_OVERFLOW) ? GRPCK_ERR_HPACK : err;
                break;
            }
            pos += consumed;

            if (max_list_bytes > 0u) {
                if (max_list_bytes < GRPCK_HPACK_ENTRY_OVERHEAD
                    || out->total_bytes > max_list_bytes - GRPCK_HPACK_ENTRY_OVERHEAD) {
                    err = GRPCK_ERR_LIMIT;
                    break;
                }
                rem_cap = max_list_bytes - out->total_bytes - GRPCK_HPACK_ENTRY_OVERHEAD;
            }

            if (idx > 0u) {
                const char* dummy_v = NULL;
                size_t dummy_vl = 0u;
                err = hpack_lookup(h, idx, &name, &nlen, &dummy_v, &dummy_vl);
                if (err != GRPCK_OK)
                    break;
                if (max_list_bytes > 0u && nlen > rem_cap) {
                    err = GRPCK_ERR_LIMIT;
                    break;
                }
            } else {
                err = hpack_decode_str(block, len, &pos,
                    max_list_bytes > 0u, rem_cap,
                    &name_buf, &name, &nlen);
                if (err != GRPCK_OK)
                    break;
            }

            err = hpack_decode_str(block, len, &pos,
                max_list_bytes > 0u, max_list_bytes > 0u ? (rem_cap - nlen) : 0u,
                &val_buf, &val, &vlen);
            if (err != GRPCK_OK)
                break;

            err = hpack_check_list_limit(out, max_list_bytes, nlen, vlen);
            if (err != GRPCK_OK)
                break;
            err = grpck_hlist_add(out, name, nlen, val, vlen);
            if (err != GRPCK_OK)
                break;

            if (incremental) {
                const grpck_header_t* added = &out->items[out->len - 1u];
                err = hpack_dyn_insert(h, added->name, added->name_len,
                    added->value, added->value_len);
                if (err != GRPCK_OK)
                    break;
            }
        } else {
            uint64_t new_sz = 0u;
            if (!allow_size_update) {
                err = GRPCK_ERR_HPACK;
                break;
            }
            err = grpck_hpack_int_decode(block + pos, len - pos, 5u, &new_sz, &consumed);
            if (err != GRPCK_OK) {
                err = (err == GRPCK_ERR_OVERFLOW) ? GRPCK_ERR_HPACK : err;
                break;
            }
            pos += consumed;
            if (new_sz > (uint64_t)h->settings_max_size) {
                err = GRPCK_ERR_HPACK;
                break;
            }
            h->max_size = (size_t)new_sz;
            hpack_dyn_evict_to(h, h->max_size);
        }
    }

    grpck_buf_free(&name_buf);
    grpck_buf_free(&val_buf);
    return err;
}
