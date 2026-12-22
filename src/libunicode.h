#ifndef LIBUNICODE_H
#define LIBUNICODE_H

#include <stdint.h>

#define LIBUNICODE_UNICODE_VERSION_MAJOR 17
#define LIBUNICODE_UNICODE_VERSION_MINOR 0
#define LIBUNICODE_UNICODE_VERSION_PATCH 0

#define CONFIG_ALL_UNICODE

#define LRE_CC_RES_LEN_MAX 3

typedef struct {
    int len;
    int size;
    uint32_t* points;
    void* mem_opaque;
    void* (*realloc_func)(void* opaque, void* ptr, size_t size);
} CharRange;

typedef enum {
    CR_OP_UNION,
    CR_OP_INTER,
    CR_OP_XOR,
    CR_OP_SUB,
} CharRangeOpEnum;

void cr_init(CharRange* cr, void* mem_opaque, void* (*realloc_func)(void* opaque, void* ptr, size_t size));
void cr_free(CharRange* cr);
int cr_realloc(CharRange* cr, int size);
int cr_copy(CharRange* cr, const CharRange* cr1);

static inline int cr_add_point(CharRange* cr, uint32_t v)
{
    if (cr->len >= cr->size) {
        if (cr_realloc(cr, cr->len + 1))
            return -1;
    }
    cr->points[cr->len++] = v;
    return 0;
}

static inline int cr_add_interval(CharRange* cr, uint32_t c1, uint32_t c2)
{
    if ((cr->len + 2) > cr->size) {
        if (cr_realloc(cr, cr->len + 2))
            return -1;
    }
    cr->points[cr->len++] = c1;
    cr->points[cr->len++] = c2;
    return 0;
}

int cr_op(CharRange* cr, const uint32_t* a_pt, int a_len,
    const uint32_t* b_pt, int b_len, int op);
int cr_op1(CharRange* cr, const uint32_t* b_pt, int b_len, int op);

static inline int cr_union_interval(CharRange* cr, uint32_t c1, uint32_t c2)
{
    uint32_t b_pt[2];
    b_pt[0] = c1;
    b_pt[1] = c2 + 1;
    return cr_op1(cr, b_pt, 2, CR_OP_UNION);
}

int cr_invert(CharRange* cr);

int cr_regexp_canonicalize(CharRange* cr, int is_unicode);

typedef enum {
    UNICODE_NFC,
    UNICODE_NFD,
    UNICODE_NFKC,
    UNICODE_NFKD,
} UnicodeNormalizationEnum;

int unicode_normalize(uint32_t** pdst, const uint32_t* src, int src_len,
    UnicodeNormalizationEnum n_type,
    void* opaque, void* (*realloc_func)(void* opaque, void* ptr, size_t size));
int unicode_normalize_boundary(uint32_t c);

int unicode_script(CharRange* cr, const char* script_name, int is_ext);
int unicode_general_category(CharRange* cr, const char* gc_name);
int unicode_prop(CharRange* cr, const char* prop_name);

typedef void UnicodeSequencePropCB(void* opaque, const uint32_t* buf, int len);
int unicode_sequence_prop(const char* prop_name, UnicodeSequencePropCB* cb, void* opaque,
    CharRange* cr);

int lre_case_conv(uint32_t* res, uint32_t c, int conv_type);
int lre_canonicalize(uint32_t c, int is_unicode);

static inline uint32_t lre_canonicalize_fast(uint32_t c, int is_unicode)
{
    if (c < 128) {
        if (is_unicode) {
            if (c >= 'A' && c <= 'Z')
                return c - 'A' + 'a';
        } else {
            if (c >= 'a' && c <= 'z')
                return c - 'a' + 'A';
        }
        return c;
    }
    return (uint32_t)lre_canonicalize(c, is_unicode);
}

enum {
    UNICODE_C_SPACE = (1 << 0),
    UNICODE_C_DIGIT = (1 << 1),
    UNICODE_C_UPPER = (1 << 2),
    UNICODE_C_LOWER = (1 << 3),
    UNICODE_C_UNDER = (1 << 4),
    UNICODE_C_DOLLAR = (1 << 5),
    UNICODE_C_XDIGIT = (1 << 6),
};
extern uint8_t const lre_ctype_bits[256];

int lre_is_cased(uint32_t c);
int lre_is_case_ignorable(uint32_t c);
int lre_is_id_start(uint32_t c);
int lre_is_id_continue(uint32_t c);

static inline int lre_is_space_byte(uint8_t c)
{
    return lre_ctype_bits[c] & UNICODE_C_SPACE;
}

static inline int lre_is_id_start_byte(uint8_t c)
{
    return lre_ctype_bits[c] & (UNICODE_C_UPPER | UNICODE_C_LOWER | UNICODE_C_UNDER | UNICODE_C_DOLLAR);
}

static inline int lre_is_id_continue_byte(uint8_t c)
{
    return lre_ctype_bits[c] & (UNICODE_C_UPPER | UNICODE_C_LOWER | UNICODE_C_UNDER | UNICODE_C_DOLLAR | UNICODE_C_DIGIT);
}

static inline int lre_is_word_byte(uint8_t c)
{
    return lre_ctype_bits[c] & (UNICODE_C_UPPER | UNICODE_C_LOWER | UNICODE_C_UNDER | UNICODE_C_DIGIT);
}

int lre_is_space_non_ascii(uint32_t c);

static inline int lre_is_space(uint32_t c)
{
    if (c < 256)
        return lre_is_space_byte((uint8_t)c);
    else
        return lre_is_space_non_ascii(c);
}

static inline int lre_js_is_ident_first(uint32_t c)
{
    if (c < 128) {
        return lre_is_id_start_byte((uint8_t)c);
    } else {
#ifdef CONFIG_ALL_UNICODE
        return lre_is_id_start(c);
#else
        return !lre_is_space_non_ascii(c);
#endif
    }
}

static inline int lre_js_is_ident_next(uint32_t c)
{
    if (c < 128) {
        return lre_is_id_continue_byte((uint8_t)c);
    } else {
        if (c >= 0x200C && c <= 0x200D)
            return 1;
#ifdef CONFIG_ALL_UNICODE
        return lre_is_id_continue(c);
#else
        return !lre_is_space_non_ascii(c);
#endif
    }
}

#endif
