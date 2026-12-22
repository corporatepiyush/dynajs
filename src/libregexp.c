#include <stdlib.h>
#include <stdio.h>
#include <stdarg.h>
#include <inttypes.h>
#include <string.h>
#include <assert.h>

#include "cutils.h"
#include "libregexp.h"
#include "libunicode.h"
#include "core/dyn-simdk.h"

#ifndef CONFIG_RE_PREFILTER
#define CONFIG_RE_PREFILTER 1
#endif

#if defined(TEST)
#define DUMP_REOP
#endif
typedef enum {
#define DEF(id, size) REOP_##id,
#include "libregexp-opcode.h"
#undef DEF
    REOP_COUNT,
} REOPCodeEnum;

#define CAPTURE_COUNT_MAX 255
#define REGISTER_COUNT_MAX 255
#define INTERRUPT_COUNTER_INIT 10000

#define LRE_EXEC_STEPS_PER_CHAR 1000

#ifndef LRE_BACKTRACK_MAX_STACK_SIZE
#define LRE_BACKTRACK_MAX_STACK_SIZE (256u << 20)
#endif

#define CP_LS 0x2028
#define CP_PS 0x2029

#define TMP_BUF_SIZE 128

typedef struct {
    uint32_t name_off;
    uint32_t name_len;
    uint32_t cap_idx;
    uint32_t gpos;
} RENameEntry;

typedef struct {
    RENameEntry* entries;
    uint8_t* arena;
    uint32_t* sorted;
    int count;
    int size;
    int arena_len;
    int arena_size;
} RENameIndex;

typedef struct REDupName {
    struct REDupName* next;
    uint32_t hash;
    uint32_t name_len;
    uint32_t scope_bits[8];
    char name[];
} REDupName;

typedef struct {
    REDupName** tab;
    int tab_size;
    int count;
} REDupSet;

typedef struct {
    DynBuf byte_code;
    DynBuf group_names;
    const uint8_t* buf_ptr;
    const uint8_t* buf_end;
    const uint8_t* buf_start;
    RENameIndex* names;
    REDupSet* dups;
    void* opaque;
    int re_flags;
    int capture_count;
    int total_capture_count;
    int has_named_captures;
    BOOL is_unicode;
    BOOL unicode_sets;
    BOOL ignore_case;
    BOOL multi_line;
    BOOL dotall;
    uint8_t group_name_scope;
    union {
        char error_msg[TMP_BUF_SIZE];
        char tmp_buf[TMP_BUF_SIZE];
    } u;
} REParseState;

typedef struct {
#ifdef DUMP_REOP
    const char* name;
#endif
    uint8_t size;
} REOpCode;

static const REOpCode reopcode_info[REOP_COUNT] = {
#ifdef DUMP_REOP
#define DEF(id, size) { #id, size },
#else
#define DEF(id, size) { size },
#endif
#include "libregexp-opcode.h"
#undef DEF
};

#define RE_HEADER_FLAGS 0
#define RE_HEADER_CAPTURE_COUNT 2
#define RE_HEADER_REGISTER_COUNT 3
#define RE_HEADER_BYTECODE_LEN 4

#define RE_HEADER_LEN 8
#define RE_BC_LEN_MASK 0x7fffffffu
#define RE_BC_STAR_LOOPS 0x80000000u

static inline int is_digit(int c)
{
    return c >= '0' && c <= '9';
}

static int dbuf_insert(DynBuf* s, int pos, int len)
{
    if (dbuf_claim(s, len))
        return -1;
    memmove(s->buf + pos + len, s->buf + pos, s->size - pos);
    s->size += len;
    return 0;
}

typedef struct REString {
    struct REString* next;
    uint32_t hash;
    uint32_t len;
    uint32_t buf[];
} REString;

typedef struct {
    CharRange cr;
    uint32_t n_strings;
    uint32_t hash_size;
    int hash_bits;
    REString** hash_table;
} REStringList;

static uint32_t re_string_hash(int len, const uint32_t* buf)
{
    int i;
    uint32_t h;
    h = 1;
    for (i = 0; i < len; i++)
        h = h * 263 + buf[i];
    return h * 0x61C88647;
}

static void re_string_list_init(REParseState* s1, REStringList* s)
{
    cr_init(&s->cr, s1->opaque, lre_realloc);
    s->n_strings = 0;
    s->hash_size = 0;
    s->hash_bits = 0;
    s->hash_table = NULL;
}

static void re_string_list_free(REStringList* s)
{
    REString *p, *p_next;
    int i;
    for (i = 0; i < s->hash_size; i++) {
        for (p = s->hash_table[i]; p != NULL; p = p_next) {
            p_next = p->next;
            lre_realloc(s->cr.mem_opaque, p, 0);
        }
    }
    lre_realloc(s->cr.mem_opaque, s->hash_table, 0);

    cr_free(&s->cr);
}

static void lre_print_char(int c, BOOL is_range)
{
    if (c == '\'' || c == '\\' || (is_range && (c == '-' || c == ']'))) {
        printf("\\%c", c);
    } else if (c >= ' ' && c <= 126) {
        printf("%c", c);
    } else {
        printf("\\u{%04x}", c);
    }
}

static __maybe_unused void re_string_list_dump(const char* str, const REStringList* s)
{
    REString* p;
    const CharRange* cr;
    int i, j, k;

    printf("%s:\n", str);
    printf("  ranges: [");
    cr = &s->cr;
    for (i = 0; i < cr->len; i += 2) {
        lre_print_char(cr->points[i], TRUE);
        if (cr->points[i] != cr->points[i + 1] - 1) {
            printf("-");
            lre_print_char(cr->points[i + 1] - 1, TRUE);
        }
    }
    printf("]\n");

    j = 0;
    for (i = 0; i < s->hash_size; i++) {
        for (p = s->hash_table[i]; p != NULL; p = p->next) {
            printf("  %d/%d: '", j, s->n_strings);
            for (k = 0; k < p->len; k++) {
                lre_print_char(p->buf[k], FALSE);
            }
            printf("'\n");
            j++;
        }
    }
}

static int re_string_find2(REStringList* s, int len, const uint32_t* buf,
    uint32_t h0, BOOL add_flag)
{
    uint32_t h = 0;
    REString* p;
    if (s->n_strings != 0) {
        h = h0 >> (32 - s->hash_bits);
        for (p = s->hash_table[h]; p != NULL; p = p->next) {
            if (p->hash == h0 && p->len == len && !memcmp(p->buf, buf, len * sizeof(buf[0]))) {
                return 1;
            }
        }
    }
    if (!add_flag)
        return 0;
    if (unlikely((s->n_strings + 1) > s->hash_size)) {
        REString **new_hash_table, *p_next;
        int new_hash_bits, i;
        uint32_t new_hash_size;
        new_hash_bits = max_int(s->hash_bits + 1, 4);
        new_hash_size = 1 << new_hash_bits;
        new_hash_table = lre_realloc(s->cr.mem_opaque, NULL,
            sizeof(new_hash_table[0]) * new_hash_size);
        if (!new_hash_table)
            return -1;
        memset(new_hash_table, 0, sizeof(new_hash_table[0]) * new_hash_size);
        for (i = 0; i < s->hash_size; i++) {
            for (p = s->hash_table[i]; p != NULL; p = p_next) {
                p_next = p->next;
                h = p->hash >> (32 - new_hash_bits);
                p->next = new_hash_table[h];
                new_hash_table[h] = p;
            }
        }
        lre_realloc(s->cr.mem_opaque, s->hash_table, 0);
        s->hash_bits = new_hash_bits;
        s->hash_size = new_hash_size;
        s->hash_table = new_hash_table;
        h = h0 >> (32 - s->hash_bits);
    }

    p = lre_realloc(s->cr.mem_opaque, NULL, sizeof(REString) + len * sizeof(buf[0]));
    if (!p)
        return -1;
    p->next = s->hash_table[h];
    s->hash_table[h] = p;
    s->n_strings++;
    p->hash = h0;
    p->len = len;
    memcpy(p->buf, buf, sizeof(buf[0]) * len);
    return 1;
}

static int re_string_find(REStringList* s, int len, const uint32_t* buf,
    BOOL add_flag)
{
    uint32_t h0;
    h0 = re_string_hash(len, buf);
    return re_string_find2(s, len, buf, h0, add_flag);
}

static int re_string_add(REStringList* s, int len, const uint32_t* buf)
{
    if (len == 1) {
        return cr_union_interval(&s->cr, buf[0], buf[0]);
    }
    if (re_string_find(s, len, buf, TRUE) < 0)
        return -1;
    return 0;
}

static int re_string_list_op(REStringList* a, REStringList* b, int op)
{
    int i, ret;
    REString *p, **pp;

    if (cr_op1(&a->cr, b->cr.points, b->cr.len, op))
        return -1;

    switch (op) {
    case CR_OP_UNION:
        if (b->n_strings != 0) {
            for (i = 0; i < b->hash_size; i++) {
                for (p = b->hash_table[i]; p != NULL; p = p->next) {
                    if (re_string_find2(a, p->len, p->buf, p->hash, TRUE) < 0)
                        return -1;
                }
            }
        }
        break;
    case CR_OP_INTER:
    case CR_OP_SUB:
        for (i = 0; i < a->hash_size; i++) {
            pp = &a->hash_table[i];
            for (;;) {
                p = *pp;
                if (p == NULL)
                    break;
                ret = re_string_find2(b, p->len, p->buf, p->hash, FALSE);
                if (op == CR_OP_SUB)
                    ret = !ret;
                if (!ret) {
                    *pp = p->next;
                    a->n_strings--;
                    lre_realloc(a->cr.mem_opaque, p, 0);
                } else {
                    pp = &p->next;
                }
            }
        }
        break;
    default:
        abort();
    }
    return 0;
}

static int re_string_list_canonicalize(REParseState* s1,
    REStringList* s, BOOL is_unicode)
{
    if (cr_regexp_canonicalize(&s->cr, is_unicode))
        return -1;
    if (s->n_strings != 0) {
        REStringList a_s, *a = &a_s;
        int i, j;
        REString* p;

        re_string_list_init(s1, a);

        a->n_strings = s->n_strings;
        a->hash_size = s->hash_size;
        a->hash_bits = s->hash_bits;
        a->hash_table = s->hash_table;

        s->n_strings = 0;
        s->hash_size = 0;
        s->hash_bits = 0;
        s->hash_table = NULL;

        for (i = 0; i < a->hash_size; i++) {
            for (p = a->hash_table[i]; p != NULL; p = p->next) {
                for (j = 0; j < p->len; j++) {
                    p->buf[j] = lre_canonicalize(p->buf[j], is_unicode);
                }
                if (re_string_add(s, p->len, p->buf)) {
                    re_string_list_free(a);
                    return -1;
                }
            }
        }
        re_string_list_free(a);
    }
    return 0;
}

static const uint16_t char_range_d[] = {
    1,
    0x0030,
    0x0039 + 1,
};

static const uint16_t char_range_s[] = {
    10,
    0x0009,
    0x000D + 1,
    0x0020,
    0x0020 + 1,
    0x00A0,
    0x00A0 + 1,
    0x1680,
    0x1680 + 1,
    0x2000,
    0x200A + 1,
    0x2028,
    0x2029 + 1,
    0x202F,
    0x202F + 1,
    0x205F,
    0x205F + 1,
    0x3000,
    0x3000 + 1,
    0xFEFF,
    0xFEFF + 1,
};

static const uint16_t char_range_w[] = {
    4,
    0x0030,
    0x0039 + 1,
    0x0041,
    0x005A + 1,
    0x005F,
    0x005F + 1,
    0x0061,
    0x007A + 1,
};

#define CLASS_RANGE_BASE 0x40000000

typedef enum {
    CHAR_RANGE_d,
    CHAR_RANGE_D,
    CHAR_RANGE_s,
    CHAR_RANGE_S,
    CHAR_RANGE_w,
    CHAR_RANGE_W,
} CharRangeEnum;

static const uint16_t* const char_range_table[] = {
    char_range_d,
    char_range_s,
    char_range_w,
};

static int cr_init_char_range(REParseState* s, REStringList* cr, uint32_t c)
{
    BOOL invert;
    const uint16_t* c_pt;
    int len, i;

    invert = c & 1;
    c_pt = char_range_table[c >> 1];
    len = *c_pt++;
    re_string_list_init(s, cr);
    for (i = 0; i < len * 2; i++) {
        if (cr_add_point(&cr->cr, c_pt[i]))
            goto fail;
    }
    if (invert) {
        if (cr_invert(&cr->cr))
            goto fail;
    }
    return 0;
fail:
    re_string_list_free(cr);
    return -1;
}

#ifdef DUMP_REOP
static __maybe_unused void lre_dump_bytecode(const uint8_t* buf,
    int buf_len)
{
    int pos, len, opcode, bc_len, re_flags, i;
    uint32_t val, val2;

    assert(buf_len >= RE_HEADER_LEN);

    re_flags = lre_get_flags(buf);
    bc_len = get_u32(buf + RE_HEADER_BYTECODE_LEN) & RE_BC_LEN_MASK;
    assert(bc_len + RE_HEADER_LEN <= buf_len);
    printf("flags: 0x%x capture_count=%d reg_count=%d\n",
        re_flags, buf[RE_HEADER_CAPTURE_COUNT], buf[RE_HEADER_REGISTER_COUNT]);
    if (re_flags & LRE_FLAG_NAMED_GROUPS) {
        const char* p;
        p = (char*)buf + RE_HEADER_LEN + bc_len;
        printf("named groups: ");
        for (i = 1; i < buf[RE_HEADER_CAPTURE_COUNT]; i++) {
            if (i != 1)
                printf(",");
            printf("<%s>", p);
            p += strlen(p) + LRE_GROUP_NAME_TRAILER_LEN;
        }
        printf("\n");
        assert(p == (char*)(buf + buf_len));
    }
    printf("bytecode_len=%d\n", bc_len);

    buf += RE_HEADER_LEN;
    pos = 0;
    while (pos < bc_len) {
        printf("%5u: ", pos);
        opcode = buf[pos];
        len = reopcode_info[opcode].size;
        if (opcode >= REOP_COUNT) {
            printf(" invalid opcode=0x%02x\n", opcode);
            break;
        }
        if ((pos + len) > bc_len) {
            printf(" buffer overflow (opcode=0x%02x)\n", opcode);
            break;
        }
        printf("%s", reopcode_info[opcode].name);
        switch (opcode) {
        case REOP_char:
        case REOP_char_i:
            val = get_u16(buf + pos + 1);
            if (val >= ' ' && val <= 126)
                printf(" '%c'", val);
            else
                printf(" 0x%04x", val);
            break;
        case REOP_char32:
        case REOP_char32_i:
            val = get_u32(buf + pos + 1);
            if (val >= ' ' && val <= 126)
                printf(" '%c'", val);
            else
                printf(" 0x%08x", val);
            break;
        case REOP_goto:
        case REOP_split_goto_first:
        case REOP_split_next_first:
        case REOP_lookahead:
        case REOP_negative_lookahead:
            val = get_u32(buf + pos + 1);
            val += (pos + 5);
            printf(" %u", val);
            break;
        case REOP_loop:
            val2 = buf[pos + 1];
            val = get_u32(buf + pos + 2);
            val += (pos + 6);
            printf(" r%u, %u", val2, val);
            break;
        case REOP_loop_split_goto_first:
        case REOP_loop_split_next_first:
        case REOP_loop_check_adv_split_goto_first:
        case REOP_loop_check_adv_split_next_first: {
            uint32_t limit;
            val2 = buf[pos + 1];
            limit = get_u32(buf + pos + 2);
            val = get_u32(buf + pos + 6);
            val += (pos + 10);
            printf(" r%u, %u, %u", val2, limit, val);
        } break;
        case REOP_save_start:
        case REOP_save_end:
            printf(" %u", buf[pos + 1]);
            break;
        case REOP_back_reference:
        case REOP_back_reference_i:
        case REOP_backward_back_reference:
        case REOP_backward_back_reference_i: {
            int n, i;
            n = buf[pos + 1];
            len += n;
            for (i = 0; i < n; i++) {
                if (i != 0)
                    printf(",");
                printf(" %u", buf[pos + 2 + i]);
            }
        } break;
        case REOP_save_reset:
            printf(" %u %u", buf[pos + 1], buf[pos + 2]);
            break;
        case REOP_set_i32:
            val = buf[pos + 1];
            val2 = get_u32(buf + pos + 2);
            printf(" r%u, %d", val, val2);
            break;
        case REOP_set_char_pos:
        case REOP_check_advance:
            val = buf[pos + 1];
            printf(" r%u", val);
            break;
        case REOP_range:
        case REOP_range_i: {
            int n, i;
            n = get_u16(buf + pos + 1);
            len += n * 4;
            for (i = 0; i < n * 2; i++) {
                val = get_u16(buf + pos + 3 + i * 2);
                printf(" 0x%04x", val);
            }
        } break;
        case REOP_range32:
        case REOP_range32_i: {
            int n, i;
            n = get_u16(buf + pos + 1);
            len += n * 8;
            for (i = 0; i < n * 2; i++) {
                val = get_u32(buf + pos + 3 + i * 4);
                printf(" 0x%08x", val);
            }
        } break;
        default:
            break;
        }
        printf("\n");
        pos += len;
    }
}
#endif

static void re_emit_op(REParseState* s, int op)
{
    dbuf_putc(&s->byte_code, op);
}

static void re_patch_u32(REParseState* s, int pos, uint32_t val)
{
    if (!dbuf_error(&s->byte_code))
        put_u32(s->byte_code.buf + pos, val);
}

static int re_emit_op_u32(REParseState* s, int op, uint32_t val)
{
    int pos;
    dbuf_putc(&s->byte_code, op);
    pos = s->byte_code.size;
    dbuf_put_u32(&s->byte_code, val);
    return pos;
}

static int re_emit_goto(REParseState* s, int op, uint32_t val)
{
    int pos;
    dbuf_putc(&s->byte_code, op);
    pos = s->byte_code.size;
    dbuf_put_u32(&s->byte_code, val - (pos + 4));
    return pos;
}

static int re_emit_goto_u8(REParseState* s, int op, uint32_t arg, uint32_t val)
{
    int pos;
    dbuf_putc(&s->byte_code, op);
    dbuf_putc(&s->byte_code, arg);
    pos = s->byte_code.size;
    dbuf_put_u32(&s->byte_code, val - (pos + 4));
    return pos;
}

static int re_emit_goto_u8_u32(REParseState* s, int op, uint32_t arg0, uint32_t arg1, uint32_t val)
{
    int pos;
    dbuf_putc(&s->byte_code, op);
    dbuf_putc(&s->byte_code, arg0);
    dbuf_put_u32(&s->byte_code, arg1);
    pos = s->byte_code.size;
    dbuf_put_u32(&s->byte_code, val - (pos + 4));
    return pos;
}

static void re_emit_op_u8(REParseState* s, int op, uint32_t val)
{
    dbuf_putc(&s->byte_code, op);
    dbuf_putc(&s->byte_code, val);
}

static void re_emit_op_u16(REParseState* s, int op, uint32_t val)
{
    dbuf_putc(&s->byte_code, op);
    dbuf_put_u16(&s->byte_code, val);
}

static int __attribute__((format(printf, 2, 3))) re_parse_error(REParseState* s, const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s->u.error_msg, sizeof(s->u.error_msg), fmt, ap);
    va_end(ap);
    return -1;
}

static int re_parse_out_of_memory(REParseState* s)
{
    return re_parse_error(s, "out of memory");
}

static int parse_digits(const uint8_t** pp, BOOL allow_overflow)
{
    const uint8_t* p;
    uint64_t v;
    int c;

    p = *pp;
    v = 0;
    for (;;) {
        c = *p;
        if (c < '0' || c > '9')
            break;
        v = v * 10 + c - '0';
        if (v >= INT32_MAX) {
            if (allow_overflow)
                v = INT32_MAX;
            else
                return -1;
        }
        p++;
    }
    *pp = p;
    return v;
}

static int re_parse_expect(REParseState* s, const uint8_t** pp, int c)
{
    const uint8_t* p;
    p = *pp;
    if (*p != c)
        return re_parse_error(s, "expecting '%c'", c);
    p++;
    *pp = p;
    return 0;
}

int lre_parse_escape(const uint8_t** pp, int allow_utf16)
{
    const uint8_t* p;
    uint32_t c;

    p = *pp;
    c = *p++;
    switch (c) {
    case 'b':
        c = '\b';
        break;
    case 'f':
        c = '\f';
        break;
    case 'n':
        c = '\n';
        break;
    case 'r':
        c = '\r';
        break;
    case 't':
        c = '\t';
        break;
    case 'v':
        c = '\v';
        break;
    case 'x': {
        int h0, h1;

        h0 = from_hex(*p++);
        if (h0 < 0)
            return -1;
        h1 = from_hex(*p++);
        if (h1 < 0)
            return -1;
        c = (h0 << 4) | h1;
    } break;
    case 'u': {
        int h, i;
        uint32_t c1;

        if (*p == '{' && allow_utf16) {
            p++;
            c = 0;
            for (;;) {
                h = from_hex(*p++);
                if (h < 0)
                    return -1;
                c = (c << 4) | h;
                if (c > 0x10FFFF)
                    return -1;
                if (*p == '}')
                    break;
            }
            p++;
        } else {
            c = 0;
            for (i = 0; i < 4; i++) {
                h = from_hex(*p++);
                if (h < 0) {
                    return -1;
                }
                c = (c << 4) | h;
            }
            if (is_hi_surrogate(c) && allow_utf16 == 2 && p[0] == '\\' && p[1] == 'u') {
                c1 = 0;
                for (i = 0; i < 4; i++) {
                    h = from_hex(p[2 + i]);
                    if (h < 0)
                        break;
                    c1 = (c1 << 4) | h;
                }
                if (i == 4 && is_lo_surrogate(c1)) {
                    p += 6;
                    c = from_surrogate(c, c1);
                }
            }
        }
    } break;
    case '0':
    case '1':
    case '2':
    case '3':
    case '4':
    case '5':
    case '6':
    case '7':
        c -= '0';
        if (allow_utf16 == 2) {
            if (c != 0 || is_digit(*p))
                return -1;
        } else {
            uint32_t v;
            v = *p - '0';
            if (v > 7)
                break;
            c = (c << 3) | v;
            p++;
            if (c >= 32)
                break;
            v = *p - '0';
            if (v > 7)
                break;
            c = (c << 3) | v;
            p++;
        }
        break;
    default:
        return -2;
    }
    *pp = p;
    return c;
}

#ifdef CONFIG_ALL_UNICODE
static BOOL is_unicode_char(int c)
{
    return ((c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c == '_'));
}

static void seq_prop_cb(void* opaque, const uint32_t* seq, int seq_len)
{
    REStringList* sl = opaque;
    re_string_add(sl, seq_len, seq);
}

static int parse_unicode_property(REParseState* s, REStringList* cr,
    const uint8_t** pp, BOOL is_inv,
    BOOL allow_sequence_prop)
{
    const uint8_t* p;
    char name[64], value[64];
    char* q;
    BOOL script_ext;
    int ret;

    p = *pp;
    if (*p != '{')
        return re_parse_error(s, "expecting '{' after \\p");
    p++;
    q = name;
    while (is_unicode_char(*p)) {
        if ((q - name) >= sizeof(name) - 1)
            goto unknown_property_name;
        *q++ = *p++;
    }
    *q = '\0';
    q = value;
    if (*p == '=') {
        p++;
        while (is_unicode_char(*p)) {
            if ((q - value) >= sizeof(value) - 1)
                return re_parse_error(s, "unknown unicode property value");
            *q++ = *p++;
        }
    }
    *q = '\0';
    if (*p != '}')
        return re_parse_error(s, "expecting '}'");
    p++;
    if (!strcmp(name, "Script") || !strcmp(name, "sc")) {
        script_ext = FALSE;
        goto do_script;
    } else if (!strcmp(name, "Script_Extensions") || !strcmp(name, "scx")) {
        script_ext = TRUE;
    do_script:
        re_string_list_init(s, cr);
        ret = unicode_script(&cr->cr, value, script_ext);
        if (ret) {
            re_string_list_free(cr);
            if (ret == -2)
                return re_parse_error(s, "unknown unicode script");
            else
                goto out_of_memory;
        }
    } else if (!strcmp(name, "General_Category") || !strcmp(name, "gc")) {
        re_string_list_init(s, cr);
        ret = unicode_general_category(&cr->cr, value);
        if (ret) {
            re_string_list_free(cr);
            if (ret == -2)
                return re_parse_error(s, "unknown unicode general category");
            else
                goto out_of_memory;
        }
    } else if (value[0] == '\0') {
        re_string_list_init(s, cr);
        ret = unicode_general_category(&cr->cr, name);
        if (ret == -1) {
            re_string_list_free(cr);
            goto out_of_memory;
        }
        if (ret < 0) {
            ret = unicode_prop(&cr->cr, name);
            if (ret == -1) {
                re_string_list_free(cr);
                goto out_of_memory;
            }
        }
        if (ret < 0 && !is_inv && allow_sequence_prop) {
            CharRange cr_tmp;
            cr_init(&cr_tmp, s->opaque, lre_realloc);
            ret = unicode_sequence_prop(name, seq_prop_cb, cr, &cr_tmp);
            cr_free(&cr_tmp);
            if (ret == -1) {
                re_string_list_free(cr);
                goto out_of_memory;
            }
        }
        if (ret < 0)
            goto unknown_property_name;
    } else {
    unknown_property_name:
        return re_parse_error(s, "unknown unicode property name");
    }

    if (s->ignore_case && s->unicode_sets) {
        if (re_string_list_canonicalize(s, cr, s->is_unicode)) {
            re_string_list_free(cr);
            goto out_of_memory;
        }
    }
    if (is_inv) {
        if (cr_invert(&cr->cr)) {
            re_string_list_free(cr);
            goto out_of_memory;
        }
    }
    if (s->ignore_case && !s->unicode_sets) {
        if (re_string_list_canonicalize(s, cr, s->is_unicode)) {
            re_string_list_free(cr);
            goto out_of_memory;
        }
    }
    *pp = p;
    return 0;
out_of_memory:
    return re_parse_out_of_memory(s);
}
#endif

static int get_class_atom(REParseState* s, REStringList* cr,
    const uint8_t** pp, BOOL inclass);

static int parse_class_string_disjunction(REParseState* s, REStringList* cr,
    const uint8_t** pp)
{
    const uint8_t* p;
    DynBuf str;
    int c;

    p = *pp;
    if (*p != '{')
        return re_parse_error(s, "expecting '{' after \\q");

    dbuf_init2(&str, s->opaque, lre_realloc);
    re_string_list_init(s, cr);

    p++;
    for (;;) {
        str.size = 0;
        while (*p != '}' && *p != '|') {
            c = get_class_atom(s, NULL, &p, TRUE);
            if (c < 0)
                goto fail;
            if (dbuf_put_u32(&str, c)) {
                re_parse_out_of_memory(s);
                goto fail;
            }
        }
        if (re_string_add(cr, str.size / 4, (uint32_t*)str.buf)) {
            re_parse_out_of_memory(s);
            goto fail;
        }
        if (*p == '}')
            break;
        p++;
    }
    if (s->ignore_case) {
        if (re_string_list_canonicalize(s, cr, TRUE))
            goto fail;
    }
    p++;
    dbuf_free(&str);
    *pp = p;
    return 0;
fail:
    dbuf_free(&str);
    re_string_list_free(cr);
    return -1;
}

static int get_class_atom(REParseState* s, REStringList* cr,
    const uint8_t** pp, BOOL inclass)
{
    const uint8_t* p;
    uint32_t c;
    int ret;

    p = *pp;

    c = *p;
    switch (c) {
    case '\\':
        p++;
        if (p >= s->buf_end)
            goto unexpected_end;
        c = *p++;
        switch (c) {
        case 'd':
            c = CHAR_RANGE_d;
            goto class_range;
        case 'D':
            c = CHAR_RANGE_D;
            goto class_range;
        case 's':
            c = CHAR_RANGE_s;
            goto class_range;
        case 'S':
            c = CHAR_RANGE_S;
            goto class_range;
        case 'w':
            c = CHAR_RANGE_w;
            goto class_range;
        case 'W':
            c = CHAR_RANGE_W;
        class_range:
            if (!cr)
                goto default_escape;
            if (cr_init_char_range(s, cr, c))
                return -1;
            c += CLASS_RANGE_BASE;
            break;
        case 'c':
            c = *p;
            if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (((c >= '0' && c <= '9') || c == '_') && inclass && !s->is_unicode)) {
                c &= 0x1f;
                p++;
            } else if (s->is_unicode) {
                goto invalid_escape;
            } else {
                p--;
                c = '\\';
            }
            break;
        case '-':
            if (!inclass && s->is_unicode)
                goto invalid_escape;
            break;
        case '&':
        case '!':
        case '#':
        case '%':
        case ',':
        case ':':
        case ';':
        case '<':
        case '=':
        case '>':
        case '@':
        case '`':
        case '~':
            if (s->is_unicode && (!inclass || !s->unicode_sets))
                goto invalid_escape;
            break;
        case '^':
        case '$':
        case '\\':
        case '.':
        case '*':
        case '+':
        case '?':
        case '(':
        case ')':
        case '[':
        case ']':
        case '{':
        case '}':
        case '|':
        case '/':
            break;
#ifdef CONFIG_ALL_UNICODE
        case 'p':
        case 'P':
            if (s->is_unicode && cr) {
                if (parse_unicode_property(s, cr, &p, (c == 'P'), s->unicode_sets))
                    return -1;
                c = CLASS_RANGE_BASE;
                break;
            }
            goto default_escape;
#endif
        case 'q':
            if (s->unicode_sets && cr && inclass) {
                if (parse_class_string_disjunction(s, cr, &p))
                    return -1;
                c = CLASS_RANGE_BASE;
                break;
            }
            goto default_escape;
        default:
        default_escape:
            p--;
            ret = lre_parse_escape(&p, s->is_unicode * 2);
            if (ret >= 0) {
                c = ret;
            } else {
                if (s->is_unicode) {
                invalid_escape:
                    return re_parse_error(s, "invalid escape sequence in regular expression");
                } else {
                    goto normal_char;
                }
            }
            break;
        }
        break;
    case '\0':
        if (p >= s->buf_end) {
        unexpected_end:
            return re_parse_error(s, "unexpected end");
        }
        goto normal_char;

    case '&':
    case '!':
    case '#':
    case '$':
    case '%':
    case '*':
    case '+':
    case ',':
    case '.':
    case ':':
    case ';':
    case '<':
    case '=':
    case '>':
    case '?':
    case '@':
    case '^':
    case '`':
    case '~':
        if (inclass && s->unicode_sets && p[1] == c) {
            return re_parse_error(s, "invalid class set operation in regular expression");
        }
        goto normal_char;

    case '(':
    case ')':
    case '[':
    case ']':
    case '{':
    case '}':
    case '/':
    case '-':
    case '|':
        if (inclass && s->unicode_sets) {
            return re_parse_error(s, "invalid character in class in regular expression");
        }
        goto normal_char;

    default:
    normal_char:
        if (c >= 128) {
            c = unicode_from_utf8(p, UTF8_CHAR_LEN_MAX, &p);
            if ((unsigned)c > 0xffff && !s->is_unicode) {
                return re_parse_error(s, "malformed unicode char");
            }
        } else {
            p++;
        }
        break;
    }
    *pp = p;
    return c;
}

static int re_emit_range(REParseState* s, const CharRange* cr)
{
    int len, i;
    uint32_t high;

    len = (unsigned)cr->len / 2;
    if (len >= 65535)
        return re_parse_error(s, "too many ranges");
    if (len == 0) {
        re_emit_op_u32(s, REOP_char32, -1);
    } else {
        high = cr->points[cr->len - 1];
        if (high == UINT32_MAX)
            high = cr->points[cr->len - 2];
        if (high <= 0xffff) {
            re_emit_op_u16(s, s->ignore_case ? REOP_range_i : REOP_range, len);
            for (i = 0; i < cr->len; i += 2) {
                dbuf_put_u16(&s->byte_code, cr->points[i]);
                high = cr->points[i + 1] - 1;
                if (high == UINT32_MAX - 1)
                    high = 0xffff;
                dbuf_put_u16(&s->byte_code, high);
            }
        } else {
            re_emit_op_u16(s, s->ignore_case ? REOP_range32_i : REOP_range32, len);
            for (i = 0; i < cr->len; i += 2) {
                dbuf_put_u32(&s->byte_code, cr->points[i]);
                dbuf_put_u32(&s->byte_code, cr->points[i + 1] - 1);
            }
        }
    }
    return 0;
}

static int re_string_cmp_len(const void* a, const void* b, void* arg)
{
    REString* p1 = *(REString* const*)a;
    REString* p2 = *(REString* const*)b;
    return (p1->len < p2->len) - (p1->len > p2->len);
}

static void re_emit_char(REParseState* s, int c)
{
    if (c <= 0xffff)
        re_emit_op_u16(s, s->ignore_case ? REOP_char_i : REOP_char, c);
    else
        re_emit_op_u32(s, s->ignore_case ? REOP_char32_i : REOP_char32, c);
}

static int re_emit_string_list(REParseState* s, const REStringList* sl, BOOL is_backward_dir)
{
    REString **tab, *p;
    int i, j, split_pos, last_match_pos, n;
    BOOL has_empty_string, is_last;

    if (sl->n_strings == 0) {
        if (re_emit_range(s, &sl->cr))
            return -1;
    } else {
        tab = lre_realloc(s->opaque, NULL, sizeof(tab[0]) * sl->n_strings);
        if (!tab) {
            re_parse_out_of_memory(s);
            return -1;
        }
        has_empty_string = FALSE;
        n = 0;
        for (i = 0; i < sl->hash_size; i++) {
            for (p = sl->hash_table[i]; p != NULL; p = p->next) {
                if (p->len == 0) {
                    has_empty_string = TRUE;
                } else {
                    tab[n++] = p;
                }
            }
        }
        assert(n <= sl->n_strings);

        rqsort(tab, n, sizeof(tab[0]), re_string_cmp_len, NULL);

        if (!is_backward_dir && n > 4 && !has_empty_string) {
            CharRange first_cr;
            cr_init(&first_cr, s->opaque, lre_realloc);
            if (sl->cr.len != 0 && cr_op1(&first_cr, sl->cr.points, sl->cr.len, CR_OP_UNION)) {
                cr_free(&first_cr);
                lre_realloc(s->opaque, tab, 0);
                re_parse_out_of_memory(s);
                return -1;
            }
            for (i = 0; i < n; i++) {
                uint32_t c0 = tab[i]->buf[0];
                if (cr_union_interval(&first_cr, c0, c0)) {
                    cr_free(&first_cr);
                    lre_realloc(s->opaque, tab, 0);
                    re_parse_out_of_memory(s);
                    return -1;
                }
            }
            if (first_cr.len != 0) {
                if (re_emit_range(s, &first_cr)) {
                    cr_free(&first_cr);
                    lre_realloc(s->opaque, tab, 0);
                    return -1;
                }
                re_emit_op(s, REOP_prev);
            }
            cr_free(&first_cr);
        }

        last_match_pos = -1;
        for (i = 0; i < n; i++) {
            p = tab[i];
            is_last = !has_empty_string && sl->cr.len == 0 && i == (n - 1);
            if (!is_last)
                split_pos = re_emit_op_u32(s, REOP_split_next_first, 0);
            else
                split_pos = 0;
            for (j = 0; j < p->len; j++) {
                re_emit_char(s, p->buf[j]);
            }
            if (!is_last) {
                last_match_pos = re_emit_op_u32(s, REOP_goto, last_match_pos);
                re_patch_u32(s, split_pos, s->byte_code.size - (split_pos + 4));
            }
        }

        if (sl->cr.len != 0) {
            is_last = !has_empty_string;
            if (!is_last)
                split_pos = re_emit_op_u32(s, REOP_split_next_first, 0);
            else
                split_pos = 0;
            if (re_emit_range(s, &sl->cr)) {
                lre_realloc(s->opaque, tab, 0);
                return -1;
            }
            if (!is_last)
                re_patch_u32(s, split_pos, s->byte_code.size - (split_pos + 4));
        }

        while (last_match_pos != -1 && !dbuf_error(&s->byte_code)) {
            int next_pos = get_u32(s->byte_code.buf + last_match_pos);
            put_u32(s->byte_code.buf + last_match_pos, s->byte_code.size - (last_match_pos + 4));
            last_match_pos = next_pos;
        }

        lre_realloc(s->opaque, tab, 0);
    }
    return 0;
}

static int re_parse_nested_class(REParseState* s, REStringList* cr, const uint8_t** pp);

static int re_parse_class_set_operand(REParseState* s, REStringList* cr, const uint8_t** pp)
{
    int c1;
    const uint8_t* p = *pp;

    if (*p == '[') {
        if (re_parse_nested_class(s, cr, pp))
            return -1;
    } else {
        c1 = get_class_atom(s, cr, pp, TRUE);
        if (c1 < 0)
            return -1;
        if (c1 < CLASS_RANGE_BASE) {
            re_string_list_init(s, cr);
            if (s->ignore_case)
                c1 = lre_canonicalize(c1, s->is_unicode);
            if (cr_union_interval(&cr->cr, c1, c1)) {
                re_string_list_free(cr);
                return -1;
            }
        }
    }
    return 0;
}

static int re_parse_nested_class(REParseState* s, REStringList* cr, const uint8_t** pp)
{
    const uint8_t* p;
    uint32_t c1, c2;
    int ret;
    REStringList cr1_s, *cr1 = &cr1_s;
    BOOL invert, is_first;

    re_string_list_init(s, cr);
    if (lre_check_stack_overflow(s->opaque, 0))
        return re_parse_error(s, "stack overflow");

    p = *pp;
    p++;

    invert = FALSE;
    if (*p == '^') {
        p++;
        invert = TRUE;
    }

    is_first = TRUE;
    for (;;) {
        if (*p == ']')
            break;
        if (*p == '[' && s->unicode_sets) {
            if (re_parse_nested_class(s, cr1, &p))
                goto fail;
            goto class_union;
        } else {
            c1 = get_class_atom(s, cr1, &p, TRUE);
            if ((int)c1 < 0)
                goto fail;
            if (*p == '-' && p[1] != ']') {
                const uint8_t* p0 = p + 1;
                if (p[1] == '-' && s->unicode_sets && is_first)
                    goto class_atom;
                if (c1 >= CLASS_RANGE_BASE) {
                    if (s->is_unicode) {
                        re_string_list_free(cr1);
                        goto invalid_class_range;
                    }
                    goto class_atom;
                }
                c2 = get_class_atom(s, cr1, &p0, TRUE);
                if ((int)c2 < 0)
                    goto fail;
                if (c2 >= CLASS_RANGE_BASE) {
                    re_string_list_free(cr1);
                    if (s->is_unicode) {
                        goto invalid_class_range;
                    }
                    goto class_atom;
                }
                p = p0;
                if (c2 < c1) {
                invalid_class_range:
                    re_parse_error(s, "invalid class range");
                    goto fail;
                }
                if (s->ignore_case) {
                    CharRange cr2_s, *cr2 = &cr2_s;
                    cr_init(cr2, s->opaque, lre_realloc);
                    if (cr_add_interval(cr2, c1, c2 + 1) || cr_regexp_canonicalize(cr2, s->is_unicode) || cr_op1(&cr->cr, cr2->points, cr2->len, CR_OP_UNION)) {
                        cr_free(cr2);
                        goto memory_error;
                    }
                    cr_free(cr2);
                } else {
                    if (cr_union_interval(&cr->cr, c1, c2))
                        goto memory_error;
                }
                is_first = FALSE;
            } else {
            class_atom:
                if (c1 >= CLASS_RANGE_BASE) {
                class_union:
                    ret = re_string_list_op(cr, cr1, CR_OP_UNION);
                    re_string_list_free(cr1);
                    if (ret)
                        goto memory_error;
                } else {
                    if (s->ignore_case)
                        c1 = lre_canonicalize(c1, s->is_unicode);
                    if (cr_union_interval(&cr->cr, c1, c1))
                        goto memory_error;
                }
            }
        }
        if (s->unicode_sets && is_first) {
            if (*p == '&' && p[1] == '&' && p[2] != '&') {
                for (;;) {
                    if (*p == ']') {
                        break;
                    } else if (*p == '&' && p[1] == '&' && p[2] != '&') {
                        p += 2;
                    } else {
                        goto invalid_operation;
                    }
                    if (re_parse_class_set_operand(s, cr1, &p))
                        goto fail;
                    ret = re_string_list_op(cr, cr1, CR_OP_INTER);
                    re_string_list_free(cr1);
                    if (ret)
                        goto memory_error;
                }
            } else if (*p == '-' && p[1] == '-') {
                for (;;) {
                    if (*p == ']') {
                        break;
                    } else if (*p == '-' && p[1] == '-') {
                        p += 2;
                    } else {
                    invalid_operation:
                        re_parse_error(s, "invalid operation in regular expression");
                        goto fail;
                    }
                    if (re_parse_class_set_operand(s, cr1, &p))
                        goto fail;
                    ret = re_string_list_op(cr, cr1, CR_OP_SUB);
                    re_string_list_free(cr1);
                    if (ret)
                        goto memory_error;
                }
            }
        }
        is_first = FALSE;
    }

    p++;
    *pp = p;
    if (invert) {
        if (cr->n_strings != 0) {
            re_parse_error(s, "negated character class with strings in regular expression");
            goto fail;
        }
        if (cr_invert(&cr->cr))
            goto memory_error;
    }
    return 0;
memory_error:
    re_parse_out_of_memory(s);
fail:
    re_string_list_free(cr);
    return -1;
}

static int re_parse_char_class(REParseState* s, const uint8_t** pp, BOOL is_backward_dir)
{
    REStringList cr_s, *cr = &cr_s;

    if (re_parse_nested_class(s, cr, pp))
        return -1;
    if (re_emit_string_list(s, cr, is_backward_dir))
        goto fail;
    re_string_list_free(cr);
    return 0;
fail:
    re_string_list_free(cr);
    return -1;
}

static BOOL re_need_check_adv_and_capture_init(BOOL* pneed_capture_init,
    const uint8_t* bc_buf, int bc_buf_len)
{
    int pos, opcode, len;
    uint32_t val;
    BOOL need_check_adv, need_capture_init;

    need_check_adv = TRUE;
    need_capture_init = FALSE;
    pos = 0;
    while (pos < bc_buf_len) {
        opcode = bc_buf[pos];
        len = reopcode_info[opcode].size;
        switch (opcode) {
        case REOP_range:
        case REOP_range_i:
            val = get_u16(bc_buf + pos + 1);
            len += val * 4;
            need_check_adv = FALSE;
            break;
        case REOP_range32:
        case REOP_range32_i:
            val = get_u16(bc_buf + pos + 1);
            len += val * 8;
            need_check_adv = FALSE;
            break;
        case REOP_char:
        case REOP_char_i:
        case REOP_char32:
        case REOP_char32_i:
        case REOP_dot:
        case REOP_any:
        case REOP_space:
        case REOP_not_space:
            need_check_adv = FALSE;
            break;
        case REOP_line_start:
        case REOP_line_start_m:
        case REOP_line_end:
        case REOP_line_end_m:
        case REOP_set_i32:
        case REOP_set_char_pos:
        case REOP_word_boundary:
        case REOP_word_boundary_i:
        case REOP_not_word_boundary:
        case REOP_not_word_boundary_i:
        case REOP_prev:
            break;
        case REOP_save_start:
        case REOP_save_end:
        case REOP_save_reset:
            break;
        case REOP_back_reference:
        case REOP_back_reference_i:
        case REOP_backward_back_reference:
        case REOP_backward_back_reference_i:
            val = bc_buf[pos + 1];
            len += val;
            need_capture_init = TRUE;
            break;
        default:
            need_capture_init = TRUE;
            goto done;
        }
        pos += len;
    }
done:
    *pneed_capture_init = need_capture_init;
    return need_check_adv;
}

static int re_parse_group_name(char* buf, int buf_size, const uint8_t** pp)
{
    const uint8_t *p, *p1;
    uint32_t c, d;
    char* q;

    p = *pp;
    q = buf;
    for (;;) {
        c = *p;
        if (c == '\\') {
            p++;
            if (*p != 'u')
                return -1;
            c = lre_parse_escape(&p, 2);
        } else if (c == '>') {
            break;
        } else if (c >= 128) {
            c = unicode_from_utf8(p, UTF8_CHAR_LEN_MAX, &p);
            if (is_hi_surrogate(c)) {
                d = unicode_from_utf8(p, UTF8_CHAR_LEN_MAX, &p1);
                if (is_lo_surrogate(d)) {
                    c = from_surrogate(c, d);
                    p = p1;
                }
            }
        } else {
            p++;
        }
        if (c > 0x10FFFF)
            return -1;
        if (q == buf) {
            if (!lre_js_is_ident_first(c))
                return -1;
        } else {
            if (!lre_js_is_ident_next(c))
                return -1;
        }
        if ((q - buf + UTF8_CHAR_LEN_MAX + 1) > buf_size)
            return -1;
        if (c < 128) {
            *q++ = c;
        } else {
            q += unicode_to_utf8((uint8_t*)q, c);
        }
    }
    if (q == buf)
        return -1;
    *q = '\0';
    p++;
    *pp = p;
    return 0;
}

static int re_parse_captures(REParseState* s, int* phas_named_captures,
    const char* capture_name, BOOL emit_group_index)
{
    const uint8_t* p;
    int capture_index, n;
    char name[TMP_BUF_SIZE];

    capture_index = 1;
    n = 0;
    *phas_named_captures = 0;
    for (p = s->buf_start; p < s->buf_end; p++) {
        switch (*p) {
        case '(':
            if (p[1] == '?') {
                if (p[2] == '<' && p[3] != '=' && p[3] != '!') {
                    *phas_named_captures = 1;
                    if (capture_name) {
                        p += 3;
                        if (re_parse_group_name(name, sizeof(name), &p) == 0) {
                            if (!strcmp(name, capture_name)) {
                                if (emit_group_index)
                                    dbuf_putc(&s->byte_code, capture_index);
                                n++;
                            }
                        }
                    }
                    capture_index++;
                    if (capture_index >= CAPTURE_COUNT_MAX)
                        goto done;
                }
            } else {
                capture_index++;
                if (capture_index >= CAPTURE_COUNT_MAX)
                    goto done;
            }
            break;
        case '\\':
            p++;
            break;
        case '[':
            for (p += 1 + (*p == ']'); p < s->buf_end && *p != ']'; p++) {
                if (*p == '\\')
                    p++;
            }
            break;
        }
    }
done:
    if (capture_name) {
        return n;
    } else {
        return capture_index;
    }
}

static int re_count_captures(REParseState* s)
{
    if (s->total_capture_count < 0) {
        s->total_capture_count = re_parse_captures(s, &s->has_named_captures,
            NULL, FALSE);
    }
    return s->total_capture_count;
}

static BOOL re_has_named_captures(REParseState* s)
{
    if (s->has_named_captures < 0)
        re_count_captures(s);
    return s->has_named_captures;
}

static uint32_t re_name_hash(const char* name, int len)
{
    uint32_t h = 2166136261u;
    int i;
    for (i = 0; i < len; i++)
        h = (h ^ (uint8_t)name[i]) * 16777619u;
    return h;
}

static int re_group_name_taken(REParseState* s, const char* name, int scope)
{
    REDupName* e;
    REDupSet* set = s->dups;
    uint32_t h;
    int len = strlen(name);
    int i, mask;

    if (!set) {
        set = lre_realloc(s->opaque, NULL, sizeof(*set));
        if (!set)
            return re_parse_out_of_memory(s);
        set->tab_size = 64;
        set->count = 0;
        set->tab = lre_realloc(s->opaque, NULL, sizeof(*set->tab) * set->tab_size);
        if (!set->tab) {
            lre_realloc(s->opaque, set, 0);
            return re_parse_out_of_memory(s);
        }
        for (i = 0; i < set->tab_size; i++)
            set->tab[i] = NULL;
        s->dups = set;
    }
    h = re_name_hash(name, len);
    mask = set->tab_size - 1;
    for (e = set->tab[h & mask]; e; e = e->next) {
        if (e->hash == h && e->name_len == (uint32_t)len && !memcmp(e->name, name, len)) {
            if (e->scope_bits[scope >> 5] & (1u << (scope & 31)))
                return TRUE;
            e->scope_bits[scope >> 5] |= 1u << (scope & 31);
            return FALSE;
        }
    }
    if (set->count * 2 >= set->tab_size) {
        int nsize = set->tab_size * 2;
        REDupName** ntab = lre_realloc(s->opaque, NULL, sizeof(*ntab) * nsize);
        if (ntab) {
            for (i = 0; i < nsize; i++)
                ntab[i] = NULL;
            for (i = 0; i < set->tab_size; i++) {
                REDupName* n;
                for (e = set->tab[i]; e; e = n) {
                    n = e->next;
                    e->next = ntab[e->hash & (nsize - 1)];
                    ntab[e->hash & (nsize - 1)] = e;
                }
            }
            lre_realloc(s->opaque, set->tab, 0);
            set->tab = ntab;
            set->tab_size = nsize;
            mask = nsize - 1;
        }
    }
    e = lre_realloc(s->opaque, NULL, sizeof(*e) + (size_t)len + 1);
    if (!e)
        return re_parse_out_of_memory(s);
    e->hash = h;
    e->name_len = len;
    memset(e->scope_bits, 0, sizeof(e->scope_bits));
    e->scope_bits[scope >> 5] |= 1u << (scope & 31);
    memcpy(e->name, name, len + 1);
    e->next = set->tab[h & mask];
    set->tab[h & mask] = e;
    set->count++;
    return FALSE;
}

static void re_group_name_set_free(REParseState* s)
{
    REDupSet* set = s->dups;
    int i;
    if (!set)
        return;
    for (i = 0; i < set->tab_size; i++) {
        REDupName *e = set->tab[i], *n;
        while (e) {
            n = e->next;
            lre_realloc(s->opaque, e, 0);
            e = n;
        }
    }
    lre_realloc(s->opaque, set->tab, 0);
    lre_realloc(s->opaque, set, 0);
    s->dups = NULL;
}

static int re_name_index_add(RENameIndex* ix, const char* name, int name_len,
    int cap_idx, int gpos, void* opaque)
{
    RENameEntry* ne;
    uint8_t* na;
    if (ix->count >= ix->size) {
        int nsize = ix->size ? ix->size * 2 : 16;
        ne = lre_realloc(opaque, ix->entries, sizeof(*ne) * nsize);
        if (!ne)
            return -1;
        ix->entries = ne;
        ix->size = nsize;
    }
    if (ix->arena_len + name_len + 1 > ix->arena_size) {
        int nasize = ix->arena_size ? ix->arena_size : 256;
        while (nasize < ix->arena_len + name_len + 1)
            nasize *= 2;
        na = lre_realloc(opaque, ix->arena, nasize);
        if (!na)
            return -1;
        ix->arena = na;
        ix->arena_size = nasize;
    }
    memcpy(ix->arena + ix->arena_len, name, name_len);
    ix->arena[ix->arena_len + name_len] = '\0';
    ix->entries[ix->count].name_off = ix->arena_len;
    ix->entries[ix->count].name_len = name_len;
    ix->entries[ix->count].cap_idx = cap_idx;
    ix->entries[ix->count].gpos = gpos;
    ix->arena_len += name_len + 1;
    ix->count++;
    return 0;
}

typedef struct {
    const RENameIndex* ix;
} RENameSortArg;

static int re_name_entry_cmp(const void* pa, const void* pb, void* arg)
{
    const RENameIndex* ix = ((const RENameSortArg*)arg)->ix;
    uint32_t ia = *(const uint32_t*)pa, ib = *(const uint32_t*)pb;
    const RENameEntry* a = &ix->entries[ia];
    const RENameEntry* b = &ix->entries[ib];
    int alen = a->name_len, blen = b->name_len;
    int l = alen < blen ? alen : blen;
    int c = memcmp(ix->arena + a->name_off, ix->arena + b->name_off, l);
    if (c)
        return c;
    if (alen != blen)
        return alen - blen;
    return (ia > ib) - (ia < ib);
}

static int re_build_name_index(REParseState* s)
{
    const uint8_t* p;
    RENameIndex* ix;
    RENameSortArg sarg;
    int capture_index = 1, gpos = 0, i;
    char name[TMP_BUF_SIZE];

    ix = lre_realloc(s->opaque, NULL, sizeof(*ix));
    if (!ix)
        return -1;
    memset(ix, 0, sizeof(*ix));
    s->names = ix;
    for (p = s->buf_start; p < s->buf_end; p++) {
        switch (*p) {
        case '(':
            if (p[1] == '?') {
                if (p[2] == '<' && p[3] != '=' && p[3] != '!') {
                    const uint8_t* p1 = p + 3;
                    int nlen = 0;
                    if (re_parse_group_name(name, sizeof(name), &p1) == 0)
                        nlen = strlen(name);
                    gpos += nlen + 2;
                    if (nlen > 0 && re_name_index_add(ix, name, nlen, capture_index, gpos, s->opaque))
                        return -1;
                    capture_index++;
                    if (capture_index >= CAPTURE_COUNT_MAX)
                        goto done;
                }
            } else {
                gpos += 2;
                capture_index++;
                if (capture_index >= CAPTURE_COUNT_MAX)
                    goto done;
            }
            break;
        case '\\':
            p++;
            break;
        case '[':
            for (p += 1 + (*p == ']'); p < s->buf_end && *p != ']'; p++) {
                if (*p == '\\')
                    p++;
            }
            break;
        }
    }
done:
    ix->sorted = lre_realloc(s->opaque, NULL, sizeof(uint32_t) * (ix->count ? ix->count : 1));
    if (!ix->sorted)
        return -1;
    for (i = 0; i < ix->count; i++)
        ix->sorted[i] = i;
    sarg.ix = ix;
    rqsort(ix->sorted, ix->count, sizeof(uint32_t), re_name_entry_cmp, &sarg);
    return 0;
}

static void re_name_index_free(REParseState* s)
{
    RENameIndex* ix = s->names;
    if (!ix)
        return;
    lre_realloc(s->opaque, ix->entries, 0);
    lre_realloc(s->opaque, ix->arena, 0);
    lre_realloc(s->opaque, ix->sorted, 0);
    lre_realloc(s->opaque, ix, 0);
    s->names = NULL;
}

static int re_name_index_cmp(const RENameIndex* ix, uint32_t idx,
    const char* name, int name_len)
{
    const RENameEntry* e = &ix->entries[idx];
    int l = e->name_len < (uint32_t)name_len ? e->name_len : name_len;
    int c = memcmp(ix->arena + e->name_off, name, l);
    if (c)
        return c;
    return (int)e->name_len - name_len;
}

static int re_name_index_lookup(REParseState* s, const char* name, int name_len,
    BOOL emit, int known_size)
{
    RENameIndex* ix = s->names;
    int lo = 0, hi = ix->count, i, n = 0;

    while (lo < hi) {
        int mid = (lo + hi) / 2;
        if (re_name_index_cmp(ix, ix->sorted[mid], name, name_len) < 0)
            lo = mid + 1;
        else
            hi = mid;
    }
    for (i = lo; i < ix->count; i++) {
        const RENameEntry* e = &ix->entries[ix->sorted[i]];
        if (re_name_index_cmp(ix, ix->sorted[i], name, name_len) != 0)
            break;
        if (known_size >= 0 && (int)e->gpos > known_size)
            break;
        if (emit)
            dbuf_putc(&s->byte_code, e->cap_idx);
        n++;
    }
    return n;
}

static int re_parse_disjunction(REParseState* s, BOOL is_backward_dir);

static int re_parse_modifiers(REParseState* s, const uint8_t** pp)
{
    const uint8_t* p = *pp;
    int mask = 0;
    int val;

    for (;;) {
        if (*p == 'i') {
            val = LRE_FLAG_IGNORECASE;
        } else if (*p == 'm') {
            val = LRE_FLAG_MULTILINE;
        } else if (*p == 's') {
            val = LRE_FLAG_DOTALL;
        } else {
            break;
        }
        if (mask & val)
            return re_parse_error(s, "duplicate modifier: '%c'", *p);
        mask |= val;
        p++;
    }
    *pp = p;
    return mask;
}

static BOOL update_modifier(BOOL val, int add_mask, int remove_mask,
    int mask)
{
    if (add_mask & mask)
        val = TRUE;
    if (remove_mask & mask)
        val = FALSE;
    return val;
}

static int re_parse_term(REParseState* s, BOOL is_backward_dir)
{
    const uint8_t* p;
    int c, last_atom_start, quant_min, quant_max, last_capture_count;
    BOOL greedy, is_neg, is_backward_lookahead;
    REStringList cr_s, *cr = &cr_s;

    last_atom_start = -1;
    last_capture_count = 0;
    p = s->buf_ptr;
    c = *p;
    switch (c) {
    case '^':
        p++;
        re_emit_op(s, s->multi_line ? REOP_line_start_m : REOP_line_start);
        break;
    case '$':
        p++;
        re_emit_op(s, s->multi_line ? REOP_line_end_m : REOP_line_end);
        break;
    case '.':
        p++;
        last_atom_start = s->byte_code.size;
        last_capture_count = s->capture_count;
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        re_emit_op(s, s->dotall ? REOP_any : REOP_dot);
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        break;
    case '{':
        if (s->is_unicode) {
            return re_parse_error(s, "syntax error");
        } else if (!is_digit(p[1])) {
            goto parse_class_atom;
        } else {
            const uint8_t* p1 = p + 1;
            parse_digits(&p1, TRUE);
            if (*p1 == ',') {
                p1++;
                if (is_digit(*p1)) {
                    parse_digits(&p1, TRUE);
                }
            }
            if (*p1 != '}') {
                goto parse_class_atom;
            }
        }
        [[fallthrough]];
    case '*':
    case '+':
    case '?':
        return re_parse_error(s, "nothing to repeat");
    case '(':
        if (p[1] == '?') {
            if (p[2] == ':') {
                p += 3;
                last_atom_start = s->byte_code.size;
                last_capture_count = s->capture_count;
                s->buf_ptr = p;
                if (re_parse_disjunction(s, is_backward_dir))
                    return -1;
                p = s->buf_ptr;
                if (re_parse_expect(s, &p, ')'))
                    return -1;
            } else if (p[2] == 'i' || p[2] == 'm' || p[2] == 's' || p[2] == '-') {
                BOOL saved_ignore_case, saved_multi_line, saved_dotall;
                int add_mask, remove_mask;
                p += 2;
                remove_mask = 0;
                add_mask = re_parse_modifiers(s, &p);
                if (add_mask < 0)
                    return -1;
                if (*p == '-') {
                    p++;
                    remove_mask = re_parse_modifiers(s, &p);
                    if (remove_mask < 0)
                        return -1;
                }
                if ((add_mask == 0 && remove_mask == 0) || (add_mask & remove_mask) != 0) {
                    return re_parse_error(s, "invalid modifiers");
                }
                if (re_parse_expect(s, &p, ':'))
                    return -1;
                saved_ignore_case = s->ignore_case;
                saved_multi_line = s->multi_line;
                saved_dotall = s->dotall;
                s->ignore_case = update_modifier(s->ignore_case, add_mask, remove_mask, LRE_FLAG_IGNORECASE);
                s->multi_line = update_modifier(s->multi_line, add_mask, remove_mask, LRE_FLAG_MULTILINE);
                s->dotall = update_modifier(s->dotall, add_mask, remove_mask, LRE_FLAG_DOTALL);

                last_atom_start = s->byte_code.size;
                last_capture_count = s->capture_count;
                s->buf_ptr = p;
                if (re_parse_disjunction(s, is_backward_dir))
                    return -1;
                p = s->buf_ptr;
                if (re_parse_expect(s, &p, ')'))
                    return -1;
                s->ignore_case = saved_ignore_case;
                s->multi_line = saved_multi_line;
                s->dotall = saved_dotall;
            } else if ((p[2] == '=' || p[2] == '!')) {
                is_neg = (p[2] == '!');
                is_backward_lookahead = FALSE;
                p += 3;
                goto lookahead;
            } else if (p[2] == '<' && (p[3] == '=' || p[3] == '!')) {
                int pos;
                is_neg = (p[3] == '!');
                is_backward_lookahead = TRUE;
                p += 4;
            lookahead:
                if (!s->is_unicode && !is_backward_lookahead) {
                    last_atom_start = s->byte_code.size;
                    last_capture_count = s->capture_count;
                }
                pos = re_emit_op_u32(s, REOP_lookahead + is_neg, 0);
                s->buf_ptr = p;
                if (re_parse_disjunction(s, is_backward_lookahead))
                    return -1;
                p = s->buf_ptr;
                if (re_parse_expect(s, &p, ')'))
                    return -1;
                re_emit_op(s, REOP_lookahead_match + is_neg);
                if (dbuf_error(&s->byte_code))
                    return -1;
                put_u32(s->byte_code.buf + pos, s->byte_code.size - (pos + 4));
            } else if (p[2] == '<') {
                p += 3;
                if (re_parse_group_name(s->u.tmp_buf, sizeof(s->u.tmp_buf),
                        &p)) {
                    return re_parse_error(s, "invalid group name");
                }
                {
                    int taken = re_group_name_taken(s, s->u.tmp_buf,
                        s->group_name_scope);
                    if (taken < 0)
                        return -1;
                    if (taken > 0)
                        return re_parse_error(s, "duplicate group name");
                }
                dbuf_put(&s->group_names, (uint8_t*)s->u.tmp_buf,
                    strlen(s->u.tmp_buf) + 1);
                dbuf_putc(&s->group_names, s->group_name_scope);
                s->has_named_captures = 1;
                goto parse_capture;
            } else {
                return re_parse_error(s, "invalid group");
            }
        } else {
            int capture_index;
            p++;
            dbuf_putc(&s->group_names, 0);
            dbuf_putc(&s->group_names, 0);
        parse_capture:
            if (s->capture_count >= CAPTURE_COUNT_MAX)
                return re_parse_error(s, "too many captures");
            last_atom_start = s->byte_code.size;
            last_capture_count = s->capture_count;
            capture_index = s->capture_count++;
            re_emit_op_u8(s, REOP_save_start + is_backward_dir,
                capture_index);

            s->buf_ptr = p;
            if (re_parse_disjunction(s, is_backward_dir))
                return -1;
            p = s->buf_ptr;

            re_emit_op_u8(s, REOP_save_start + 1 - is_backward_dir,
                capture_index);

            if (re_parse_expect(s, &p, ')'))
                return -1;
        }
        break;
    case '\\':
        switch (p[1]) {
        case 'b':
        case 'B':
            if (p[1] != 'b') {
                re_emit_op(s, s->ignore_case && s->is_unicode ? REOP_not_word_boundary_i : REOP_not_word_boundary);
            } else {
                re_emit_op(s, s->ignore_case && s->is_unicode ? REOP_word_boundary_i : REOP_word_boundary);
            }
            p += 2;
            break;
        case 'k': {
            const uint8_t* p1;
            int n;
            BOOL is_forward;

            p1 = p;
            if (p1[2] != '<') {
                if (s->is_unicode || re_has_named_captures(s))
                    return re_parse_error(s, "expecting group name");
                else
                    goto parse_class_atom;
            }
            p1 += 3;
            if (re_parse_group_name(s->u.tmp_buf, sizeof(s->u.tmp_buf),
                    &p1)) {
                if (s->is_unicode || re_has_named_captures(s))
                    return re_parse_error(s, "invalid group name");
                else
                    goto parse_class_atom;
            }
            is_forward = FALSE;
            if (!s->names) {
                if (re_build_name_index(s))
                    return re_parse_out_of_memory(s);
            }
            n = re_name_index_lookup(s, s->u.tmp_buf, strlen(s->u.tmp_buf), FALSE,
                (int)s->group_names.size);
            if (n == 0) {
                n = re_name_index_lookup(s, s->u.tmp_buf, strlen(s->u.tmp_buf), FALSE, -1);
                if (n == 0) {
                    if (s->is_unicode || re_has_named_captures(s))
                        return re_parse_error(s, "group name not defined");
                    else
                        goto parse_class_atom;
                }
                is_forward = TRUE;
            }
            last_atom_start = s->byte_code.size;
            last_capture_count = s->capture_count;

            re_emit_op_u8(s, REOP_back_reference + 2 * is_backward_dir + s->ignore_case, n);
            if (is_forward) {
                re_name_index_lookup(s, s->u.tmp_buf, strlen(s->u.tmp_buf), TRUE, -1);
            } else {
                re_name_index_lookup(s, s->u.tmp_buf, strlen(s->u.tmp_buf), TRUE,
                    (int)s->group_names.size);
            }
            p = p1;
        } break;
        case '0':
            p += 2;
            c = 0;
            if (s->is_unicode) {
                if (is_digit(*p)) {
                    return re_parse_error(s, "invalid decimal escape in regular expression");
                }
            } else {
                if (*p >= '0' && *p <= '7') {
                    c = *p++ - '0';
                    if (*p >= '0' && *p <= '7') {
                        c = (c << 3) + *p++ - '0';
                    }
                }
            }
            goto normal_char;
        case '1':
        case '2':
        case '3':
        case '4':
        case '5':
        case '6':
        case '7':
        case '8':
        case '9': {
            const uint8_t* q = ++p;

            c = parse_digits(&p, FALSE);
            if (c < 0 || (c >= s->capture_count && c >= re_count_captures(s))) {
                if (!s->is_unicode) {
                    p = q;
                    if (*p <= '7') {
                        c = 0;
                        if (*p <= '3')
                            c = *p++ - '0';
                        if (*p >= '0' && *p <= '7') {
                            c = (c << 3) + *p++ - '0';
                            if (*p >= '0' && *p <= '7') {
                                c = (c << 3) + *p++ - '0';
                            }
                        }
                    } else {
                        c = *p++;
                    }
                    goto normal_char;
                }
                return re_parse_error(s, "back reference out of range in regular expression");
            }
            last_atom_start = s->byte_code.size;
            last_capture_count = s->capture_count;

            re_emit_op_u8(s, REOP_back_reference + 2 * is_backward_dir + s->ignore_case, 1);
            dbuf_putc(&s->byte_code, c);
        } break;
        default:
            goto parse_class_atom;
        }
        break;
    case '[':
        last_atom_start = s->byte_code.size;
        last_capture_count = s->capture_count;
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        if (re_parse_char_class(s, &p, is_backward_dir))
            return -1;
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        break;
    case ']':
    case '}':
        if (s->is_unicode)
            return re_parse_error(s, "syntax error");
        goto parse_class_atom;
    default:
    parse_class_atom:
        c = get_class_atom(s, cr, &p, FALSE);
        if ((int)c < 0)
            return -1;
    normal_char:
        last_atom_start = s->byte_code.size;
        last_capture_count = s->capture_count;
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        if (c >= CLASS_RANGE_BASE) {
            int ret = 0;
            if (c == (CLASS_RANGE_BASE + CHAR_RANGE_s)) {
                re_emit_op(s, REOP_space);
            } else if (c == (CLASS_RANGE_BASE + CHAR_RANGE_S)) {
                re_emit_op(s, REOP_not_space);
            } else {
                ret = re_emit_string_list(s, cr, is_backward_dir);
            }
            re_string_list_free(cr);
            if (ret)
                return -1;
        } else {
            if (s->ignore_case)
                c = lre_canonicalize_fast(c, s->is_unicode);
            re_emit_char(s, c);
        }
        if (is_backward_dir)
            re_emit_op(s, REOP_prev);
        break;
    }

    if (last_atom_start >= 0) {
        c = *p;
        switch (c) {
        case '*':
            p++;
            quant_min = 0;
            quant_max = INT32_MAX;
            goto quantifier;
        case '+':
            p++;
            quant_min = 1;
            quant_max = INT32_MAX;
            goto quantifier;
        case '?':
            p++;
            quant_min = 0;
            quant_max = 1;
            goto quantifier;
        case '{': {
            const uint8_t* p1 = p;
            if (!is_digit(p[1])) {
                if (s->is_unicode)
                    goto invalid_quant_count;
                break;
            }
            p++;
            quant_min = parse_digits(&p, TRUE);
            quant_max = quant_min;
            if (*p == ',') {
                p++;
                if (is_digit(*p)) {
                    quant_max = parse_digits(&p, TRUE);
                    if (quant_max < quant_min) {
                    invalid_quant_count:
                        return re_parse_error(s, "invalid repetition count");
                    }
                } else {
                    quant_max = INT32_MAX;
                }
            }
            if (*p != '}' && !s->is_unicode) {
                p = p1;
                break;
            }
            if (re_parse_expect(s, &p, '}'))
                return -1;
        }
        quantifier:
            greedy = TRUE;
            if (*p == '?') {
                p++;
                greedy = FALSE;
            }
            if (last_atom_start < 0) {
                return re_parse_error(s, "nothing to repeat");
            }
            {
                BOOL need_capture_init, add_zero_advance_check;
                int len, pos;

                add_zero_advance_check = re_need_check_adv_and_capture_init(&need_capture_init,
                    s->byte_code.buf + last_atom_start,
                    s->byte_code.size - last_atom_start);

                if (need_capture_init && last_capture_count != s->capture_count) {
                    if (dbuf_insert(&s->byte_code, last_atom_start, 3))
                        goto out_of_memory;
                    int wpos = last_atom_start;
                    s->byte_code.buf[wpos++] = REOP_save_reset;
                    s->byte_code.buf[wpos++] = last_capture_count;
                    s->byte_code.buf[wpos++] = s->capture_count - 1;
                }

                len = s->byte_code.size - last_atom_start;
                if (quant_min == 0) {
                    if (!need_capture_init && last_capture_count != s->capture_count) {
                        if (dbuf_insert(&s->byte_code, last_atom_start, 3))
                            goto out_of_memory;
                        s->byte_code.buf[last_atom_start++] = REOP_save_reset;
                        s->byte_code.buf[last_atom_start++] = last_capture_count;
                        s->byte_code.buf[last_atom_start++] = s->capture_count - 1;
                    }
                    if (quant_max == 0) {
                        s->byte_code.size = last_atom_start;
                    } else if (quant_max == 1 || quant_max == INT32_MAX) {
                        BOOL has_goto = (quant_max == INT32_MAX);
                        if (dbuf_insert(&s->byte_code, last_atom_start, 5 + add_zero_advance_check * 2))
                            goto out_of_memory;
                        s->byte_code.buf[last_atom_start] = REOP_split_goto_first + greedy;
                        put_u32(s->byte_code.buf + last_atom_start + 1,
                            len + 5 * has_goto + add_zero_advance_check * 2 * 2);
                        if (add_zero_advance_check) {
                            s->byte_code.buf[last_atom_start + 1 + 4] = REOP_set_char_pos;
                            s->byte_code.buf[last_atom_start + 1 + 4 + 1] = 0;
                            re_emit_op_u8(s, REOP_check_advance, 0);
                        }
                        if (has_goto)
                            re_emit_goto(s, REOP_goto, last_atom_start);
                    } else {
                        if (dbuf_insert(&s->byte_code, last_atom_start, 11 + add_zero_advance_check * 2))
                            goto out_of_memory;
                        pos = last_atom_start;
                        s->byte_code.buf[pos++] = REOP_split_goto_first + greedy;
                        put_u32(s->byte_code.buf + pos, 6 + add_zero_advance_check * 2 + len + 10);
                        pos += 4;

                        s->byte_code.buf[pos++] = REOP_set_i32;
                        s->byte_code.buf[pos++] = 0;
                        put_u32(s->byte_code.buf + pos, quant_max);
                        pos += 4;
                        last_atom_start = pos;
                        if (add_zero_advance_check) {
                            s->byte_code.buf[pos++] = REOP_set_char_pos;
                            s->byte_code.buf[pos++] = 0;
                        }
                        re_emit_goto_u8_u32(s, (add_zero_advance_check ? REOP_loop_check_adv_split_next_first : REOP_loop_split_next_first) - greedy, 0, quant_max, last_atom_start);
                    }
                } else if (quant_min == 1 && quant_max == INT32_MAX && !add_zero_advance_check) {
                    re_emit_goto(s, REOP_split_next_first - greedy,
                        last_atom_start);
                } else {
                    if (quant_min == quant_max)
                        add_zero_advance_check = FALSE;
                    if (dbuf_insert(&s->byte_code, last_atom_start, 6 + add_zero_advance_check * 2))
                        goto out_of_memory;
                    pos = last_atom_start;
                    s->byte_code.buf[pos++] = REOP_set_i32;
                    s->byte_code.buf[pos++] = 0;
                    put_u32(s->byte_code.buf + pos, quant_max);
                    pos += 4;
                    last_atom_start = pos;
                    if (add_zero_advance_check) {
                        s->byte_code.buf[pos++] = REOP_set_char_pos;
                        s->byte_code.buf[pos++] = 0;
                    }
                    if (quant_min == quant_max) {
                        re_emit_goto_u8(s, REOP_loop, 0, last_atom_start);
                    } else {
                        re_emit_goto_u8_u32(s, (add_zero_advance_check ? REOP_loop_check_adv_split_next_first : REOP_loop_split_next_first) - greedy, 0, quant_max - quant_min, last_atom_start);
                    }
                }
                last_atom_start = -1;
            }
            break;
        default:
            break;
        }
    }
    s->buf_ptr = p;
    return 0;
out_of_memory:
    return re_parse_out_of_memory(s);
}

static int re_parse_alternative(REParseState* s, BOOL is_backward_dir)
{
    const uint8_t* p;
    int ret = 0;
    size_t start, term_start, end;
    size_t* terms = NULL;
    size_t n_terms = 0, terms_cap = 0;

    start = s->byte_code.size;
    for (;;) {
        p = s->buf_ptr;
        if (p >= s->buf_end)
            break;
        if (*p == '|' || *p == ')')
            break;
        if (lre_check_timeout(s->opaque)) {
            re_parse_error(s, LRE_ERR_INTERRUPTED);
            ret = -1;
            goto done;
        }
        term_start = s->byte_code.size;
        ret = re_parse_term(s, is_backward_dir);
        if (ret)
            goto done;
        if (is_backward_dir) {
            if (n_terms >= terms_cap) {
                size_t ncap = terms_cap ? terms_cap * 2 : 16;
                size_t* nt = lre_realloc(s->opaque, terms, ncap * sizeof(*nt));
                if (!nt) {
                    ret = -1;
                    goto done;
                }
                terms = nt;
                terms_cap = ncap;
            }
            terms[n_terms++] = term_start;
        }
    }

    if (is_backward_dir && n_terms > 1) {
        uint8_t* tmp;
        size_t i, w, len;

        end = s->byte_code.size;
        len = end - start;
        tmp = lre_realloc(s->opaque, NULL, len);
        if (!tmp) {
            ret = -1;
            goto done;
        }
        memcpy(tmp, s->byte_code.buf + start, len);
        w = start;
        i = n_terms;
        while (i-- > 0) {
            size_t ts = terms[i];
            size_t te = (i + 1 < n_terms) ? terms[i + 1] : end;
            memcpy(s->byte_code.buf + w, tmp + (ts - start), te - ts);
            w += te - ts;
        }
        lre_realloc(s->opaque, tmp, 0);
    }
done:
    lre_realloc(s->opaque, terms, 0);
    return ret;
}

static int re_parse_disjunction(REParseState* s, BOOL is_backward_dir)
{
    int start, pos, n, i, splits_len;
    DynBuf alt_pos;

    if (lre_check_stack_overflow(s->opaque, 0))
        return re_parse_error(s, "stack overflow");

    dbuf_init2(&alt_pos, s->opaque, lre_realloc);
    start = s->byte_code.size;
    if (dbuf_put_u32(&alt_pos, 0))
        goto oom;
    if (re_parse_alternative(s, is_backward_dir))
        goto fail;
    while (*s->buf_ptr == '|') {
        s->buf_ptr++;

        pos = re_emit_op_u32(s, REOP_goto, 0);
        if (dbuf_put_u32(&alt_pos, s->byte_code.size - start))
            goto oom;

        s->group_name_scope++;

        if (re_parse_alternative(s, is_backward_dir))
            goto fail;

        re_patch_u32(s, pos, s->byte_code.size - (pos + 4));
        if (lre_check_timeout(s->opaque)) {
            re_parse_error(s, LRE_ERR_INTERRUPTED);
            goto fail;
        }
    }
    n = alt_pos.size / 4;
    if (n > 1) {
        splits_len = 5 * (n - 1);
        if (dbuf_insert(&s->byte_code, start, splits_len))
            goto oom;
        for (i = 1; i < n; i++) {
            int spos = start + 5 * (n - 1 - i);
            int target = get_u32(alt_pos.buf + i * 4) + splits_len;
            s->byte_code.buf[spos] = REOP_split_next_first;
            put_u32(s->byte_code.buf + spos + 1, target - (spos - start) - 5);
        }
    }
    dbuf_free(&alt_pos);
    return 0;
oom:
    dbuf_free(&alt_pos);
    return re_parse_out_of_memory(s);
fail:
    dbuf_free(&alt_pos);
    return -1;
}

static BOOL re_has_star_loop(const uint8_t* bc, int len);

static int compute_register_count(uint8_t* bc_buf, int bc_buf_len)
{
    int stack_size, stack_size_max, pos, opcode, len;
    uint32_t val;

    stack_size = 0;
    stack_size_max = 0;
    bc_buf += RE_HEADER_LEN;
    bc_buf_len -= RE_HEADER_LEN;
    pos = 0;
    while (pos < bc_buf_len) {
        opcode = bc_buf[pos];
        len = reopcode_info[opcode].size;
        assert(opcode < REOP_COUNT);
        assert((pos + len) <= bc_buf_len);
        switch (opcode) {
        case REOP_set_i32:
        case REOP_set_char_pos:
            bc_buf[pos + 1] = stack_size;
            stack_size++;
            if (stack_size > stack_size_max) {
                if (stack_size > REGISTER_COUNT_MAX)
                    return -1;
                stack_size_max = stack_size;
            }
            break;
        case REOP_check_advance:
        case REOP_loop:
        case REOP_loop_split_goto_first:
        case REOP_loop_split_next_first:
            assert(stack_size > 0);
            stack_size--;
            bc_buf[pos + 1] = stack_size;
            break;
        case REOP_loop_check_adv_split_goto_first:
        case REOP_loop_check_adv_split_next_first:
            assert(stack_size >= 2);
            stack_size -= 2;
            bc_buf[pos + 1] = stack_size;
            break;
        case REOP_range:
        case REOP_range_i:
            val = get_u16(bc_buf + pos + 1);
            len += val * 4;
            break;
        case REOP_range32:
        case REOP_range32_i:
            val = get_u16(bc_buf + pos + 1);
            len += val * 8;
            break;
        case REOP_back_reference:
        case REOP_back_reference_i:
        case REOP_backward_back_reference:
        case REOP_backward_back_reference_i:
            val = bc_buf[pos + 1];
            len += val;
            break;
        }
        pos += len;
    }
    return stack_size_max;
}

static void* lre_bytecode_realloc(void* opaque, void* ptr, size_t size)
{
    if (size > (INT32_MAX / 2)) {
        return NULL;
    } else {
        return lre_realloc(opaque, ptr, size);
    }
}

uint8_t* lre_compile(int* plen, char* error_msg, int error_msg_size,
    const char* buf, size_t buf_len, int re_flags,
    void* opaque)
{
    REParseState s_s, *s = &s_s;
    int register_count;
    BOOL is_sticky;

    memset(s, 0, sizeof(*s));
    s->opaque = opaque;
    s->buf_ptr = (const uint8_t*)buf;
    s->buf_end = s->buf_ptr + buf_len;
    s->buf_start = s->buf_ptr;
    s->re_flags = re_flags;
    s->is_unicode = ((re_flags & (LRE_FLAG_UNICODE | LRE_FLAG_UNICODE_SETS)) != 0);
    is_sticky = ((re_flags & LRE_FLAG_STICKY) != 0);
    s->ignore_case = ((re_flags & LRE_FLAG_IGNORECASE) != 0);
    s->multi_line = ((re_flags & LRE_FLAG_MULTILINE) != 0);
    s->dotall = ((re_flags & LRE_FLAG_DOTALL) != 0);
    s->unicode_sets = ((re_flags & LRE_FLAG_UNICODE_SETS) != 0);
    s->capture_count = 1;
    s->total_capture_count = -1;
    s->has_named_captures = -1;

    dbuf_init2(&s->byte_code, opaque, lre_bytecode_realloc);
    dbuf_init2(&s->group_names, opaque, lre_realloc);

    dbuf_put_u16(&s->byte_code, re_flags);
    dbuf_putc(&s->byte_code, 0);
    dbuf_putc(&s->byte_code, 0);
    dbuf_put_u32(&s->byte_code, 0);

    if (!is_sticky) {
        re_emit_op_u32(s, REOP_split_goto_first, 1 + 5);
        re_emit_op(s, REOP_any);
        re_emit_op_u32(s, REOP_goto, -(5 + 1 + 5));
    }
    re_emit_op_u8(s, REOP_save_start, 0);

    if (re_parse_disjunction(s, FALSE)) {
    error:
        dbuf_free(&s->byte_code);
        dbuf_free(&s->group_names);
        re_name_index_free(s);
        re_group_name_set_free(s);
        pstrcpy(error_msg, error_msg_size, s->u.error_msg);
        *plen = 0;
        return NULL;
    }

    re_emit_op_u8(s, REOP_save_end, 0);

    re_emit_op(s, REOP_match);

    if (*s->buf_ptr != '\0') {
        re_parse_error(s, "extraneous characters at the end");
        goto error;
    }

    if (dbuf_error(&s->byte_code)) {
        re_parse_out_of_memory(s);
        goto error;
    }

    register_count = compute_register_count(s->byte_code.buf, s->byte_code.size);
    if (register_count < 0) {
        re_parse_error(s, "too many imbricated quantifiers");
        goto error;
    }

    s->byte_code.buf[RE_HEADER_CAPTURE_COUNT] = s->capture_count;
    s->byte_code.buf[RE_HEADER_REGISTER_COUNT] = register_count;
    put_u32(s->byte_code.buf + RE_HEADER_BYTECODE_LEN,
        (s->byte_code.size - RE_HEADER_LEN) | (re_has_star_loop(s->byte_code.buf + RE_HEADER_LEN, s->byte_code.size - RE_HEADER_LEN) ? RE_BC_STAR_LOOPS : 0));

    if (s->group_names.size > (s->capture_count - 1) * LRE_GROUP_NAME_TRAILER_LEN) {
        dbuf_put(&s->byte_code, s->group_names.buf, s->group_names.size);
        put_u16(s->byte_code.buf + RE_HEADER_FLAGS,
            lre_get_flags(s->byte_code.buf) | LRE_FLAG_NAMED_GROUPS);
    }
    dbuf_free(&s->group_names);
    re_name_index_free(s);
    re_group_name_set_free(s);

#ifdef DUMP_REOP
    lre_dump_bytecode(s->byte_code.buf, s->byte_code.size);
#endif

    error_msg[0] = '\0';
    *plen = s->byte_code.size;
    return s->byte_code.buf;
}

static BOOL is_line_terminator(uint32_t c)
{
    return (c == '\n' || c == '\r' || c == CP_LS || c == CP_PS);
}

#define GET_CHAR(c, cptr, cbuf_end, cbuf_type)                \
    do {                                                      \
        if (cbuf_type == 0) {                                 \
            c = *cptr++;                                      \
        } else {                                              \
            const uint16_t* _p = (const uint16_t*)cptr;       \
            const uint16_t* _end = (const uint16_t*)cbuf_end; \
            c = *_p++;                                        \
            if (is_hi_surrogate(c) && cbuf_type == 2) {       \
                if (_p < _end && is_lo_surrogate(*_p)) {      \
                    c = from_surrogate(c, *_p++);             \
                }                                             \
            }                                                 \
            cptr = (const void*)_p;                           \
        }                                                     \
    } while (0)

#define PEEK_CHAR(c, cptr, cbuf_end, cbuf_type)               \
    do {                                                      \
        if (cbuf_type == 0) {                                 \
            c = cptr[0];                                      \
        } else {                                              \
            const uint16_t* _p = (const uint16_t*)cptr;       \
            const uint16_t* _end = (const uint16_t*)cbuf_end; \
            c = *_p++;                                        \
            if (is_hi_surrogate(c) && cbuf_type == 2) {       \
                if (_p < _end && is_lo_surrogate(*_p)) {      \
                    c = from_surrogate(c, *_p);               \
                }                                             \
            }                                                 \
        }                                                     \
    } while (0)

#define PEEK_PREV_CHAR(c, cptr, cbuf_start, cbuf_type)            \
    do {                                                          \
        if (cbuf_type == 0) {                                     \
            c = cptr[-1];                                         \
        } else {                                                  \
            const uint16_t* _p = (const uint16_t*)cptr - 1;       \
            const uint16_t* _start = (const uint16_t*)cbuf_start; \
            c = *_p;                                              \
            if (is_lo_surrogate(c) && cbuf_type == 2) {           \
                if (_p > _start && is_hi_surrogate(_p[-1])) {     \
                    c = from_surrogate(*--_p, c);                 \
                }                                                 \
            }                                                     \
        }                                                         \
    } while (0)

#define GET_PREV_CHAR(c, cptr, cbuf_start, cbuf_type)             \
    do {                                                          \
        if (cbuf_type == 0) {                                     \
            cptr--;                                               \
            c = cptr[0];                                          \
        } else {                                                  \
            const uint16_t* _p = (const uint16_t*)cptr - 1;       \
            const uint16_t* _start = (const uint16_t*)cbuf_start; \
            c = *_p;                                              \
            if (is_lo_surrogate(c) && cbuf_type == 2) {           \
                if (_p > _start && is_hi_surrogate(_p[-1])) {     \
                    c = from_surrogate(*--_p, c);                 \
                }                                                 \
            }                                                     \
            cptr = (const void*)_p;                               \
        }                                                         \
    } while (0)

#define PREV_CHAR(cptr, cbuf_start, cbuf_type)                    \
    do {                                                          \
        if (cbuf_type == 0) {                                     \
            cptr--;                                               \
        } else {                                                  \
            const uint16_t* _p = (const uint16_t*)cptr - 1;       \
            const uint16_t* _start = (const uint16_t*)cbuf_start; \
            if (is_lo_surrogate(*_p) && cbuf_type == 2) {         \
                if (_p > _start && is_hi_surrogate(_p[-1])) {     \
                    --_p;                                         \
                }                                                 \
            }                                                     \
            cptr = (const void*)_p;                               \
        }                                                         \
    } while (0)

typedef enum {
    RE_EXEC_STATE_SPLIT,
    RE_EXEC_STATE_LOOKAHEAD,
    RE_EXEC_STATE_NEGATIVE_LOOKAHEAD,
    RE_EXEC_STATE_STAR,
} REExecStateEnum;

#if INTPTR_MAX >= INT64_MAX
#define BP_TYPE_BITS 3
#else
#define BP_TYPE_BITS 2
#endif

typedef union {
    uint8_t* ptr;
    intptr_t val;
    struct {
        uintptr_t val : sizeof(uintptr_t) * 8 - BP_TYPE_BITS;
        uintptr_t type : BP_TYPE_BITS;
    } bp;
} StackElem;

typedef struct {
    const uint8_t* cbuf;
    const uint8_t* cbuf_end;
    int cbuf_type;
    int capture_count;
    int star_slot;
    BOOL star_loops;
    BOOL is_unicode;
    int interrupt_counter;
    void* opaque;
    uint64_t exec_steps;
    uint64_t step_limit;

    StackElem* stack_buf;
    size_t stack_size;
    StackElem static_stack_buf[32];
} REExecContext;

static int lre_poll_timeout(REExecContext* s)
{
    if (unlikely(--s->interrupt_counter <= 0)) {
        s->interrupt_counter = INTERRUPT_COUNTER_INIT;
        if (lre_check_timeout(s->opaque))
            return LRE_RET_TIMEOUT;
        s->exec_steps += INTERRUPT_COUNTER_INIT;
        if (s->step_limit != 0 && s->exec_steps > s->step_limit)
            return LRE_RET_TIMEOUT;
    }
    return 0;
}

static no_inline int stack_realloc(REExecContext* s, size_t n)
{
    StackElem* new_stack;
    size_t new_size;
#ifndef RE_STACK_GROW_SMALL
#define RE_STACK_GROW_SMALL 512
#endif
#ifndef RE_STACK_GROW_LARGE
#define RE_STACK_GROW_LARGE (1u << 20)
#endif
    if (s->stack_size < RE_STACK_GROW_SMALL)
        new_size = s->stack_size * 8;
    else if (s->stack_size < RE_STACK_GROW_LARGE)
        new_size = s->stack_size * 2;
    else
        new_size = s->stack_size + (s->stack_size >> 2);
    if (new_size < n)
        new_size = n;
    {
        size_t max_size = LRE_BACKTRACK_MAX_STACK_SIZE / sizeof(StackElem);
        if (new_size > max_size)
            new_size = max_size;
        if (new_size < n)
            return -1;
    }
    if (s->stack_buf == s->static_stack_buf) {
        new_stack = lre_realloc(s->opaque, NULL, new_size * sizeof(StackElem));
        if (!new_stack)
            return -1;
        memcpy(new_stack, s->stack_buf, s->stack_size * sizeof(StackElem));
    } else {
        new_stack = lre_realloc(s->opaque, s->stack_buf, new_size * sizeof(StackElem));
        if (!new_stack)
            return -1;
    }
    s->stack_size = new_size;
    s->stack_buf = new_stack;
    return 0;
}

static force_inline int re_star_body_len(const uint8_t* b)
{
    switch (b[0]) {
    case REOP_char:
    case REOP_char_i:
        return 3;
    case REOP_char32:
    case REOP_char32_i:
        return 5;
    case REOP_dot:
    case REOP_any:
    case REOP_space:
    case REOP_not_space:
        return 1;
    case REOP_range:
    case REOP_range_i:
        return 3 + get_u16(b + 1) * 4;
    case REOP_range32:
    case REOP_range32_i:
        return 3 + get_u16(b + 1) * 8;
    default:
        return 0;
    }
}

static force_inline BOOL re_star_in_ranges(const uint8_t* t, int n, int w, uint32_t c)
{
    int lo = 0, hi = n - 1;
    if (c < (w == 4 ? get_u16(t) : get_u32(t)) || c > (w == 4 ? get_u16(t + hi * 4 + 2) : get_u32(t + hi * 8 + 4)))
        return FALSE;
    while (lo <= hi) {
        int m = (lo + hi) >> 1;
        uint32_t a = w == 4 ? get_u16(t + m * 4) : get_u32(t + m * 8);
        uint32_t z = w == 4 ? get_u16(t + m * 4 + 2) : get_u32(t + m * 8 + 4);
        if (c < a)
            hi = m - 1;
        else if (c > z)
            lo = m + 1;
        else
            return TRUE;
    }
    return FALSE;
}

static force_inline const uint8_t* re_star_one(const REExecContext* s, const uint8_t* b, const uint8_t* cptr)
{
    const uint8_t* cbuf_end = s->cbuf_end;
    int cbuf_type = s->cbuf_type;
    uint32_t c;
    int n;

    if (cptr >= cbuf_end)
        return NULL;
    GET_CHAR(c, cptr, cbuf_end, cbuf_type);
    switch (b[0]) {
    case REOP_char:
        return c == get_u16(b + 1) ? cptr : NULL;
    case REOP_char_i:
        return lre_canonicalize_fast(c, s->is_unicode) == get_u16(b + 1) ? cptr : NULL;
    case REOP_char32:
        return c == get_u32(b + 1) ? cptr : NULL;
    case REOP_char32_i:
        return lre_canonicalize_fast(c, s->is_unicode) == get_u32(b + 1) ? cptr : NULL;
    case REOP_dot:
        return is_line_terminator(c) ? NULL : cptr;
    case REOP_any:
        return cptr;
    case REOP_space:
        return lre_is_space(c) ? cptr : NULL;
    case REOP_not_space:
        return lre_is_space(c) ? NULL : cptr;
    case REOP_range:
    case REOP_range_i:
        n = get_u16(b + 1);
        if (b[0] == REOP_range_i)
            c = lre_canonicalize_fast(c, s->is_unicode);
        if (c >= 0xffff && get_u16(b + 3 + (n - 1) * 4 + 2) == 0xffff)
            return cptr;
        return re_star_in_ranges(b + 3, n, 4, c) ? cptr : NULL;
    default:
        n = get_u16(b + 1);
        if (b[0] == REOP_range32_i)
            c = lre_canonicalize_fast(c, s->is_unicode);
        return re_star_in_ranges(b + 3, n, 8, c) ? cptr : NULL;
    }
}

static force_inline const uint8_t* re_star_run(REExecContext* s, const uint8_t* body, const uint8_t* cptr, BOOL poll)
{
    if (likely(s->cbuf_type == 0)) {
        const uint8_t* end = s->cbuf_end;
        uint8_t op = body[0];
        if (op == REOP_any) {
            if (!poll)
                return end;
            while (cptr < end) {
                size_t rem = (size_t)(end - cptr);
                size_t budget = s->interrupt_counter > 0 ? (size_t)s->interrupt_counter : 1u;
                size_t step = rem < budget ? rem : budget;
                cptr += step;
                s->interrupt_counter -= (int)step;
                if (s->interrupt_counter <= 0) {
                    s->interrupt_counter = 1;
                    if (lre_poll_timeout(s))
                        return NULL;
                }
            }
            return cptr;
        }
        if (op == REOP_dot) {
            while (cptr < end) {
                const uint8_t* start = cptr;
                const uint8_t* lim = end;
                if (poll) {
                    size_t budget = s->interrupt_counter > 0 ? (size_t)s->interrupt_counter : 1u;
                    if ((size_t)(lim - cptr) > budget)
                        lim = cptr + budget;
                }
                while (cptr < lim && *cptr != '\n' && *cptr != '\r')
                    cptr++;
                if (poll) {
                    s->interrupt_counter -= (int)(cptr - start);
                    if (cptr == lim && cptr < end && s->interrupt_counter <= 0) {
                        s->interrupt_counter = 1;
                        if (lre_poll_timeout(s))
                            return NULL;
                        continue;
                    }
                }
                break;
            }
            return cptr;
        }
        if (op == REOP_range || op == REOP_range_i) {
            int n = get_u16(body + 1);
            if (n >= 1 && n <= 4) {
                const uint8_t* t = body + 3;
                uint32_t a0 = get_u16(t), z0 = get_u16(t + 2);
                uint32_t a1 = n > 1 ? get_u16(t + 4) : 0xfffffffeu, z1 = n > 1 ? get_u16(t + 6) : 0xfffffffeu;
                uint32_t a2 = n > 2 ? get_u16(t + 8) : 0xfffffffeu, z2 = n > 2 ? get_u16(t + 10) : 0xfffffffeu;
                uint32_t a3 = n > 3 ? get_u16(t + 12) : 0xfffffffeu, z3 = n > 3 ? get_u16(t + 14) : 0xfffffffeu;
                BOOL ic = (op == REOP_range_i);
                BOOL is_u = s->is_unicode;
                while (cptr < end) {
                    const uint8_t* start = cptr;
                    const uint8_t* lim = end;
                    if (poll) {
                        size_t budget = s->interrupt_counter > 0 ? (size_t)s->interrupt_counter : 1u;
                        if ((size_t)(lim - cptr) > budget)
                            lim = cptr + budget;
                    }
                    if (!ic) {
                        if (n == 1) {
                            while (cptr < lim && (uint32_t)(*cptr - a0) <= (z0 - a0))
                                cptr++;
                        } else if (n == 2) {
                            while (cptr < lim) {
                                uint32_t c = *cptr;
                                if ((uint32_t)(c - a0) <= (z0 - a0) || (uint32_t)(c - a1) <= (z1 - a1))
                                    cptr++;
                                else
                                    break;
                            }
                        } else {
                            while (cptr < lim) {
                                uint32_t c = *cptr;
                                if ((uint32_t)(c - a0) <= (z0 - a0)
                                    || (uint32_t)(c - a1) <= (z1 - a1)
                                    || (uint32_t)(c - a2) <= (z2 - a2)
                                    || (uint32_t)(c - a3) <= (z3 - a3))
                                    cptr++;
                                else
                                    break;
                            }
                        }
                    } else {
                        while (cptr < lim) {
                            uint32_t c = lre_canonicalize_fast(*cptr, is_u);
                            if ((uint32_t)(c - a0) <= (z0 - a0)
                                || (uint32_t)(c - a1) <= (z1 - a1)
                                || (uint32_t)(c - a2) <= (z2 - a2)
                                || (uint32_t)(c - a3) <= (z3 - a3))
                                cptr++;
                            else
                                break;
                        }
                    }
                    if (poll) {
                        s->interrupt_counter -= (int)(cptr - start);
                        if (cptr == lim && cptr < end && s->interrupt_counter <= 0) {
                            s->interrupt_counter = 1;
                            if (lre_poll_timeout(s))
                                return NULL;
                            continue;
                        }
                    }
                    break;
                }
                return cptr;
            }
        }
        if (op == REOP_space || op == REOP_not_space) {
            BOOL want = (op == REOP_space);
            while (cptr < end) {
                const uint8_t* start = cptr;
                const uint8_t* lim = end;
                if (poll) {
                    size_t budget = s->interrupt_counter > 0 ? (size_t)s->interrupt_counter : 1u;
                    if ((size_t)(lim - cptr) > budget)
                        lim = cptr + budget;
                }
                while (cptr < lim && (lre_is_space(*cptr) != 0) == want)
                    cptr++;
                if (poll) {
                    s->interrupt_counter -= (int)(cptr - start);
                    if (cptr == lim && cptr < end && s->interrupt_counter <= 0) {
                        s->interrupt_counter = 1;
                        if (lre_poll_timeout(s))
                            return NULL;
                        continue;
                    }
                }
                break;
            }
            return cptr;
        }
    }
    const uint8_t* q;
    while ((q = re_star_one(s, body, cptr)) != NULL) {
        cptr = q;
        if (poll && lre_poll_timeout(s))
            return NULL;
    }
    return cptr;
}

static BOOL re_has_star_loop(const uint8_t* bc, int len)
{
    int pos = 0, n, op;
    while (pos < len) {
        op = bc[pos];
        n = reopcode_info[op].size;
        if (op == REOP_range || op == REOP_range_i)
            n += get_u16(bc + pos + 1) * 4;
        else if (op == REOP_range32 || op == REOP_range32_i)
            n += get_u16(bc + pos + 1) * 8;
        else if (op == REOP_back_reference || op == REOP_back_reference_i || op == REOP_backward_back_reference || op == REOP_backward_back_reference_i)
            n += bc[pos + 1];
        if (op == REOP_split_next_first || op == REOP_split_goto_first) {
            int val = (int)get_u32(bc + pos + 1);
            int body = op == REOP_split_next_first ? pos + 5 : pos + 5 + val;
            int bl = body >= 0 && body < len ? re_star_body_len(bc + body) : 0;
            if (bl && op == REOP_split_next_first && val == bl + 5 && body + bl + 5 <= len && bc[body + bl] == REOP_goto && (int)get_u32(bc + body + bl + 1) == -(val + 5))
                return TRUE;
            if (bl && op == REOP_split_goto_first && val < 0 && body + bl == pos)
                return TRUE;
        }
        pos += n;
    }
    return FALSE;
}

static force_inline intptr_t lre_exec_backtrack_t(REExecContext* s, uint8_t** capture,
    const uint8_t* pc, const uint8_t* cptr, const BOOL star)
{
    int opcode;
    int cbuf_type;
    uint32_t val, c, idx;
    const uint8_t* cbuf_end;
    StackElem *sp, *bp, *stack_end;
#ifdef DUMP_EXEC
    const uint8_t* pc_start = pc;
#endif
    cbuf_type = s->cbuf_type;
    cbuf_end = s->cbuf_end;

    sp = s->stack_buf;
    bp = s->stack_buf;
    stack_end = s->stack_buf + s->stack_size;

#define CHECK_STACK_SPACE(n)                           \
    if (unlikely((stack_end - sp) < (n))) {            \
        size_t saved_sp = sp - s->stack_buf;           \
        size_t saved_bp = bp - s->stack_buf;           \
        if (stack_realloc(s, sp - s->stack_buf + (n))) \
            return LRE_RET_MEMORY_ERROR;               \
        stack_end = s->stack_buf + s->stack_size;      \
        sp = s->stack_buf + saved_sp;                  \
        bp = s->stack_buf + saved_bp;                  \
    }

#define SAVE_CAPTURE(idx, value)  \
    {                             \
        CHECK_STACK_SPACE(2);     \
        sp[0].val = idx;          \
        sp[1].ptr = capture[idx]; \
        sp += 2;                  \
        capture[idx] = (value);   \
    }

#define SAVE_CAPTURE_CHECK(idx, value)         \
    {                                          \
        if (sp == bp || sp[-2].val != (idx)) { \
            CHECK_STACK_SPACE(2);              \
            sp[0].val = (idx);                 \
            sp[1].ptr = capture[idx];          \
            sp += 2;                           \
        }                                      \
        capture[idx] = (value);                \
    }

#ifdef DUMP_EXEC
    printf("%5s %5s %5s %5s %s\n", "PC", "CP", "BP", "SP", "OPCODE");
#endif
    for (;;) {
        opcode = *pc++;
#ifdef DUMP_EXEC
        printf("%5ld %5ld %5ld %5ld %s\n",
            pc - 1 - pc_start,
            cbuf_type == 0 ? cptr - s->cbuf : (cptr - s->cbuf) / 2,
            bp - s->stack_buf,
            sp - s->stack_buf,
            reopcode_info[opcode].name);
#endif
        switch (opcode) {
        case REOP_match:
            return 1;
        no_match:
            for (;;) {
                REExecStateEnum type;
                if (bp == s->stack_buf)
                    return 0;
                while (sp > bp) {
                    capture[sp[-2].val] = sp[-1].ptr;
                    sp -= 2;
                }

                pc = sp[-3].ptr;
                cptr = sp[-2].ptr;
                type = sp[-1].bp.type;
                bp = s->stack_buf + sp[-1].bp.val;
                sp -= 3;
                if (star && type == RE_EXEC_STATE_STAR) {
                    const uint8_t* st = capture[s->star_slot];
                    if (cptr > st) {
                        const uint8_t* q = cptr;
                        PREV_CHAR(q, st, cbuf_type);
                        sp[0].ptr = DYN_UNCONST(pc);
                        sp[1].ptr = DYN_UNCONST(q);
                        sp[2].bp.val = bp - s->stack_buf;
                        sp[2].bp.type = RE_EXEC_STATE_STAR;
                        sp += 3;
                        bp = sp;
                    }
                }
                if (type != RE_EXEC_STATE_LOOKAHEAD)
                    break;
            }
            if (lre_poll_timeout(s))
                return LRE_RET_TIMEOUT;
            break;
        case REOP_lookahead_match: {
            StackElem *sp1, *sp_top, *next_sp;
            REExecStateEnum type;

            sp_top = sp;
            for (;;) {
                sp1 = sp;
                sp = bp;
                pc = sp[-3].ptr;
                cptr = sp[-2].ptr;
                type = sp[-1].bp.type;
                bp = s->stack_buf + sp[-1].bp.val;
                sp[-1].ptr = (void*)sp1;
                sp -= 3;
                if (type == RE_EXEC_STATE_LOOKAHEAD)
                    break;
            }
            if (sp != s->stack_buf) {
                sp1 = sp;
                while (sp1 < sp_top) {
                    next_sp = (void*)sp1[2].ptr;
                    sp1 += 3;
                    while (sp1 < next_sp)
                        *sp++ = *sp1++;
                }
            }
        } break;
        case REOP_negative_lookahead_match:
            for (;;) {
                REExecStateEnum type;
                type = bp[-1].bp.type;
                while (sp > bp) {
                    capture[sp[-2].val] = sp[-1].ptr;
                    sp -= 2;
                }
                pc = sp[-3].ptr;
                cptr = sp[-2].ptr;
                type = sp[-1].bp.type;
                bp = s->stack_buf + sp[-1].bp.val;
                sp -= 3;
                if (type == RE_EXEC_STATE_NEGATIVE_LOOKAHEAD)
                    break;
            }
            goto no_match;
        case REOP_char32:
        case REOP_char32_i:
            val = get_u32(pc);
            pc += 4;
            goto test_char;
        case REOP_char:
        case REOP_char_i:
            val = get_u16(pc);
            pc += 2;
        test_char:
            if (cptr >= cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (opcode == REOP_char_i || opcode == REOP_char32_i) {
                c = lre_canonicalize_fast(c, s->is_unicode);
            }
            if (val != c)
                goto no_match;
            break;
        case REOP_split_goto_first:
        case REOP_split_next_first: {
            const uint8_t *pc1, *body, *cont;

            val = get_u32(pc);
            pc += 4;
            if (star) {
                if (opcode == REOP_split_next_first) {
                    body = pc;
                    cont = pc + (int)val;
                    if ((int)get_u32(cont - 4) == -(int)val - 5 && cont[-5] == REOP_goto && body + re_star_body_len(body) == cont - 5)
                        goto star_run;
                } else if ((int)val < 0) {
                    body = pc + (int)val;
                    cont = pc;
                    if (body + re_star_body_len(body) == pc - 5)
                        goto star_run;
                }
            }
            if (opcode == REOP_split_next_first) {
                pc1 = pc + (int)val;
            } else {
                pc1 = pc;
                pc = pc + (int)val;
            }
            CHECK_STACK_SPACE(3);
            sp[0].ptr = DYN_UNCONST(pc1);
            sp[1].ptr = DYN_UNCONST(cptr);
            sp[2].bp.val = bp - s->stack_buf;
            sp[2].bp.type = RE_EXEC_STATE_SPLIT;
            sp += 3;
            bp = sp;
            break;
        star_run: {
            const uint8_t *start = cptr, *e, *q;
            e = re_star_run(s, body, cptr, opcode == REOP_split_next_first || s->step_limit != 0);
            if (!e)
                return LRE_RET_TIMEOUT;
            pc = cont;
            if (e != start) {
                q = e;
                PREV_CHAR(q, start, cbuf_type);
                SAVE_CAPTURE(s->star_slot, DYN_UNCONST(start));
                CHECK_STACK_SPACE(3);
                sp[0].ptr = DYN_UNCONST(cont);
                sp[1].ptr = DYN_UNCONST(q);
                sp[2].bp.val = bp - s->stack_buf;
                sp[2].bp.type = RE_EXEC_STATE_STAR;
                sp += 3;
                bp = sp;
            }
            cptr = e;
        }
        } break;
        case REOP_lookahead:
        case REOP_negative_lookahead:
            val = get_u32(pc);
            pc += 4;
            CHECK_STACK_SPACE(3);
            sp[0].ptr = DYN_UNCONST(pc + (int)val);
            sp[1].ptr = DYN_UNCONST(cptr);
            sp[2].bp.val = bp - s->stack_buf;
            sp[2].bp.type = RE_EXEC_STATE_LOOKAHEAD + opcode - REOP_lookahead;
            sp += 3;
            bp = sp;
            break;
        case REOP_goto:
            val = get_u32(pc);
            pc += 4 + (int)val;
            if (lre_poll_timeout(s))
                return LRE_RET_TIMEOUT;
            break;
        case REOP_line_start:
        case REOP_line_start_m:
            if (cptr == s->cbuf)
                break;
            if (opcode == REOP_line_start)
                goto no_match;
            PEEK_PREV_CHAR(c, cptr, s->cbuf, cbuf_type);
            if (!is_line_terminator(c))
                goto no_match;
            break;
        case REOP_line_end:
        case REOP_line_end_m:
            if (cptr == cbuf_end)
                break;
            if (opcode == REOP_line_end)
                goto no_match;
            PEEK_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (!is_line_terminator(c))
                goto no_match;
            break;
        case REOP_dot:
            if (cptr == cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (is_line_terminator(c))
                goto no_match;
            break;
        case REOP_any:
            if (cptr == cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            break;
        case REOP_space:
            if (cptr == cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (!lre_is_space(c))
                goto no_match;
            break;
        case REOP_not_space:
            if (cptr == cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (lre_is_space(c))
                goto no_match;
            break;
        case REOP_save_start:
        case REOP_save_end:
            val = *pc++;
            assert(val < s->capture_count);
            idx = 2 * val + opcode - REOP_save_start;
            SAVE_CAPTURE(idx, DYN_UNCONST(cptr));
            break;
        case REOP_save_reset: {
            uint32_t val2;
            val = pc[0];
            val2 = pc[1];
            pc += 2;
            assert(val2 < s->capture_count);
            CHECK_STACK_SPACE(2 * (val2 - val + 1));
            while (val <= val2) {
                idx = 2 * val;
                SAVE_CAPTURE(idx, NULL);
                idx = 2 * val + 1;
                SAVE_CAPTURE(idx, NULL);
                val++;
            }
        } break;
        case REOP_set_i32:
            idx = 2 * s->capture_count + pc[0];
            val = get_u32(pc + 1);
            pc += 5;
            SAVE_CAPTURE_CHECK(idx, (void*)(uintptr_t)val);
            break;
        case REOP_loop: {
            uint32_t val2;
            idx = 2 * s->capture_count + pc[0];
            val = get_u32(pc + 1);
            pc += 5;

            val2 = (uintptr_t)capture[idx] - 1;
            SAVE_CAPTURE_CHECK(idx, (void*)(uintptr_t)val2);
            if (val2 != 0) {
                pc += (int)val;
                if (lre_poll_timeout(s))
                    return LRE_RET_TIMEOUT;
            }
        } break;
        case REOP_loop_split_goto_first:
        case REOP_loop_split_next_first:
        case REOP_loop_check_adv_split_goto_first:
        case REOP_loop_check_adv_split_next_first: {
            const uint8_t* pc1;
            uint32_t val2, limit;
            idx = 2 * s->capture_count + pc[0];
            limit = get_u32(pc + 1);
            val = get_u32(pc + 5);
            pc += 9;

            val2 = (uintptr_t)capture[idx] - 1;
            SAVE_CAPTURE_CHECK(idx, (void*)(uintptr_t)val2);

            if (val2 > limit) {
                pc += (int)val;
                if (lre_poll_timeout(s))
                    return LRE_RET_TIMEOUT;
            } else {
                if ((opcode == REOP_loop_check_adv_split_goto_first || opcode == REOP_loop_check_adv_split_next_first) && capture[idx + 1] == cptr && val2 != limit) {
                    goto no_match;
                }

                if (val2 != 0) {
                    if (opcode == REOP_loop_split_next_first || opcode == REOP_loop_check_adv_split_next_first) {
                        pc1 = pc + (int)val;
                    } else {
                        pc1 = pc;
                        pc = pc + (int)val;
                    }
                    CHECK_STACK_SPACE(3);
                    sp[0].ptr = DYN_UNCONST(pc1);
                    sp[1].ptr = DYN_UNCONST(cptr);
                    sp[2].bp.val = bp - s->stack_buf;
                    sp[2].bp.type = RE_EXEC_STATE_SPLIT;
                    sp += 3;
                    bp = sp;
                }
            }
        } break;
        case REOP_set_char_pos:
            idx = 2 * s->capture_count + pc[0];
            pc++;
            SAVE_CAPTURE_CHECK(idx, DYN_UNCONST(cptr));
            break;
        case REOP_check_advance:
            idx = 2 * s->capture_count + pc[0];
            pc++;
            if (capture[idx] == cptr)
                goto no_match;
            break;
        case REOP_word_boundary:
        case REOP_word_boundary_i:
        case REOP_not_word_boundary:
        case REOP_not_word_boundary_i: {
            BOOL v1, v2;
            int ignore_case = (opcode == REOP_word_boundary_i || opcode == REOP_not_word_boundary_i);
            BOOL is_boundary = (opcode == REOP_word_boundary || opcode == REOP_word_boundary_i);
            if (cptr == s->cbuf) {
                v1 = FALSE;
            } else {
                PEEK_PREV_CHAR(c, cptr, s->cbuf, cbuf_type);
                if (c < 256) {
                    v1 = (lre_is_word_byte(c) != 0);
                } else {
                    v1 = ignore_case && (c == 0x017f || c == 0x212a);
                }
            }
            if (cptr >= cbuf_end) {
                v2 = FALSE;
            } else {
                PEEK_CHAR(c, cptr, cbuf_end, cbuf_type);
                if (c < 256) {
                    v2 = (lre_is_word_byte(c) != 0);
                } else {
                    v2 = ignore_case && (c == 0x017f || c == 0x212a);
                }
            }
            if (v1 ^ v2 ^ is_boundary)
                goto no_match;
        } break;
        case REOP_back_reference:
#ifndef RE_BACKREF_MEMCMP_MIN
#define RE_BACKREF_MEMCMP_MIN 16
#endif
#if !defined(CONFIG_REGEXP_BACKREF_MEMCMP) || CONFIG_REGEXP_BACKREF_MEMCMP
            if (cbuf_type != 2) {
                const uint8_t *b_start, *b_end, *b_pc = pc;
                int b_i, b_n = *pc++;
                pc += b_n;
                for (b_i = 0; b_i < b_n; b_i++) {
                    uint32_t b_val = b_pc[1 + b_i];
                    if (b_val >= s->capture_count)
                        goto no_match;
                    b_start = capture[2 * b_val];
                    b_end = capture[2 * b_val + 1];
                    if (b_start && b_end) {
                        size_t b_len = b_end - b_start;
                        if (b_len > (size_t)(cbuf_end - cptr))
                            goto no_match;
                        if (b_len < RE_BACKREF_MEMCMP_MIN) {
                            size_t b_k;
                            for (b_k = 0; b_k < b_len; b_k++)
                                if (cptr[b_k] != b_start[b_k])
                                    goto no_match;
                        } else if (memcmp(cptr, b_start, b_len) != 0) {
                            goto no_match;
                        }
                        cptr += b_len;
                        break;
                    }
                }
                break;
            }
            goto backref_general;
#endif
        case REOP_back_reference_i:
        case REOP_backward_back_reference:
        case REOP_backward_back_reference_i:
        backref_general:
            {
                const uint8_t *cptr1, *cptr1_end, *cptr1_start;
                const uint8_t* pc1;
                uint32_t c1, c2;
                int i, n;

                n = *pc++;
                pc1 = pc;
                pc += n;

                for (i = 0; i < n; i++) {
                    val = pc1[i];
                    if (val >= s->capture_count)
                        goto no_match;
                    cptr1_start = capture[2 * val];
                    cptr1_end = capture[2 * val + 1];
                    if (cptr1_start && cptr1_end) {
                        if (opcode == REOP_back_reference || opcode == REOP_back_reference_i) {
                            cptr1 = cptr1_start;
                            while (cptr1 < cptr1_end) {
                                if (cptr >= cbuf_end)
                                    goto no_match;
                                GET_CHAR(c1, cptr1, cptr1_end, cbuf_type);
                                GET_CHAR(c2, cptr, cbuf_end, cbuf_type);
                                if (opcode == REOP_back_reference_i) {
                                    c1 = lre_canonicalize_fast(c1, s->is_unicode);
                                    c2 = lre_canonicalize_fast(c2, s->is_unicode);
                                }
                                if (c1 != c2)
                                    goto no_match;
                            }
                        } else {
                            cptr1 = cptr1_end;
                            while (cptr1 > cptr1_start) {
                                if (cptr == s->cbuf)
                                    goto no_match;
                                GET_PREV_CHAR(c1, cptr1, cptr1_start, cbuf_type);
                                GET_PREV_CHAR(c2, cptr, s->cbuf, cbuf_type);
                                if (opcode == REOP_backward_back_reference_i) {
                                    c1 = lre_canonicalize_fast(c1, s->is_unicode);
                                    c2 = lre_canonicalize_fast(c2, s->is_unicode);
                                }
                                if (c1 != c2)
                                    goto no_match;
                            }
                        }
                        break;
                    }
                }
            }
            break;
        case REOP_range:
        case REOP_range_i: {
            int n;
            uint32_t low, high, idx_min, idx_max, ridx;

            n = get_u16(pc);
            pc += 2;
            if (cptr >= cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (opcode == REOP_range_i) {
                c = lre_canonicalize_fast(c, s->is_unicode);
            }
            idx_min = 0;
            low = get_u16(pc + 0 * 4);
            if (c < low)
                goto no_match;
            idx_max = n - 1;
            high = get_u16(pc + idx_max * 4 + 2);
            if (unlikely(c >= 0xffff) && high == 0xffff)
                goto range_match;
            if (c > high)
                goto no_match;
            if (n == 1)
                goto range_match;
            while (idx_min <= idx_max) {
                ridx = (idx_min + idx_max) / 2;
                low = get_u16(pc + ridx * 4);
                high = get_u16(pc + ridx * 4 + 2);
                if (c < low)
                    idx_max = ridx - 1;
                else if (c > high)
                    idx_min = ridx + 1;
                else
                    goto range_match;
            }
            goto no_match;
        range_match:
            pc += 4 * n;
        } break;
        case REOP_range32:
        case REOP_range32_i: {
            int n;
            uint32_t low, high, idx_min, idx_max, ridx;

            n = get_u16(pc);
            pc += 2;
            if (cptr >= cbuf_end)
                goto no_match;
            GET_CHAR(c, cptr, cbuf_end, cbuf_type);
            if (opcode == REOP_range32_i) {
                c = lre_canonicalize_fast(c, s->is_unicode);
            }
            idx_min = 0;
            low = get_u32(pc + 0 * 8);
            if (c < low)
                goto no_match;
            idx_max = n - 1;
            high = get_u32(pc + idx_max * 8 + 4);
            if (c > high)
                goto no_match;
            if (n == 1)
                goto range32_match;
            while (idx_min <= idx_max) {
                ridx = (idx_min + idx_max) / 2;
                low = get_u32(pc + ridx * 8);
                high = get_u32(pc + ridx * 8 + 4);
                if (c < low)
                    idx_max = ridx - 1;
                else if (c > high)
                    idx_min = ridx + 1;
                else
                    goto range32_match;
            }
            goto no_match;
        range32_match:
            pc += 8 * n;
        } break;
        case REOP_prev:
            if (cptr == s->cbuf)
                goto no_match;
            PREV_CHAR(cptr, s->cbuf, cbuf_type);
            break;
        default:
#ifdef DUMP_EXEC
            printf("unknown opcode pc=%ld\n", pc - 1 - pc_start);
#endif
            abort();
        }
    }
}

#if CONFIG_RE_PREFILTER

#define RE_PF_PROLOGUE_LEN 13
#define RE_PF_SAVE_START 11
#define RE_PF_MAX_LIT 16
#define RE_PF_MIN_LEN 32
#define RE_PF_ALT_MAX 64
#define RE_PF_ALT_STEPS 1024
#ifndef RE_PF_SIMD_MIN
#define RE_PF_SIMD_MIN 64
#endif

enum { RE_PF_NONE = 0,
    RE_PF_CHAR,
    RE_PF_LIT,
    RE_PF_LIT_I,
    RE_PF_SET,
    RE_PF_LIT16,
    RE_PF_BITMAP16,
    RE_PF_MIN16,
    RE_PF_BITMAP,
    RE_PF_BOL,
    RE_PF_LINESTART };

typedef struct {
    int kind;
    uint32_t ch;
    uint8_t lit[RE_PF_MAX_LIT];
    uint16_t lit16[RE_PF_MAX_LIT];
    size_t lit_len;
    uint8_t set[8];
    size_t set_len;
    uint8_t bitmap[32];
    BOOL wide_any;
    BOOL rs;
    uint8_t rs_lead[32];
    uint8_t rs_run[32];
} REPrefilter;

static BOOL re_pf_is_unanchored(const uint8_t* bc, size_t bc_len)
{
    return bc_len > RE_PF_PROLOGUE_LEN && bc[0] == REOP_split_goto_first && get_u32(bc + 1) == 1 + 5 && bc[5] == REOP_any && bc[6] == REOP_goto && (int32_t)get_u32(bc + 7) == -(5 + 1 + 5) && bc[11] == REOP_save_start && bc[12] == 0;
}

static BOOL re_pf_range_to_set(REPrefilter* pf, const uint8_t* p, int n)
{
    size_t k = 0;
    int i;
    uint32_t v;

    for (i = 0; i < n; i++) {
        uint32_t low = get_u16(p + i * 4);
        uint32_t high = get_u16(p + i * 4 + 2);
        if (low > 0xff)
            continue;
        if (high > 0xff)
            high = 0xff;
        for (v = low; v <= high; v++) {
            if (k >= countof(pf->set))
                return FALSE;
            pf->set[k++] = (uint8_t)v;
        }
    }
    if (k == 0)
        return FALSE;
    pf->set_len = k;
    return TRUE;
}

static BOOL re_pf_range_to_bitmap(REPrefilter* pf, const uint8_t* p, int n)
{
    int i;
    uint32_t v, count = 0;

    for (i = 0; i < n; i++) {
        uint32_t low = get_u16(p + i * 4);
        uint32_t high = get_u16(p + i * 4 + 2);
        if (low > 0xff)
            continue;
        if (high > 0xff)
            high = 0xff;
        count += high - low + 1;
        if (count > 250)
            return FALSE;
    }
    if (count == 0)
        return FALSE;

    memset(pf->bitmap, 0, sizeof(pf->bitmap));
    for (i = 0; i < n; i++) {
        uint32_t low = get_u16(p + i * 4);
        uint32_t high = get_u16(p + i * 4 + 2);
        uint32_t lb, hb;
        if (low > 0xff)
            continue;
        if (high > 0xff)
            high = 0xff;
        lb = low >> 3;
        hb = high >> 3;
        if (lb == hb) {
            pf->bitmap[lb] |= (uint8_t)((0xffu << (low & 7)) & (0xffu >> (7 - (high & 7))));
            continue;
        }
        pf->bitmap[lb] |= (uint8_t)(0xffu << (low & 7));
        if (hb > lb + 1)
            memset(pf->bitmap + lb + 1, 0xff, hb - lb - 1);
        pf->bitmap[hb] |= (uint8_t)(0xffu >> (7 - (high & 7)));
    }
    (void)v;
    return TRUE;
}

static BOOL re_pf_range_to_bitmap16(REPrefilter* pf, const uint8_t* p, int n)
{
    int i;

    pf->wide_any = FALSE;
    for (i = 0; i < n; i++)
        if (get_u16(p + i * 4 + 2) > 0xff)
            pf->wide_any = TRUE;
    if (re_pf_range_to_bitmap(pf, p, n))
        return TRUE;
    if (pf->wide_any && get_u16(p) > 0xff) {
        memset(pf->bitmap, 0, sizeof(pf->bitmap));
        return TRUE;
    }
    return FALSE;
}

static BOOL re_pf_lookaround_end(const uint8_t* bc, size_t bc_len, size_t pos, size_t* pend)
{
    uint32_t off = get_u32(bc + pos + 1);
    size_t end;

    if (off < 1 || off > bc_len - pos - 5)
        return FALSE;
    end = pos + 5 + off;
    if (bc[end - 1] != REOP_lookahead_match && bc[end - 1] != REOP_negative_lookahead_match)
        return FALSE;
    *pend = end;
    return TRUE;
}

static _Thread_local uint32_t re_pf_fold_tbl[2][256];
static _Thread_local uint8_t re_pf_fold_tbl_ok[2];

static const uint32_t* re_pf_fold_table(BOOL is_unicode)
{
    int u = is_unicode != 0;
    uint32_t b;

    if (!re_pf_fold_tbl_ok[u]) {
        for (b = 0; b < 256; b++)
            re_pf_fold_tbl[u][b] = lre_canonicalize(b, u);
        re_pf_fold_tbl_ok[u] = 1;
    }
    return re_pf_fold_tbl[u];
}

static BOOL re_pf_first_bytes(REPrefilter* pf, const uint8_t* bc, size_t bc_len,
    size_t pos, int cbuf_type, BOOL is_unicode, BOOL fold)
{
    size_t todo[RE_PF_ALT_MAX];
    int ntodo = 0, steps = 0;
    const uint32_t* ft = NULL;

    todo[ntodo++] = pos;
    while (ntodo > 0) {
        pos = todo[--ntodo];
        for (;;) {
            int op;
            if (pos >= bc_len || ++steps > RE_PF_ALT_STEPS)
                return FALSE;
            op = bc[pos];
            if (op >= REOP_COUNT)
                return FALSE;
            if (op == REOP_save_start || op == REOP_save_end) {
                pos += 2;
            } else if (op == REOP_save_reset) {
                pos += 3;
            } else if (op == REOP_goto) {
                if (pos + 5 > bc_len)
                    return FALSE;
                pos = (size_t)((int64_t)pos + 5 + (int32_t)get_u32(bc + pos + 1));
            } else if (op == REOP_word_boundary || op == REOP_word_boundary_i || op == REOP_not_word_boundary || op == REOP_not_word_boundary_i) {
                pos += 1;
            } else if (op == REOP_lookahead || op == REOP_negative_lookahead) {
                if (pos + 5 > bc_len || !re_pf_lookaround_end(bc, bc_len, pos, &pos))
                    return FALSE;
            } else if (op == REOP_char) {
                uint32_t c;
                if (pos + 3 > bc_len)
                    return FALSE;
                c = get_u16(bc + pos + 1);
                if (c <= 0xff)
                    pf->bitmap[c >> 3] |= (uint8_t)(1u << (c & 7));
                else if (cbuf_type != 0)
                    pf->wide_any = TRUE;
                break;
            } else if (op == REOP_char32) {
                if (pos + 5 > bc_len)
                    return FALSE;
                if (cbuf_type != 0)
                    pf->wide_any = TRUE;
                break;
            } else if (op == REOP_range) {
                int n, i;
                if (pos + 3 > bc_len)
                    return FALSE;
                n = get_u16(bc + pos + 1);
                if (n < 1 || pos + 3 + (size_t)n * 4 > bc_len)
                    return FALSE;
                for (i = 0; i < n; i++) {
                    uint32_t lo = get_u16(bc + pos + 3 + i * 4);
                    uint32_t hi = get_u16(bc + pos + 3 + i * 4 + 2);
                    uint32_t v;
                    if (get_u16(bc + pos + 3 + i * 4 + 2) > 0xff && cbuf_type != 0)
                        pf->wide_any = TRUE;
                    if (lo > 0xff)
                        continue;
                    if (hi > 0xff)
                        hi = 0xff;
                    for (v = lo; v <= hi; v++)
                        pf->bitmap[v >> 3] |= (uint8_t)(1u << (v & 7));
                }
                break;
            } else if (fold && (op == REOP_char_i || op == REOP_range_i)) {
                int n = 0, i;
                uint32_t b;
                if (pos + 3 > bc_len)
                    return FALSE;
                if (op == REOP_range_i) {
                    n = get_u16(bc + pos + 1);
                    if (n < 1 || pos + 3 + (size_t)n * 4 > bc_len)
                        return FALSE;
                }
                if (!ft)
                    ft = re_pf_fold_table(is_unicode);
                for (b = 0; b < 256; b++) {
                    uint32_t c = ft[b];
                    BOOL in = FALSE;
                    if (op == REOP_char_i)
                        in = c == get_u16(bc + pos + 1);
                    else
                        for (i = 0; i < n && !in; i++)
                            in = c >= get_u16(bc + pos + 3 + i * 4) && c <= get_u16(bc + pos + 3 + i * 4 + 2);
                    if (in)
                        pf->bitmap[b >> 3] |= (uint8_t)(1u << (b & 7));
                }
                if (cbuf_type != 0)
                    pf->wide_any = TRUE;
                break;
            } else if (op == REOP_split_next_first || op == REOP_split_goto_first) {
                if (pos + 5 > bc_len || ntodo >= RE_PF_ALT_MAX)
                    return FALSE;
                todo[ntodo++] = (size_t)((int64_t)pos + 5 + (int32_t)get_u32(bc + pos + 1));
                pos += 5;
            } else {
                return FALSE;
            }
        }
    }
    return TRUE;
}

#ifndef RE_PF_CASE_MIN
#define RE_PF_CASE_MIN 256
#endif

static no_inline BOOL re_pf_fold_char_to_bitmap(REPrefilter* pf, uint32_t val,
    BOOL is_unicode, uint32_t* pcount)
{
    uint32_t b, count = 0;
    memset(pf->bitmap, 0, sizeof(pf->bitmap));
    for (b = 0; b < 256; b++) {
        if (lre_canonicalize(b, is_unicode) == val) {
            pf->bitmap[b >> 3] |= (uint8_t)(1u << (b & 7));
            count++;
        }
    }
    *pcount = count;
    return TRUE;
}

static BOOL re_pf_ranges_contain(const uint8_t* p, int n, uint32_t c)
{
    int i;
    for (i = 0; i < n; i++) {
        uint32_t low = get_u16(p + i * 4);
        uint32_t high = get_u16(p + i * 4 + 2);
        if (c >= low && c <= high)
            return TRUE;
    }
    return FALSE;
}

static no_inline BOOL re_pf_fold_range_to_bitmap(REPrefilter* pf, const uint8_t* p, int n,
    BOOL is_unicode, uint32_t* pcount)
{
    uint32_t b, count = 0;
    memset(pf->bitmap, 0, sizeof(pf->bitmap));
    for (b = 0; b < 256; b++) {
        if (re_pf_ranges_contain(p, n, lre_canonicalize(b, is_unicode))) {
            pf->bitmap[b >> 3] |= (uint8_t)(1u << (b & 7));
            count++;
        }
    }
    *pcount = count;
    return TRUE;
}

static no_inline void re_pf_bitmap_to_best_kind(REPrefilter* pf, uint32_t count)
{
    if (count == 0) {
        pf->kind = RE_PF_CHAR;
        pf->ch = 0x100;
    } else if (count <= countof(pf->set)) {
        uint32_t b;
        size_t k = 0;
        for (b = 0; b < 256; b++)
            if (pf->bitmap[b >> 3] & (1u << (b & 7)))
                pf->set[k++] = (uint8_t)b;
        pf->set_len = k;
        pf->kind = RE_PF_SET;
    } else if (count <= 192) {
        pf->kind = RE_PF_BITMAP;
    }
}

#define RE_PF_FOLD_KEY_MAX 64
#define RE_PF_FOLD_CACHE 8

typedef struct {
    uint32_t hash;
    uint16_t key_len;
    uint8_t is_unicode;
    int kind;
    uint32_t ch;
    size_t set_len;
    uint8_t key[RE_PF_FOLD_KEY_MAX];
    uint8_t set[8];
    uint8_t bitmap[32];
} REPfFoldEntry;

static _Thread_local REPfFoldEntry re_pf_fold_cache[RE_PF_FOLD_CACHE];

static uint32_t re_pf_fold_hash(const uint8_t* key, size_t len, BOOL is_unicode)
{
    uint32_t h = 2166136261u ^ (uint32_t)(is_unicode != 0);
    size_t i;
    for (i = 0; i < len; i++) {
        h ^= key[i];
        h *= 16777619u;
    }
    h ^= h >> 15;
    h *= 0x2c1b3c6dU;
    h ^= h >> 12;
    h *= 0x297a2d39U;
    h ^= h >> 15;
    return h;
}

static BOOL re_pf_fold_cache_get(REPrefilter* pf, const uint8_t* key, size_t len,
    BOOL is_unicode, uint32_t hash)
{
    const REPfFoldEntry* e = &re_pf_fold_cache[hash & (RE_PF_FOLD_CACHE - 1)];

    if (e->key_len != (uint16_t)len || e->hash != hash || e->is_unicode != (uint8_t)(is_unicode != 0) || memcmp(e->key, key, len) != 0)
        return FALSE;
    pf->kind = e->kind;
    pf->ch = e->ch;
    pf->set_len = e->set_len;
    memcpy(pf->set, e->set, sizeof(pf->set));
    memcpy(pf->bitmap, e->bitmap, sizeof(pf->bitmap));
    return TRUE;
}

static no_inline void re_pf_fold_cache_put(const REPrefilter* pf, const uint8_t* key,
    size_t len, BOOL is_unicode, uint32_t hash)
{
    REPfFoldEntry* e = &re_pf_fold_cache[hash & (RE_PF_FOLD_CACHE - 1)];

    e->hash = hash;
    e->key_len = (uint16_t)len;
    e->is_unicode = (uint8_t)(is_unicode != 0);
    e->kind = pf->kind;
    e->ch = pf->ch;
    e->set_len = pf->set_len;
    memcpy(e->key, key, len);
    memcpy(e->set, pf->set, sizeof(e->set));
    memcpy(e->bitmap, pf->bitmap, sizeof(e->bitmap));
}

static no_inline void re_pf_build(REPrefilter* pf, const uint8_t* bc, size_t bc_len,
    int cbuf_type, BOOL is_unicode, size_t subject_len)
{
    const uint8_t* p;
    int op;

    pf->kind = RE_PF_NONE;
    if (!re_pf_is_unanchored(bc, bc_len))
        return;

    p = bc + RE_PF_PROLOGUE_LEN;
    {
        int guard = 16;
        while (guard-- > 0 && (size_t)(p - bc) < bc_len) {
            if (*p == REOP_save_start || *p == REOP_save_end)
                p += 2;
            else if (*p == REOP_save_reset)
                p += 3;
            else if (*p == REOP_set_i32)
                p += 6;
            else if (*p == REOP_set_char_pos || *p == REOP_check_advance)
                p += 2;
            else if (*p == REOP_word_boundary || *p == REOP_word_boundary_i || *p == REOP_not_word_boundary || *p == REOP_not_word_boundary_i)
                p += 1;
            else if (*p == REOP_lookahead || *p == REOP_negative_lookahead) {
                size_t at = (size_t)(p - bc), to;
                if (at + 5 > bc_len || !re_pf_lookaround_end(bc, bc_len, at, &to))
                    return;
                p = bc + to;
            } else
                break;
        }
        if ((size_t)(p - bc) >= bc_len)
            return;
    }
    op = *p;

    if (op == REOP_line_start) {
        pf->kind = RE_PF_BOL;
        return;
    }
    if (op == REOP_line_start_m) {
        pf->kind = RE_PF_LINESTART;
        return;
    }

    if (op == REOP_char_i && cbuf_type == 0) {
        uint32_t c0 = get_u16(p + 1);
        if (c0 < 128 && (size_t)(p - bc) + 6 <= bc_len && p[3] == REOP_char_i && get_u16(p + 4) < 128) {
            const uint8_t* q = p;
            pf->lit_len = 0;
            while (pf->lit_len < RE_PF_MAX_LIT && (size_t)(q - bc) + 3 <= bc_len && *q == REOP_char_i) {
                uint32_t ci = get_u16(q + 1);
                if (ci >= 128)
                    break;
                if (ci >= 'A' && ci <= 'Z')
                    ci += 32;
                pf->lit[pf->lit_len++] = (uint8_t)ci;
                q += 3;
            }
            if (pf->lit_len >= 2) {
                pf->kind = RE_PF_LIT_I;
                return;
            }
        }
    }

    if ((op == REOP_char_i || op == REOP_range_i) && cbuf_type == 0) {
        uint32_t count, hash = 0;
        size_t klen;
        int n = 0;

        if (op == REOP_char_i) {
            klen = 3;
        } else {
            n = get_u16(p + 1);
            if (n < 1 || (size_t)(p - bc) + 3 + (size_t)n * 4 > bc_len)
                return;
            klen = 3 + (size_t)n * 4;
        }
        pf->ch = 0;
        pf->set_len = 0;

        if (subject_len < RE_PF_CASE_MIN)
            return;

        if (klen <= RE_PF_FOLD_KEY_MAX) {
            hash = re_pf_fold_hash(p, klen, is_unicode);
            if (re_pf_fold_cache_get(pf, p, klen, is_unicode, hash))
                return;
        }

        if (op == REOP_char_i)
            re_pf_fold_char_to_bitmap(pf, get_u16(p + 1), is_unicode, &count);
        else
            re_pf_fold_range_to_bitmap(pf, p + 3, n, is_unicode, &count);
        re_pf_bitmap_to_best_kind(pf, count);

        if (klen <= RE_PF_FOLD_KEY_MAX)
            re_pf_fold_cache_put(pf, p, klen, is_unicode, hash);
        return;
    }

    if (op == REOP_space && cbuf_type == 0) {
        uint32_t b;
        size_t k = 0;
        for (b = 0; b < 256 && k <= countof(pf->set); b++)
            if (lre_is_space(b)) {
                if (k < countof(pf->set))
                    pf->set[k] = (uint8_t)b;
                k++;
            }
        if (k > 0 && k <= countof(pf->set)) {
            pf->set_len = k;
            pf->kind = RE_PF_SET;
        }
        return;
    }

    if (op == REOP_char) {
        uint32_t c = get_u16(p + 1);

        if (cbuf_type == 0) {
            if (c > 0xff) {
                pf->kind = RE_PF_CHAR;
                pf->ch = c;
                return;
            }
            pf->lit[0] = (uint8_t)c;
            pf->lit_len = 1;
            p += 3;
            while (pf->lit_len < RE_PF_MAX_LIT && (size_t)(p - bc) + 3 <= bc_len && *p == REOP_char) {
                uint32_t c2 = get_u16(p + 1);
                if (c2 > 0xff)
                    break;
                pf->lit[pf->lit_len++] = (uint8_t)c2;
                p += 3;
            }
            pf->kind = pf->lit_len > 1 ? RE_PF_LIT : RE_PF_CHAR;
            pf->ch = pf->lit[0];
        } else {
            if (is_hi_surrogate(c) || is_lo_surrogate(c))
                return;
            pf->lit16[0] = (uint16_t)c;
            pf->lit_len = 1;
            p += 3;
            while (pf->lit_len < RE_PF_MAX_LIT && (size_t)(p - bc) + 3 <= bc_len && *p == REOP_char) {
                uint32_t c2 = get_u16(p + 1);
                if (is_hi_surrogate(c2) || is_lo_surrogate(c2))
                    break;
                pf->lit16[pf->lit_len++] = (uint16_t)c2;
                p += 3;
            }
            pf->kind = pf->lit_len > 1 ? RE_PF_LIT16 : RE_PF_CHAR;
            pf->ch = pf->lit16[0];
        }
        return;
    }

    if (op == REOP_char32 && cbuf_type == 0) {
        pf->kind = RE_PF_CHAR;
        pf->ch = get_u32(p + 1);
        return;
    }

    if (op == REOP_split_next_first || op == REOP_split_goto_first) {
        uint32_t count = 0, i, b;
        BOOL fold = subject_len >= RE_PF_CASE_MIN;
        memset(pf->bitmap, 0, sizeof(pf->bitmap));
        pf->wide_any = FALSE;
        if (re_pf_first_bytes(pf, bc, bc_len, (size_t)(p - bc), cbuf_type, is_unicode, fold)) {
            for (i = 0; i < sizeof(pf->bitmap); i++)
                for (b = 0; b < 8; b++)
                    count += (pf->bitmap[i] >> b) & 1;
            if (cbuf_type != 0)
                pf->kind = RE_PF_BITMAP16;
            else if (count > 0 && count <= 192)
                pf->kind = RE_PF_BITMAP;
        }
        return;
    }

    if (op == REOP_range32 && cbuf_type == 0) {
        int n = get_u16(p + 1);
        if (n >= 1 && (size_t)(p - bc) + 3 + (size_t)n * 8 <= bc_len && get_u32(p + 3) > 0xff) {
            pf->kind = RE_PF_CHAR;
            pf->ch = 0x100;
        }
        return;
    }

    if (op == REOP_range32) {
        int n = get_u16(p + 1);
        if (n >= 1 && (size_t)(p - bc) + 3 + (size_t)n * 8 <= bc_len) {
            uint32_t t = get_u32(p + 3);
            if ((cbuf_type == 2 || get_u32(p + 3 + (size_t)(n - 1) * 8 + 4) >= 0x10000) && t > 0xd800)
                t = 0xd800;
            if (t > 0xff) {
                pf->kind = RE_PF_MIN16;
                pf->ch = t;
            }
        }
        return;
    }

    if (op == REOP_range) {
        int n = get_u16(p + 1);
        if (n >= 1 && (size_t)(p - bc) + 3 + (size_t)n * 4 <= bc_len) {
            if (cbuf_type == 0) {
                if (get_u16(p + 3) > 0xff) {
                    pf->kind = RE_PF_CHAR;
                    pf->ch = 0x100;
                } else if (re_pf_range_to_set(pf, p + 3, n))
                    pf->kind = RE_PF_SET;
                else if (re_pf_range_to_bitmap(pf, p + 3, n))
                    pf->kind = RE_PF_BITMAP;
            } else {
                if (get_u16(p + 3) > 0xff) {
                    pf->kind = RE_PF_MIN16;
                    pf->ch = cbuf_type == 2 && get_u16(p + 3) > 0xd800 ? 0xd800 : get_u16(p + 3);
                } else if (re_pf_range_to_bitmap16(pf, p + 3, n))
                    pf->kind = RE_PF_BITMAP16;
            }
        }
        return;
    }
}

static BOOL re_pf_range_bits(uint8_t* bm, const uint8_t* bc, size_t bc_len, size_t pos, size_t* pend)
{
    int n, i;
    uint32_t lo, hi, v;

    if (pos < bc_len && bc[pos] == REOP_space) {
        for (v = 0; v < 256; v++)
            if (lre_is_space(v))
                bm[v >> 3] |= (uint8_t)(1u << (v & 7));
        *pend = pos + 1;
        return TRUE;
    }
    if (pos + 3 > bc_len || bc[pos] != REOP_range)
        return FALSE;
    n = get_u16(bc + pos + 1);
    if (n < 1 || pos + 3 + (size_t)n * 4 > bc_len)
        return FALSE;
    for (i = 0; i < n; i++) {
        lo = get_u16(bc + pos + 3 + i * 4);
        hi = get_u16(bc + pos + 3 + i * 4 + 2);
        if (lo > 0xff)
            continue;
        if (hi > 0xff)
            hi = 0xff;
        for (v = lo; v <= hi; v++)
            bm[v >> 3] |= (uint8_t)(1u << (v & 7));
    }
    *pend = pos + 3 + (size_t)n * 4;
    return TRUE;
}

static int64_t re_pf_jump(const uint8_t* bc, size_t pos)
{
    return (int64_t)pos + 5 + (int32_t)get_u32(bc + pos + 1);
}

static BOOL re_pf_has_backref(const uint8_t* bc, size_t bc_len)
{
    size_t pos = 0, len;
    int op;

    while (pos < bc_len) {
        op = bc[pos];
        if (op >= REOP_COUNT)
            return TRUE;
        len = reopcode_info[op].size;
        switch (op) {
        case REOP_back_reference:
        case REOP_back_reference_i:
        case REOP_backward_back_reference:
        case REOP_backward_back_reference_i:
            return TRUE;
        case REOP_range:
        case REOP_range_i:
            if (pos + 3 > bc_len)
                return TRUE;
            len += (size_t)get_u16(bc + pos + 1) * 4;
            break;
        case REOP_range32:
        case REOP_range32_i:
            if (pos + 3 > bc_len)
                return TRUE;
            len += (size_t)get_u16(bc + pos + 1) * 8;
            break;
        default:
            break;
        }
        pos += len;
    }
    return pos != bc_len;
}

static size_t re_pf_skip_saves(const uint8_t* bc, size_t bc_len, size_t pos)
{
    int guard = 8;

    while (guard-- > 0 && pos < bc_len) {
        if (bc[pos] == REOP_save_start)
            pos += 2;
        else if (bc[pos] == REOP_save_reset)
            pos += 3;
        else
            break;
    }
    return pos;
}

static void re_pf_run_skip(REPrefilter* pf, const uint8_t* bc, size_t bc_len, int cbuf_type)
{
    size_t pos, e, q, alt = 0;
    int64_t t;
    int i;
    BOOL had_wb = FALSE;

    pf->rs = FALSE;
    if (cbuf_type != 0 || !re_pf_is_unanchored(bc, bc_len))
        return;
    pos = re_pf_skip_saves(bc, bc_len, RE_PF_PROLOGUE_LEN);
    if (pos < bc_len && (bc[pos] == REOP_word_boundary || bc[pos] == REOP_word_boundary_i)) {
        had_wb = TRUE;
        pos = re_pf_skip_saves(bc, bc_len, pos + 1);
    }
    if (pos + 5 <= bc_len && bc[pos] == REOP_split_next_first) {
        if (had_wb)
            return;
        t = re_pf_jump(bc, pos);
        if (t <= (int64_t)pos + 5 || t > (int64_t)bc_len)
            return;
        alt = (size_t)t;
        pos = re_pf_skip_saves(bc, bc_len, pos + 5);
    }
    memset(pf->rs_lead, 0, sizeof(pf->rs_lead));
    memset(pf->rs_run, 0, sizeof(pf->rs_run));
    if (!re_pf_range_bits(pf->rs_lead, bc, bc_len, pos, &e) || e + 5 > bc_len)
        return;
    if ((bc[e] == REOP_split_goto_first || bc[e] == REOP_split_next_first) && re_pf_jump(bc, e) == (int64_t)pos) {
        memcpy(pf->rs_run, pf->rs_lead, sizeof(pf->rs_run));
    } else if ((bc[e] == REOP_split_goto_first || bc[e] == REOP_split_next_first)
        && re_pf_range_bits(pf->rs_run, bc, bc_len, e + 5, &q) && q + 5 <= bc_len && bc[q] == REOP_goto
        && re_pf_jump(bc, q) == (int64_t)e && re_pf_jump(bc, e) == (int64_t)q + 5) {
    } else {
        return;
    }
    if (had_wb) {
        for (i = 0; i < 256; i++) {
            if (((pf->rs_lead[i >> 3] | pf->rs_run[i >> 3]) & (1u << (i & 7)))
                && !((i >= '0' && i <= '9') || (i >= 'A' && i <= 'Z') || (i >= 'a' && i <= 'z') || i == '_'))
                return;
        }
    }
    if (alt) {
        REPrefilter other;
        memset(other.bitmap, 0, sizeof(other.bitmap));
        if (!re_pf_first_bytes(&other, bc, bc_len, alt, 0, FALSE, FALSE))
            return;
        for (i = 0; i < 32; i++)
            if (other.bitmap[i] & pf->rs_run[i])
                return;
    }
    if (re_pf_has_backref(bc, bc_len))
        return;
    pf->rs = TRUE;
}

#define RE_PF_CACHE 16
#define RE_PF_CACHE_BC_MAX 512

typedef struct {
    const uint8_t* bc;
    uint32_t bc_len;
    uint32_t gen;
    uint8_t key;
    uint8_t rs_known;
    uint8_t code[RE_PF_CACHE_BC_MAX];
    REPrefilter pf;
} REPfCacheEntry;

static _Thread_local REPfCacheEntry re_pf_cache[RE_PF_CACHE];
static _Thread_local uint32_t re_pf_cache_gen;

static inline BOOL re_pf_cache_worth(const uint8_t* bc, size_t bc_len)
{
    size_t lead;

    if (bc_len > RE_PF_CACHE_BC_MAX)
        return FALSE;
    lead = re_pf_skip_saves(bc, bc_len, RE_PF_PROLOGUE_LEN);
    return lead < bc_len && bc[lead] != REOP_char && bc[lead] != REOP_char32 && bc[lead] != REOP_line_start && bc[lead] != REOP_line_start_m;
}

static no_inline REPfCacheEntry* re_pf_build_cached(REPrefilter* pf, const uint8_t* bc, size_t bc_len,
    int cbuf_type, BOOL is_unicode, size_t subject_len, BOOL* rs_known, uint32_t* gen)
{
    REPfCacheEntry* e = &re_pf_cache[((uintptr_t)bc >> 4) & (RE_PF_CACHE - 1)];
    uint8_t key = (uint8_t)(1 | (cbuf_type << 1) | ((is_unicode != 0) << 3) | ((subject_len >= RE_PF_CASE_MIN) << 4));

    if (e->bc == bc && e->bc_len == bc_len && e->key == key && memcmp(e->code, bc, bc_len) == 0) {
        *pf = e->pf;
        *rs_known = e->rs_known;
        *gen = e->gen;
        return e;
    }
    re_pf_build(pf, bc, bc_len, cbuf_type, is_unicode, subject_len);
    pf->rs = FALSE;
    e->bc = bc;
    e->bc_len = (uint32_t)bc_len;
    e->key = key;
    e->rs_known = 0;
    e->gen = ++re_pf_cache_gen;
    memcpy(e->code, bc, bc_len);
    e->pf = *pf;
    *rs_known = FALSE;
    *gen = e->gen;
    return e;
}

static void re_pf_cache_put_rs(REPfCacheEntry* e, uint32_t gen, const REPrefilter* pf)
{
    if (!e || e->gen != gen)
        return;
    e->pf.rs = pf->rs;
    memcpy(e->pf.rs_lead, pf->rs_lead, sizeof(pf->rs_lead));
    memcpy(e->pf.rs_run, pf->rs_run, sizeof(pf->rs_run));
    e->rs_known = 1;
}

static no_inline const uint8_t* re_pf_scan(const REPrefilter* pf, const uint8_t* cbuf,
    const uint8_t* cptr,
    const uint8_t* cbuf_end, int cbuf_type)
{
    size_t r;

    if (pf->kind == RE_PF_BOL)
        return cptr == cbuf ? cptr : NULL;
    if (pf->kind == RE_PF_LINESTART) {
        if (cptr == cbuf)
            return cptr;
        if (cbuf_type == 0) {
            static const uint8_t terms[2] = { '\n', '\r' };
            size_t n = (size_t)(cbuf_end - (cptr - 1));
            r = simd.find_first_of(cptr - 1, n, terms, 2);
            if (r == SIZE_MAX)
                return NULL;
            return (cptr - 1) + r + 1 <= cbuf_end ? (cptr - 1) + r + 1 : NULL;
        } else {
            static const uint16_t terms16[4] = { '\n', '\r', 0x2028, 0x2029 };
            const uint16_t* q = (const uint16_t*)(cptr)-1;
            size_t n16 = (size_t)((const uint16_t*)cbuf_end - q);
            if (simd.find_first_of_u16) {
                r = simd.find_first_of_u16(q, n16, terms16, 4);
                if (r == SIZE_MAX)
                    return NULL;
                return (const uint8_t*)(q + r + 1);
            }
            while (q < (const uint16_t*)cbuf_end) {
                uint16_t u = *q;
                if (u == '\n' || u == '\r' || u == 0x2028 || u == 0x2029)
                    return (const uint8_t*)(q + 1);
                q++;
            }
            return NULL;
        }
    }

    if (cbuf_type == 0) {
        size_t n = (size_t)(cbuf_end - cptr);

        switch (pf->kind) {
        case RE_PF_CHAR:
            if (pf->ch > 0xff)
                return NULL;
            r = simd.find_u8(cptr, (uint8_t)pf->ch, n);
            break;
        case RE_PF_LIT:
            r = simd.strfind(cptr, n, pf->lit, pf->lit_len);
            break;
        case RE_PF_LIT_I: {
            const uint8_t* cur = cptr;
            size_t rem = n, ll = pf->lit_len;
            uint8_t c0 = pf->lit[0];
            uint8_t pair[2];
            BOOL is_alpha0 = (c0 >= 'a' && c0 <= 'z');
            pair[0] = c0;
            pair[1] = (uint8_t)(c0 - 32);
            while (rem >= ll) {
                size_t search_n = rem - ll + 1;
                size_t hit = is_alpha0 ? simd.find_first_of(cur, search_n, pair, 2)
                                       : simd.find_u8(cur, c0, search_n);
                size_t k;
                if (hit == SIZE_MAX)
                    return NULL;
                cur += hit;
                rem -= hit;
                for (k = 1; k < ll; k++) {
                    uint8_t t = pf->lit[k], b = cur[k];
                    if (t >= 'a' && t <= 'z') {
                        if ((b | 0x20u) != t)
                            break;
                    } else if (b != t) {
                        break;
                    }
                }
                if (k == ll)
                    return cur;
                cur++;
                rem--;
            }
            return NULL;
        }
        case RE_PF_SET:
            r = simd.find_first_of(cptr, n, pf->set, pf->set_len);
            break;
        case RE_PF_BITMAP: {
            size_t probe = n < RE_PF_SIMD_MIN ? n : RE_PF_SIMD_MIN;
            const uint8_t *q = cptr, *e = cptr + probe;
            while (q < e && !(pf->bitmap[*q >> 3] & (1u << (*q & 7))))
                q++;
            if (q != e)
                return q;
            if (probe == n)
                return NULL;
            r = simd.find_bitmap(cptr + probe, n - probe, pf->bitmap);
            return r == SIZE_MAX ? NULL : cptr + probe + r;
        }
        default:
            return cptr;
        }
        return r == SIZE_MAX ? NULL : cptr + r;
    } else {
        const uint16_t* p = (const uint16_t*)cptr;
        size_t n = (size_t)((const uint16_t*)cbuf_end - p);

        if (pf->kind == RE_PF_LIT16) {
            size_t rem = n;
            for (;;) {
                if (rem < pf->lit_len)
                    return NULL;
                r = simd.find_u16(p, pf->lit16[0], rem - pf->lit_len + 1);
                if (r == SIZE_MAX)
                    return NULL;
                p += r;
                rem -= r;
                if (!memcmp(p, pf->lit16, pf->lit_len * sizeof(uint16_t)))
                    return (const uint8_t*)p;
                p++;
                rem--;
            }
        }
        if (pf->kind == RE_PF_MIN16) {
            uint16_t t = (uint16_t)pf->ch;
            size_t i = 0, k;
            for (; i + 16 <= n; i += 16) {
                unsigned m = 0;
                for (k = 0; k < 16; k++)
                    m |= p[i + k] >= t;
                if (m)
                    break;
            }
            for (; i < n; i++)
                if (p[i] >= t)
                    return (const uint8_t*)(p + i);
            return NULL;
        }
        if (pf->kind == RE_PF_BITMAP16) {
            size_t i;
            if (pf->wide_any) {
                for (i = 0; i < n; i++) {
                    uint16_t u = p[i];
                    if (u > 0xff || (pf->bitmap[u >> 3] & (1u << (u & 7))))
                        return (const uint8_t*)(p + i);
                }
                return NULL;
            }
            for (i = 0; i < n; i++) {
                uint16_t u = p[i];
                if (u <= 0xff && (pf->bitmap[u >> 3] & (1u << (u & 7))))
                    return (const uint8_t*)(p + i);
            }
            return NULL;
        }
        if (pf->kind != RE_PF_CHAR)
            return cptr;
        r = simd.find_u16(p, (uint16_t)pf->ch, n);
        return r == SIZE_MAX ? NULL : (const uint8_t*)(p + r);
    }
}

typedef struct {
    uint8_t op;
    uint16_t ch;
    int n;
    const uint8_t* ranges;
} RESrClass;

static BOOL re_sr_class(const uint8_t* bc, size_t bc_len, size_t pos, int cbuf_type,
    RESrClass* c, size_t* pend)
{
    int i;

    if (pos >= bc_len)
        return FALSE;
    c->op = bc[pos];
    if (c->op == REOP_space) {
        *pend = pos + 1;
        return TRUE;
    }
    if (c->op == REOP_char) {
        if (pos + 3 > bc_len)
            return FALSE;
        c->ch = get_u16(bc + pos + 1);
        if (cbuf_type == 2 && is_surrogate(c->ch))
            return FALSE;
        *pend = pos + 3;
        return TRUE;
    }
    if (c->op != REOP_range || pos + 3 > bc_len)
        return FALSE;
    c->n = get_u16(bc + pos + 1);
    c->ranges = bc + pos + 3;
    if (c->n < 1 || pos + 3 + (size_t)c->n * 4 > bc_len)
        return FALSE;
    if (cbuf_type == 2) {
        for (i = 0; i < c->n; i++)
            if (get_u16(c->ranges + i * 4 + 2) >= 0xd800)
                return FALSE;
    }
    *pend = pos + 3 + (size_t)c->n * 4;
    return TRUE;
}

static inline BOOL re_sr_in(const RESrClass* c, uint32_t u)
{
    int i;

    if (c->op == REOP_space)
        return lre_is_space(u);
    if (c->op == REOP_char)
        return u == c->ch;
    for (i = 0; i < c->n; i++)
        if (u >= get_u16(c->ranges + i * 4) && u <= get_u16(c->ranges + i * 4 + 2))
            return TRUE;
    return FALSE;
}

static inline uint32_t re_sr_unit(const uint8_t* p, int cbuf_type)
{
    return cbuf_type == 0 ? *p : *(const uint16_t*)p;
}

static BOOL re_sr_loop_back(const uint8_t* bc, size_t bc_len, size_t e, size_t target, BOOL greedy_only)
{
    if (e + 5 > bc_len)
        return FALSE;
    if (bc[e] != REOP_split_goto_first && (greedy_only || bc[e] != REOP_split_next_first))
        return FALSE;
    return re_pf_jump(bc, e) == (int64_t)target;
}

static BOOL re_sr_tail(const uint8_t* bc, size_t bc_len, size_t pos)
{
    return pos + 4 == bc_len && bc[pos] == REOP_line_end && bc[pos + 1] == REOP_save_end && bc[pos + 2] == 0 && bc[pos + 3] == REOP_match;
}

static force_inline int re_suffix_run_exec(const REExecContext* s, uint8_t** capture,
    const uint8_t* bc, size_t bc_len, const uint8_t* cptr)
{
    RESrClass lead, run;
    size_t pos = RE_PF_PROLOGUE_LEN, e, alt = 0, end_pos;
    int min, t = s->cbuf_type, step = t == 0 ? 1 : 2;
    BOOL has_lead = FALSE;
    const uint8_t *q, *cbuf = s->cbuf, *cbuf_end = s->cbuf_end;

    if (bc_len < RE_PF_PROLOGUE_LEN + 6 || bc_len > 512 || bc[bc_len - 4] != REOP_line_end || s->capture_count != 1 || !re_pf_is_unanchored(bc, bc_len))
        return -1;
    if (bc[pos] == REOP_split_next_first && pos + 6 <= bc_len && bc[pos + 5] == REOP_line_start) {
        int64_t a = re_pf_jump(bc, pos);
        if (a <= (int64_t)pos + 6 || a > (int64_t)bc_len)
            return -1;
        alt = (size_t)a;
        if (!re_sr_class(bc, bc_len, pos + 6, t, &lead, &e) || !re_sr_loop_back(bc, bc_len, e, pos + 6, TRUE))
            return -1;
        if (e + 10 > bc_len || bc[e + 5] != REOP_goto || e + 10 != alt)
            return -1;
        end_pos = (size_t)re_pf_jump(bc, e + 5);
        if (end_pos + 3 != bc_len || bc[end_pos] != REOP_save_end || bc[end_pos + 1] != 0 || bc[end_pos + 2] != REOP_match)
            return -1;
        has_lead = TRUE;
        pos = alt;
    }
    if (re_sr_class(bc, bc_len, pos, t, &run, &e)) {
        if (!re_sr_loop_back(bc, bc_len, e, pos, FALSE) || !re_sr_tail(bc, bc_len, e + 5))
            return -1;
        if (has_lead && e + 5 + 1 != end_pos)
            return -1;
        min = 1;
    } else if (!has_lead && pos + 5 <= bc_len && (bc[pos] == REOP_split_next_first || bc[pos] == REOP_split_goto_first)
        && re_sr_class(bc, bc_len, pos + 5, t, &run, &e) && e + 5 <= bc_len && bc[e] == REOP_goto
        && re_pf_jump(bc, e) == (int64_t)pos && re_pf_jump(bc, pos) == (int64_t)e + 5 && re_sr_tail(bc, bc_len, e + 5)) {
        min = 0;
    } else {
        return -1;
    }
    if (has_lead && cptr == cbuf && cptr < cbuf_end && re_sr_in(&lead, re_sr_unit(cptr, t))) {
        q = cptr + step;
        while (q < cbuf_end && re_sr_in(&lead, re_sr_unit(q, t)))
            q += step;
        capture[0] = DYN_UNCONST(cptr);
        capture[1] = DYN_UNCONST(q);
        return 1;
    }
    q = cbuf_end;
    while (q > cptr && re_sr_in(&run, re_sr_unit(q - step, t)))
        q -= step;
    if (q == cbuf_end && min > 0)
        return 0;
    capture[0] = DYN_UNCONST(q);
    capture[1] = DYN_UNCONST(cbuf_end);
    return 1;
}
#endif

static uint64_t lre_default_exec_steps = LRE_DEFAULT_EXEC_STEPS;

static uint64_t lre_exec_step_limit(uint64_t steps, int clen)
{
    if (steps == 0)
        return 0;
    return steps + (uint64_t)clen * LRE_EXEC_STEPS_PER_CHAR;
}

void lre_set_exec_step_limit(uint64_t steps)
{
    lre_default_exec_steps = steps;
}

static no_inline intptr_t lre_exec_backtrack_star(REExecContext* s, uint8_t** capture,
    const uint8_t* pc, const uint8_t* cptr)
{
    return lre_exec_backtrack_t(s, capture, pc, cptr, TRUE);
}

static no_inline intptr_t lre_exec_backtrack_plain(REExecContext* s, uint8_t** capture,
    const uint8_t* pc, const uint8_t* cptr)
{
    return lre_exec_backtrack_t(s, capture, pc, cptr, FALSE);
}

static inline intptr_t lre_exec_backtrack(REExecContext* s, uint8_t** capture,
    const uint8_t* pc, const uint8_t* cptr)
{
    if (s->star_loops)
        return lre_exec_backtrack_star(s, capture, pc, cptr);
    return lre_exec_backtrack_plain(s, capture, pc, cptr);
}

int lre_exec(uint8_t** capture,
    const uint8_t* bc_buf, const uint8_t* cbuf, int cindex, int clen,
    int cbuf_type, void* opaque)
{
    return lre_exec_budget(capture, bc_buf, cbuf, cindex, clen, cbuf_type,
        opaque, lre_default_exec_steps);
}

struct LREExecPrep {
    const uint8_t* bc_buf;
    uint8_t key;
    uint8_t rs_known;
    StackElem* stack;
    size_t stack_size;
    REPrefilter pf;
};

static force_inline int lre_exec_impl(uint8_t** capture,
    const uint8_t* bc_buf, const uint8_t* cbuf, int cindex, int clen,
    int cbuf_type, void* opaque, uint64_t steps, LREExecPrep** pxp, uint64_t* used_out)
{
    REExecContext s_s JS_SCRATCH;
    REExecContext* s = &s_s;
    int re_flags, i, ret;
    const uint8_t* cptr;
    LREExecPrep* xp = pxp ? *pxp : NULL;

    re_flags = lre_get_flags(bc_buf);
    s->is_unicode = (re_flags & (LRE_FLAG_UNICODE | LRE_FLAG_UNICODE_SETS)) != 0;
    s->capture_count = bc_buf[RE_HEADER_CAPTURE_COUNT];
    s->star_slot = s->capture_count * 2 + bc_buf[RE_HEADER_REGISTER_COUNT];
    s->star_loops = (get_u32(bc_buf + RE_HEADER_BYTECODE_LEN) & RE_BC_STAR_LOOPS) != 0;
    s->cbuf = cbuf;
    s->cbuf_end = cbuf + ((size_t)clen << cbuf_type);
    s->cbuf_type = cbuf_type;
    if (s->cbuf_type == 1 && s->is_unicode)
        s->cbuf_type = 2;
    s->interrupt_counter = INTERRUPT_COUNTER_INIT;
    s->opaque = opaque;
    s->exec_steps = 0;
    s->step_limit = used_out ? steps : lre_exec_step_limit(steps, clen);

    if (xp && xp->stack) {
        s->stack_buf = xp->stack;
        s->stack_size = xp->stack_size;
    } else {
        s->stack_buf = s->static_stack_buf;
        s->stack_size = countof(s->static_stack_buf);
    }

    if (likely(s->capture_count == 1)) {
        capture[0] = NULL;
        capture[1] = NULL;
    } else {
        for (i = 0; i < s->capture_count * 2; i++)
            capture[i] = NULL;
    }

    cptr = cbuf + (cindex << cbuf_type);
    if (0 < cindex && cindex < clen && s->cbuf_type == 2) {
        const uint16_t* p = (const uint16_t*)cptr;
        if (is_lo_surrogate(*p) && is_hi_surrogate(p[-1])) {
            cptr = (const uint8_t*)(p - 1);
        }
    }

    ret = LRE_RET_MEMORY_ERROR;
#if CONFIG_RE_PREFILTER
    {
        const uint8_t* bc = bc_buf + RE_HEADER_LEN;
        size_t bc_len = get_u32(bc_buf + RE_HEADER_BYTECODE_LEN) & RE_BC_LEN_MASK;
        REPrefilter pf_s JS_SCRATCH;
        REPrefilter* pf = &pf_s;
        REPfCacheEntry* pce = NULL;
        uint32_t pce_gen = 0;
        uint8_t pf_key = 0;
        BOOL rs_known = FALSE;

        ret = re_suffix_run_exec(s, capture, bc, bc_len, cptr);
        if (ret >= 0)
            goto done;
        ret = LRE_RET_MEMORY_ERROR;
        if ((size_t)(s->cbuf_end - cptr) >= (RE_PF_MIN_LEN << s->cbuf_type)) {
            size_t sl = (size_t)(s->cbuf_end - cptr);
            uint8_t key = (uint8_t)(1 | (s->cbuf_type << 1) | ((sl >= RE_PF_CASE_MIN) << 4));
            if (xp && xp->bc_buf == bc_buf && xp->key == key) {
                pf = &xp->pf;
                rs_known = xp->rs_known;
            } else {
                simd_init();
                if (xp) {
                    pf = &xp->pf;
                    re_pf_build(pf, bc, bc_len, s->cbuf_type, s->is_unicode, sl);
                    pf->rs = FALSE;
                    xp->bc_buf = bc_buf;
                    xp->key = key;
                    xp->rs_known = 0;
                } else if (re_pf_cache_worth(bc, bc_len)) {
                    pf->rs = FALSE;
                    pce = re_pf_build_cached(pf, bc, bc_len, s->cbuf_type, s->is_unicode, sl, &rs_known, &pce_gen);
                    pf_key = key;
                } else {
                    pf->rs = FALSE;
                    re_pf_build(pf, bc, bc_len, s->cbuf_type, s->is_unicode, sl);
                    pf_key = key;
                }
            }
        } else {
            pf->kind = RE_PF_NONE;
        }

        if (pf->kind != RE_PF_NONE) {
            BOOL first_attempt = TRUE;
            for (;;) {
                cptr = re_pf_scan(pf, s->cbuf, cptr, s->cbuf_end, s->cbuf_type);
                if (!cptr) {
                    ret = 0;
                    break;
                }
                if (!first_attempt) {
                    for (i = 0; i < s->capture_count * 2; i++)
                        capture[i] = NULL;
                }
                first_attempt = FALSE;

                ret = lre_exec_backtrack(s, capture,
                    bc + RE_PF_SAVE_START, cptr);
                if (ret != 0)
                    break;

                if (cptr >= s->cbuf_end) {
                    ret = 0;
                    break;
                }
                if (!rs_known) {
                    re_pf_run_skip(pf, bc, bc_len, s->cbuf_type);
                    if (xp && pf == &xp->pf)
                        xp->rs_known = 1;
                    else
                        re_pf_cache_put_rs(pce, pce_gen, pf);
                    rs_known = TRUE;
                }
                if (pf->rs && (pf->rs_lead[*cptr >> 3] & (1u << (*cptr & 7)))) {
                    const uint8_t* q = cptr + 1;
                    while (q < s->cbuf_end && (pf->rs_run[*q >> 3] & (1u << (*q & 7))))
                        q++;
                    cptr = q;
                } else {
                    uint32_t c_dummy;
                    GET_CHAR(c_dummy, cptr, s->cbuf_end, s->cbuf_type);
                    (void)c_dummy;
                }
                if (lre_poll_timeout(s)) {
                    ret = LRE_RET_TIMEOUT;
                    break;
                }
            }
            if (pxp && !xp && ret == 1) {
                xp = lre_realloc(opaque, NULL, sizeof(*xp));
                if (xp) {
                    xp->bc_buf = NULL;
                    xp->key = 0;
                    xp->rs_known = 0;
                    xp->stack = NULL;
                    xp->stack_size = 0;
                    if (pf_key) {
                        memcpy(&xp->pf, &pf_s, sizeof(pf_s));
                        xp->bc_buf = bc_buf;
                        xp->key = pf_key;
                        xp->rs_known = rs_known;
                    }
                    *pxp = xp;
                }
            }
            goto done;
        }
    }
#endif
    ret = lre_exec_backtrack(s, capture, bc_buf + RE_HEADER_LEN, cptr);

#if CONFIG_RE_PREFILTER
done:
#endif
    if (s->stack_buf != s->static_stack_buf) {
        if (xp) {
            xp->stack = s->stack_buf;
            xp->stack_size = s->stack_size;
        } else {
            lre_realloc(s->opaque, s->stack_buf, 0);
        }
    }
    if (used_out) {
        uint64_t partial = s->interrupt_counter < INTERRUPT_COUNTER_INIT
            ? (uint64_t)(INTERRUPT_COUNTER_INIT - s->interrupt_counter) : 0u;
        uint64_t total = s->exec_steps + partial;
        *used_out = total ? total : 1u;
    }
    return ret;
}

int lre_exec_budget(uint8_t** capture,
    const uint8_t* bc_buf, const uint8_t* cbuf, int cindex, int clen,
    int cbuf_type, void* opaque, uint64_t steps)
{
    return lre_exec_impl(capture, bc_buf, cbuf, cindex, clen, cbuf_type, opaque, steps, NULL, NULL);
}

int lre_exec_budget_used(uint8_t** capture,
    const uint8_t* bc_buf, const uint8_t* cbuf, int cindex, int clen,
    int cbuf_type, void* opaque, uint64_t steps, uint64_t* used_out)
{
    return lre_exec_impl(capture, bc_buf, cbuf, cindex, clen, cbuf_type, opaque, steps, NULL, used_out);
}

int lre_exec_prep(LREExecPrep** pxp, uint8_t** capture,
    const uint8_t* bc_buf, const uint8_t* cbuf, int cindex, int clen,
    int cbuf_type, void* opaque)
{
    return lre_exec_impl(capture, bc_buf, cbuf, cindex, clen, cbuf_type, opaque, lre_default_exec_steps, pxp, NULL);
}

void lre_exec_prep_free(void* opaque, LREExecPrep* xp)
{
    if (!xp)
        return;
    if (xp->stack)
        lre_realloc(opaque, xp->stack, 0);
    lre_realloc(opaque, xp, 0);
}

int lre_get_alloc_count(const uint8_t* bc_buf)
{
    return bc_buf[RE_HEADER_CAPTURE_COUNT] * 2 + bc_buf[RE_HEADER_REGISTER_COUNT] + ((get_u32(bc_buf + RE_HEADER_BYTECODE_LEN) & RE_BC_STAR_LOOPS) != 0);
}

int lre_get_capture_count(const uint8_t* bc_buf)
{
    return bc_buf[RE_HEADER_CAPTURE_COUNT];
}

int lre_get_flags(const uint8_t* bc_buf)
{
    return get_u16(bc_buf + RE_HEADER_FLAGS);
}

const char* lre_get_groupnames(const uint8_t* bc_buf)
{
    uint32_t re_bytecode_len;
    if ((lre_get_flags(bc_buf) & LRE_FLAG_NAMED_GROUPS) == 0)
        return NULL;
    re_bytecode_len = get_u32(bc_buf + RE_HEADER_BYTECODE_LEN) & RE_BC_LEN_MASK;
    return (const char*)(bc_buf + RE_HEADER_LEN + re_bytecode_len);
}

#ifdef TEST

BOOL lre_check_stack_overflow(void* opaque, size_t alloca_size)
{
    return FALSE;
}

void* lre_realloc(void* opaque, void* ptr, size_t size)
{
    if (size == 0) {
        free(ptr);
        return NULL;
    }
    return realloc(ptr, size);
}

int main(int argc, char** argv)
{
    int len, flags, ret, i;
    uint8_t* bc;
    char error_msg[64];
    uint8_t* capture;
    const char* input;
    int input_len, capture_count;

    if (argc < 4) {
        printf("usage: %s regexp flags input\n", argv[0]);
        return 1;
    }
    flags = (int)strtol(argv[2], NULL, 10);
    bc = lre_compile(&len, error_msg, sizeof(error_msg), argv[1],
        strlen(argv[1]), flags, NULL);
    if (!bc) {
        fprintf(stderr, "error: %s\n", error_msg);
        exit(1);
    }

    input = argv[3];
    input_len = strlen(input);

    capture = malloc(sizeof(capture[0]) * lre_get_alloc_count(bc));
    ret = lre_exec(capture, bc, (uint8_t*)input, 0, input_len, 0, NULL);
    printf("ret=%d\n", ret);
    if (ret == 1) {
        capture_count = lre_get_capture_count(bc);
        for (i = 0; i < 2 * capture_count; i++) {
            uint8_t* ptr;
            ptr = capture[i];
            printf("%d: ", i);
            if (!ptr)
                printf("<nil>");
            else
                printf("%u", (int)(ptr - (uint8_t*)input));
            printf("\n");
        }
    }
    free(capture);
    return 0;
}
#endif
