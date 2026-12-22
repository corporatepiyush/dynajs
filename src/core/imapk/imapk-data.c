#include "../dyn-imapk.h"
#include "imapk-int.h"

#include <string.h>

#define ND(r, i) (&(r)->nodes[i])

static int is_str(const imapk_node_t* d)
{
    return d->type == IMAPK_T_QSTR || d->type == IMAPK_T_LIT;
}

static int is_nstr(const imapk_node_t* d)
{
    return is_str(d) || d->type == IMAPK_T_NIL;
}

static int is_astr(const imapk_node_t* d)
{
    return is_str(d) || d->type == IMAPK_T_NUM || d->type == IMAPK_T_NIL || (d->type == IMAPK_T_ATOM && !(d->fl & (IMAPK_N_WILD | IMAPK_N_SECT)));
}

static int is_atom(const imapk_node_t* d)
{
    return (d->type == IMAPK_T_ATOM && !(d->fl & (IMAPK_N_WILD | IMAPK_N_ASTR | IMAPK_N_SECT))) || d->type == IMAPK_T_NUM || d->type == IMAPK_T_NIL;
}

static int is_n32(const imapk_node_t* d, int nz)
{
    return d->type == IMAPK_T_NUM && d->num <= 4294967295u && (!nz || d->num);
}

static int kw(const imapk_resp_t* r, uint32_t i, const char* w)
{
    const imapk_node_t* d = ND(r, i);
    return (d->type == IMAPK_T_ATOM || d->type == IMAPK_T_NUM || d->type == IMAPK_T_NIL || (d->type == IMAPK_T_QSTR && !(d->fl & IMAPK_N_ESC)))
        && imapk__ci(r->base + d->off, d->len, w);
}

static int all_sp(const imapk_resp_t* r, uint32_t list)
{
    uint32_t i = list + 1, k;
    for (k = 0; k < ND(r, list)->nkids; k++, i = ND(r, i)->end)
        if (ND(r, i)->fl & IMAPK_N_NOSP)
            return 0;
    return 1;
}

static int flag_list(const imapk_resp_t* r, uint32_t list, int star)
{
    uint32_t i = list + 1, k;
    if (ND(r, list)->type != IMAPK_T_LIST || !all_sp(r, list))
        return 0;
    for (k = 0; k < ND(r, list)->nkids; k++, i = ND(r, i)->end) {
        const imapk_node_t* d = ND(r, i);
        if (d->type == IMAPK_T_FLAG) {
            if (!star && d->len == 2 && r->base[d->off + 1] == '*')
                return 0;
        } else if (!is_atom(d))
            return 0;
    }
    return 1;
}

static int seq_node(const imapk_resp_t* r, uint32_t i, unsigned fl, uint64_t* total)
{
    const imapk_node_t* d = ND(r, i);
    imapk_range_t rg[64];
    size_t cnt, k;
    if (d->type != IMAPK_T_NUM && (d->type != IMAPK_T_ATOM || (d->fl & (IMAPK_N_ASTR | IMAPK_N_SECT))))
        return 0;
    if (imapk_seqset_parse((const char*)r->base + d->off, d->len, fl, rg, 64, &cnt) != IMAPK_OK)
        return 0;
    if (total) {
        const uint8_t* s = r->base + d->off;
        size_t q = 0;
        *total = 0;
        while (q < d->len) {
            uint64_t v[2] = { 0, 0 };
            int h = 0;
            for (; q < d->len && s[q] != ','; q++) {
                if (s[q] == ':')
                    h = 1;
                else
                    v[h] = v[h] * 10 + (uint64_t)(s[q] - '0');
            }
            if (!h)
                v[1] = v[0];
            *total += (v[1] > v[0] ? v[1] - v[0] : v[0] - v[1]) + 1u;
            q++;
        }
    }
    (void)k;
    return 1;
}

int imapk__check_code(imapk_parser_t* p)
{
    const imapk_resp_t* r = &p->resp;
    uint32_t c0 = r->cfirst, n = r->cnitems, c1, c2;
    uint64_t a, b;
    imapk_resp_t* w = &p->resp;
    switch (r->code) {
    case IMAPK_C_NONE:
    case IMAPK_C_OTHER:
        return IMAPK_OK;
    case IMAPK_C_CAPABILITY:
        for (a = 0, c1 = c0; a < n; a++, c1 = ND(r, c1)->end)
            if (!is_atom(ND(r, c1)))
                return IMAPK_EBAD;
        return n ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_C_PERMANENTFLAGS:
        return n == 1 && flag_list(r, c0, 1) ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_C_UIDNEXT:
    case IMAPK_C_UIDVALIDITY:
    case IMAPK_C_UNSEEN:
    case IMAPK_C_HIGHESTMODSEQ:
        if (n != 1 || ND(r, c0)->type != IMAPK_T_NUM || !ND(r, c0)->num || (r->code != IMAPK_C_HIGHESTMODSEQ && !is_n32(ND(r, c0), 1)))
            return IMAPK_EBAD;
        w->cnum = ND(r, c0)->num;
        return IMAPK_OK;
    case IMAPK_C_APPENDUID:
        if (n != 2 || !is_n32(ND(r, c0), 1) || !seq_node(r, ND(r, c0)->end, 0, NULL))
            return IMAPK_EBAD;
        w->cnum = ND(r, c0)->num;
        return IMAPK_OK;
    case IMAPK_C_COPYUID:
        if (n != 3 || !is_n32(ND(r, c0), 1))
            return IMAPK_EBAD;
        c1 = ND(r, c0)->end;
        c2 = ND(r, c1)->end;
        if (!seq_node(r, c1, 0, &a) || !seq_node(r, c2, 0, &b) || a != b)
            return IMAPK_EBAD;
        w->cnum = ND(r, c0)->num;
        return IMAPK_OK;
    case IMAPK_C_MODIFIED:
        return n == 1 && seq_node(r, c0, 0, NULL) ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_C_BADCHARSET:
        if (!n)
            return IMAPK_OK;
        if (n != 1)
            return IMAPK_EBAD;
        if (is_atom(ND(r, c0)) || is_str(ND(r, c0)))
            return IMAPK_OK;
        if (ND(r, c0)->type != IMAPK_T_LIST || !ND(r, c0)->nkids || !all_sp(r, c0))
            return IMAPK_EBAD;
        for (a = 0, c1 = c0 + 1; a < ND(r, c0)->nkids; a++, c1 = ND(r, c1)->end)
            if (!is_atom(ND(r, c1)) && !is_str(ND(r, c1)))
                return IMAPK_EBAD;
        return IMAPK_OK;
    case IMAPK_C_ALERT:
    case IMAPK_C_CLOSED:
    case IMAPK_C_NOMODSEQ:
    case IMAPK_C_PARSE:
    case IMAPK_C_READ_ONLY:
    case IMAPK_C_READ_WRITE:
    case IMAPK_C_TRYCREATE:
    case IMAPK_C_UIDNOTSTICKY:
    case IMAPK_C_SIMPLE:
        return r->cargn ? IMAPK_EBAD : IMAPK_OK;
    default:
        return IMAPK_EBAD;
    }
}

static int param(const imapk_resp_t* r, uint32_t i)
{
    const imapk_node_t* d = ND(r, i);
    uint32_t k, j;
    if (d->type == IMAPK_T_NIL)
        return 1;
    if (d->type != IMAPK_T_LIST || !d->nkids || (d->nkids & 1u) || !all_sp(r, i))
        return 0;
    for (k = 0, j = i + 1; k < d->nkids; k++, j = ND(r, j)->end)
        if (!is_str(ND(r, j)))
            return 0;
    return 1;
}

static int body_ext(const imapk_resp_t* r, uint32_t i)
{
    const imapk_node_t* d = ND(r, i);
    uint32_t k, j;
    if (is_nstr(d) || d->type == IMAPK_T_NUM)
        return 1;
    if (d->type != IMAPK_T_LIST || !d->nkids || !all_sp(r, i))
        return 0;
    for (k = 0, j = i + 1; k < d->nkids; k++, j = ND(r, j)->end)
        if (!body_ext(r, j))
            return 0;
    return 1;
}

static int ext_tail(const imapk_resp_t* r, uint32_t j, uint32_t end)
{
    const imapk_node_t* d;
    uint32_t k, q;
    if (j >= end)
        return 1;
    d = ND(r, j);
    if (d->type == IMAPK_T_LIST) {
        if (d->nkids != 2 || !all_sp(r, j) || !is_str(ND(r, j + 1)) || !param(r, ND(r, j + 1)->end))
            return 0;
    } else if (d->type != IMAPK_T_NIL)
        return 0;
    if ((j = d->end) >= end)
        return 1;
    d = ND(r, j);
    if (d->type == IMAPK_T_LIST) {
        if (!d->nkids || !all_sp(r, j))
            return 0;
        for (k = 0, q = j + 1; k < d->nkids; k++, q = ND(r, q)->end)
            if (!is_str(ND(r, q)))
                return 0;
    } else if (!is_nstr(d))
        return 0;
    if ((j = d->end) >= end)
        return 1;
    if (!is_nstr(ND(r, j)))
        return 0;
    for (j = ND(r, j)->end; j < end; j = ND(r, j)->end)
        if (!body_ext(r, j))
            return 0;
    return 1;
}

int imapk_envelope_check(const imapk_resp_t* r, uint32_t node)
{
    const imapk_node_t* d = ND(r, node);
    uint32_t k, j, a, q;
    if (d->type != IMAPK_T_LIST || d->nkids != 10 || !all_sp(r, node))
        return IMAPK_EBAD;
    for (k = 0, j = node + 1; k < 10; k++, j = ND(r, j)->end) {
        const imapk_node_t* f = ND(r, j);
        if (k < 2 || k > 7) {
            if (!is_nstr(f))
                return IMAPK_EBAD;
            continue;
        }
        if (f->type == IMAPK_T_NIL)
            continue;
        if (f->type != IMAPK_T_LIST || !f->nkids)
            return IMAPK_EBAD;
        for (a = 0, q = j + 1; a < f->nkids; a++, q = ND(r, q)->end) {
            uint32_t z, y;
            if (ND(r, q)->type != IMAPK_T_LIST || ND(r, q)->nkids != 4 || !all_sp(r, q))
                return IMAPK_EBAD;
            for (z = 0, y = q + 1; z < 4; z++, y = ND(r, y)->end)
                if (!is_nstr(ND(r, y)))
                    return IMAPK_EBAD;
        }
    }
    return IMAPK_OK;
}

int imapk_body_check(const imapk_resp_t* r, uint32_t node, int ext)
{
    const imapk_node_t* d = ND(r, node);
    uint32_t j, end, k, n, kid[10];
    if (d->type != IMAPK_T_LIST || !d->nkids)
        return IMAPK_EBAD;
    end = d->end;
    j = node + 1;
    if (ND(r, j)->type == IMAPK_T_LIST) {
        while (j < end && ND(r, j)->type == IMAPK_T_LIST) {
            if (imapk_body_check(r, j, ext) != IMAPK_OK)
                return IMAPK_EBAD;
            j = ND(r, j)->end;
        }
        if (j >= end || !is_str(ND(r, j)) || (ND(r, j)->fl & IMAPK_N_NOSP))
            return IMAPK_EBAD;
        for (k = ND(r, j)->end; k < end; k = ND(r, k)->end)
            if (ND(r, k)->fl & IMAPK_N_NOSP)
                return IMAPK_EBAD;
        if ((j = ND(r, j)->end) >= end)
            return IMAPK_OK;
        if (!ext || !param(r, j))
            return IMAPK_EBAD;
        return ext_tail(r, ND(r, j)->end, end) ? IMAPK_OK : IMAPK_EBAD;
    }
    if (!all_sp(r, node) || d->nkids < 7)
        return IMAPK_EBAD;
    for (k = 0; k < 10 && k < d->nkids; k++, j = ND(r, j)->end)
        kid[k] = j;
    if (!is_str(ND(r, kid[0])) || !is_str(ND(r, kid[1])) || !param(r, kid[2]) || !is_nstr(ND(r, kid[3])) || !is_nstr(ND(r, kid[4]))
        || !is_str(ND(r, kid[5])) || !is_n32(ND(r, kid[6]), 0))
        return IMAPK_EBAD;
    n = 7;
    if (kw(r, kid[0], "TEXT")) {
        if (d->nkids < 8 || !is_n32(ND(r, kid[7]), 0))
            return IMAPK_EBAD;
        n = 8;
    } else if (kw(r, kid[0], "MESSAGE") && (kw(r, kid[1], "RFC822") || kw(r, kid[1], "GLOBAL"))) {
        if (d->nkids < 10 || imapk_envelope_check(r, kid[7]) != IMAPK_OK || imapk_body_check(r, kid[8], ext) != IMAPK_OK
            || !is_n32(ND(r, kid[9]), 0))
            return IMAPK_EBAD;
        n = 10;
    }
    if (d->nkids == n)
        return IMAPK_OK;
    for (j = node + 1, k = 0; k < n; k++)
        j = ND(r, j)->end;
    if (!ext || !is_nstr(ND(r, j)))
        return IMAPK_EBAD;
    return ext_tail(r, ND(r, j)->end, end) ? IMAPK_OK : IMAPK_EBAD;
}

static int dig2(const uint8_t* s)
{
    return s[0] >= '0' && s[0] <= '9' && s[1] >= '0' && s[1] <= '9' ? (s[0] - '0') * 10 + (s[1] - '0') : -1;
}

static int64_t days_civil(int64_t y, int m, int d)
{
    int64_t era, yoe, doy, doe;
    y -= m <= 2;
    era = (y >= 0 ? y : y - 399) / 400;
    yoe = y - era * 400;
    doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

static const char mon_tab[] = "JanFebMarAprMayJunJulAugSepOctNovDec";

static int mdays(int y, int m)
{
    static const int md[] = { 31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31 };
    return m == 2 && ((y % 4 == 0 && y % 100 != 0) || y % 400 == 0) ? 29 : md[m - 1];
}

int imapk_datetime_parse(const char* str, size_t n, int64_t* unix_sec, int* tz_min)
{
    const uint8_t* s = (const uint8_t*)str;
    int d, m, y, hh, mi, ss, zh, zm, k;
    if (n != 26 || s[2] != '-' || s[6] != '-' || s[11] != ' ' || s[14] != ':' || s[17] != ':' || s[20] != ' '
        || (s[21] != '+' && s[21] != '-'))
        return IMAPK_EBAD;
    d = s[0] == ' ' ? (s[1] >= '1' && s[1] <= '9' ? s[1] - '0' : -1) : dig2(s);
    for (m = 0, k = 0; k < 12; k++)
        if (!memcmp(s + 3, mon_tab + 3 * k, 3))
            m = k + 1;
    y = dig2(s + 7) * 100 + dig2(s + 9);
    hh = dig2(s + 12);
    mi = dig2(s + 15);
    ss = dig2(s + 18);
    zh = dig2(s + 22);
    zm = dig2(s + 24);
    if (dig2(s + 7) < 0 || dig2(s + 9) < 0 || !m || d < 1 || d > mdays(y, m) || hh < 0 || hh > 23 || mi < 0 || mi > 59 || ss < 0
        || ss > 60 || zh < 0 || zh > 23 || zm < 0 || zm > 59)
        return IMAPK_EBAD;
    *tz_min = (s[21] == '-' ? -1 : 1) * (zh * 60 + zm);
    *unix_sec = days_civil(y, m, d) * 86400 + hh * 3600 + mi * 60 + ss - (int64_t)*tz_min * 60;
    return IMAPK_OK;
}

static int sect_ok(const imapk_resp_t* r, uint32_t name, int binary)
{
    const imapk_node_t* d = ND(r, name);
    const uint8_t* s;
    size_t n, i = 0, t;
    uint32_t k0 = name + 1;
    int part = 0;
    if (!d->nkids)
        return 1;
    if (!is_atom(ND(r, k0)))
        return 0;
    s = r->base + ND(r, k0)->off;
    n = ND(r, k0)->len;
    while (i < n && s[i] >= '1' && s[i] <= '9') {
        while (i < n && s[i] >= '0' && s[i] <= '9')
            i++;
        part = 1;
        if (i == n)
            break;
        if (s[i] != '.')
            return 0;
        i++;
    }
    if (i == n) {
        if (!part)
            return 0;
        return d->nkids == 1;
    }
    if (binary)
        return 0;
    t = n - i;
    if (imapk__ci(s + i, t, "HEADER") || imapk__ci(s + i, t, "TEXT") || (part && imapk__ci(s + i, t, "MIME")))
        return d->nkids == 1;
    if (imapk__ci(s + i, t, "HEADER.FIELDS") || imapk__ci(s + i, t, "HEADER.FIELDS.NOT")) {
        uint32_t l = ND(r, k0)->end, k, q;
        if (d->nkids != 2 || ND(r, l)->type != IMAPK_T_LIST || !ND(r, l)->nkids || !all_sp(r, l) || (ND(r, l)->fl & IMAPK_N_NOSP))
            return 0;
        for (k = 0, q = l + 1; k < ND(r, l)->nkids; k++, q = ND(r, q)->end)
            if (!is_astr(ND(r, q)))
                return 0;
        return 1;
    }
    return 0;
}

int imapk_fetch_next(const imapk_resp_t* r, uint32_t* it, imapk_att_t* a)
{
    uint32_t list = r->first, name, val;
    const imapk_node_t *dn, *dv;
    const uint8_t* s;
    size_t n;
    if (r->data != IMAPK_D_FETCH || r->nitems != 1 || ND(r, list)->type != IMAPK_T_LIST)
        return IMAPK_EBAD;
    if (!*it)
        *it = list + 1;
    if (*it >= ND(r, list)->end)
        return 0;
    name = *it;
    dn = ND(r, name);
    val = dn->end;
    if (val >= ND(r, list)->end || dn->type != IMAPK_T_ATOM || (dn->fl & (IMAPK_N_ASTR | IMAPK_N_WILD)))
        return IMAPK_EBAD;
    dv = ND(r, val);
    *it = dv->end;
    memset(a, 0, sizeof *a);
    a->name = name;
    a->value = val;
    s = r->base + dn->off;
    n = dn->len;
    if (dn->fl & IMAPK_N_SECT) {
        if (imapk__ci(s, n, "BODY")) {
            a->kind = IMAPK_A_BODY_SECTION;
            return sect_ok(r, name, 0) && is_nstr(dv) ? 1 : IMAPK_EBAD;
        }
        if (imapk__ci(s, n, "BINARY")) {
            a->kind = IMAPK_A_BINARY;
            return sect_ok(r, name, 1) && (is_nstr(dv) || dv->type == IMAPK_T_LIT8) ? 1 : IMAPK_EBAD;
        }
        if (imapk__ci(s, n, "BINARY.SIZE") && !(dn->fl & IMAPK_N_ORIGIN)) {
            a->kind = IMAPK_A_BINARY_SIZE;
            a->num = dv->num;
            return sect_ok(r, name, 1) && is_n32(dv, 0) ? 1 : IMAPK_EBAD;
        }
        return IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "FLAGS")) {
        a->kind = IMAPK_A_FLAGS;
        return flag_list(r, val, 0) ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "UID")) {
        a->kind = IMAPK_A_UID;
        a->num = dv->num;
        return is_n32(dv, 1) ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "INTERNALDATE")) {
        int64_t u;
        int z;
        a->kind = IMAPK_A_INTERNALDATE;
        if (dv->type != IMAPK_T_QSTR || imapk_datetime_parse((const char*)r->base + dv->off, dv->len, &u, &z) != IMAPK_OK)
            return IMAPK_EBAD;
        a->num = (uint64_t)u;
        return 1;
    }
    if (imapk__ci(s, n, "RFC822.SIZE")) {
        a->kind = IMAPK_A_RFC822_SIZE;
        a->num = dv->num;
        return dv->type == IMAPK_T_NUM ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "ENVELOPE")) {
        a->kind = IMAPK_A_ENVELOPE;
        return imapk_envelope_check(r, val) == IMAPK_OK ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "BODYSTRUCTURE") || imapk__ci(s, n, "BODY")) {
        int ext = n == 13;
        a->kind = ext ? IMAPK_A_BODYSTRUCTURE : IMAPK_A_BODY;
        return imapk_body_check(r, val, ext) == IMAPK_OK ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "MODSEQ")) {
        a->kind = IMAPK_A_MODSEQ;
        if (dv->type != IMAPK_T_LIST || dv->nkids != 1 || ND(r, val + 1)->type != IMAPK_T_NUM || !ND(r, val + 1)->num)
            return IMAPK_EBAD;
        a->num = ND(r, val + 1)->num;
        return 1;
    }
    if (imapk__ci(s, n, "RFC822") || imapk__ci(s, n, "RFC822.HEADER") || imapk__ci(s, n, "RFC822.TEXT")) {
        a->kind = n == 6 ? IMAPK_A_RFC822 : n == 13 ? IMAPK_A_RFC822_HEADER : IMAPK_A_RFC822_TEXT;
        return is_nstr(dv) ? 1 : IMAPK_EBAD;
    }
    if (imapk__ci(s, n, "BODY.PEEK") || imapk__ci(s, n, "BINARY.PEEK") || imapk__ci(s, n, "BINARY") || imapk__ci(s, n, "BINARY.SIZE"))
        return IMAPK_EBAD;
    a->kind = IMAPK_A_OTHER;
    return 1;
}

static int status_list(const imapk_resp_t* r, uint32_t l)
{
    const imapk_node_t* d = ND(r, l);
    uint32_t k, j;
    if (d->type != IMAPK_T_LIST || (d->nkids & 1u) || !all_sp(r, l))
        return 0;
    for (k = 0, j = l + 1; k < d->nkids; k += 2) {
        uint32_t v = ND(r, j)->end;
        const imapk_node_t* dv = ND(r, v);
        if (!is_atom(ND(r, j)))
            return 0;
        if (kw(r, j, "MESSAGES") || kw(r, j, "UNSEEN") || kw(r, j, "DELETED") || kw(r, j, "RECENT")) {
            if (!is_n32(dv, 0))
                return 0;
        } else if (kw(r, j, "UIDNEXT") || kw(r, j, "UIDVALIDITY")) {
            if (!is_n32(dv, 1))
                return 0;
        } else if (kw(r, j, "SIZE") || kw(r, j, "HIGHESTMODSEQ")) {
            if (dv->type != IMAPK_T_NUM)
                return 0;
        }
        j = dv->end;
    }
    return 1;
}

static int delim_ok(const imapk_resp_t* r, uint32_t i)
{
    const imapk_node_t* d = ND(r, i);
    return d->type == IMAPK_T_NIL || (d->type == IMAPK_T_QSTR && (d->len == 1 || (d->len == 2 && (d->fl & IMAPK_N_ESC))));
}

static int ns_list(const imapk_resp_t* r, uint32_t i)
{
    const imapk_node_t* d = ND(r, i);
    uint32_t k, j;
    if (d->type == IMAPK_T_NIL)
        return 1;
    if (d->type != IMAPK_T_LIST || !d->nkids)
        return 0;
    for (k = 0, j = i + 1; k < d->nkids; k++, j = ND(r, j)->end) {
        const imapk_node_t* e = ND(r, j);
        uint32_t a, q;
        if (e->type != IMAPK_T_LIST || e->nkids < 2 || ((e->nkids - 2) & 1u) || !all_sp(r, j) || !is_str(ND(r, j + 1))
            || !delim_ok(r, ND(r, j + 1)->end))
            return 0;
        for (a = 2, q = ND(r, ND(r, j + 1)->end)->end; a < e->nkids; a += 2) {
            uint32_t l = ND(r, q)->end, z, y;
            if (!is_str(ND(r, q)) || ND(r, l)->type != IMAPK_T_LIST || !ND(r, l)->nkids || !all_sp(r, l))
                return 0;
            for (z = 0, y = l + 1; z < ND(r, l)->nkids; z++, y = ND(r, y)->end)
                if (!is_str(ND(r, y)))
                    return 0;
            q = ND(r, l)->end;
        }
    }
    return 1;
}

int imapk__check_data(imapk_parser_t* p)
{
    const imapk_resp_t* r = &p->resp;
    uint32_t i = r->first, n = r->nitems, k, j;
    imapk_att_t a;
    int rc;
    switch (r->data) {
    case IMAPK_D_NONE:
    case IMAPK_D_OTHER:
        return IMAPK_OK;
    case IMAPK_D_CAPABILITY:
    case IMAPK_D_ENABLED:
        for (k = 0, j = i; k < n; k++, j = ND(r, j)->end)
            if (!is_atom(ND(r, j)))
                return IMAPK_EBAD;
        return n || r->data == IMAPK_D_ENABLED ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_D_FLAGS:
        return n == 1 && flag_list(r, i, 0) ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_D_LIST:
    case IMAPK_D_LSUB:
        if ((n != 3 && n != 4) || ND(r, i)->type != IMAPK_T_LIST || !all_sp(r, i))
            return IMAPK_EBAD;
        for (k = 0, j = i + 1; k < ND(r, i)->nkids; k++, j = ND(r, j)->end)
            if (ND(r, j)->type != IMAPK_T_FLAG || ND(r, j)->len < 2 || r->base[ND(r, j)->off + 1] == '*')
                return IMAPK_EBAD;
        j = ND(r, i)->end;
        if (!delim_ok(r, j) || !is_astr(ND(r, ND(r, j)->end)))
            return IMAPK_EBAD;
        if (n == 4) {
            j = ND(r, ND(r, j)->end)->end;
            if (ND(r, j)->type != IMAPK_T_LIST || !ND(r, j)->nkids || (ND(r, j)->nkids & 1u) || !all_sp(r, j))
                return IMAPK_EBAD;
            for (k = 0, i = j + 1; k < ND(r, j)->nkids; k += 2, i = ND(r, ND(r, i)->end)->end)
                if (!is_astr(ND(r, i)))
                    return IMAPK_EBAD;
        }
        return IMAPK_OK;
    case IMAPK_D_STATUS:
        return n == 2 && is_astr(ND(r, i)) && status_list(r, ND(r, i)->end) ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_D_ESEARCH:
        k = 0;
        j = i;
        if (n && ND(r, j)->type == IMAPK_T_LIST) {
            if (ND(r, j)->nkids != 2 || !all_sp(r, j) || !kw(r, j + 1, "TAG") || !is_str(ND(r, ND(r, j + 1)->end)))
                return IMAPK_EBAD;
            j = ND(r, j)->end;
            k++;
        }
        if (k < n && kw(r, j, "UID")) {
            j = ND(r, j)->end;
            k++;
        }
        if ((n - k) & 1u)
            return IMAPK_EBAD;
        for (; k < n; k += 2) {
            uint32_t v = ND(r, j)->end;
            if (!is_atom(ND(r, j)) || ND(r, j)->type == IMAPK_T_NUM)
                return IMAPK_EBAD;
            if ((kw(r, j, "MIN") || kw(r, j, "MAX")) && !is_n32(ND(r, v), 1))
                return IMAPK_EBAD;
            if (kw(r, j, "COUNT") && !is_n32(ND(r, v), 0))
                return IMAPK_EBAD;
            if (kw(r, j, "ALL") && !seq_node(r, v, IMAPK_SEQ_STAR, NULL))
                return IMAPK_EBAD;
            if (kw(r, j, "MODSEQ") && (ND(r, v)->type != IMAPK_T_NUM || !ND(r, v)->num))
                return IMAPK_EBAD;
            j = ND(r, v)->end;
        }
        return IMAPK_OK;
    case IMAPK_D_SEARCH:
        for (k = 0, j = i; k < n; k++, j = ND(r, j)->end) {
            if (k == n - 1 && ND(r, j)->type == IMAPK_T_LIST) {
                if (ND(r, j)->nkids != 2 || !all_sp(r, j) || !kw(r, j + 1, "MODSEQ") || ND(r, j + 2)->type != IMAPK_T_NUM || !ND(r, j + 2)->num)
                    return IMAPK_EBAD;
            } else if (!is_n32(ND(r, j), 1))
                return IMAPK_EBAD;
        }
        return IMAPK_OK;
    case IMAPK_D_NAMESPACE:
        if (n != 3)
            return IMAPK_EBAD;
        for (k = 0, j = i; k < 3; k++, j = ND(r, j)->end)
            if (!ns_list(r, j))
                return IMAPK_EBAD;
        return IMAPK_OK;
    case IMAPK_D_ID:
        if (n != 1)
            return IMAPK_EBAD;
        if (ND(r, i)->type == IMAPK_T_NIL)
            return IMAPK_OK;
        if (ND(r, i)->type != IMAPK_T_LIST || (ND(r, i)->nkids & 1u) || ND(r, i)->nkids > 60 || !all_sp(r, i))
            return IMAPK_EBAD;
        for (k = 0, j = i + 1; k < ND(r, i)->nkids; k++, j = ND(r, j)->end)
            if (!((k & 1u) ? is_nstr(ND(r, j)) : is_str(ND(r, j))))
                return IMAPK_EBAD;
        return IMAPK_OK;
    case IMAPK_D_VANISHED:
        j = i;
        if (n == 2) {
            if (ND(r, j)->type != IMAPK_T_LIST || ND(r, j)->nkids != 1 || !kw(r, j + 1, "EARLIER"))
                return IMAPK_EBAD;
            j = ND(r, j)->end;
        } else if (n != 1)
            return IMAPK_EBAD;
        return seq_node(r, j, 0, NULL) ? IMAPK_OK : IMAPK_EBAD;
    case IMAPK_D_EXISTS:
    case IMAPK_D_RECENT:
        return n ? IMAPK_EBAD : IMAPK_OK;
    case IMAPK_D_EXPUNGE:
        return n || !r->num ? IMAPK_EBAD : IMAPK_OK;
    case IMAPK_D_FETCH:
        if (n != 1 || !r->num || ND(r, i)->type != IMAPK_T_LIST || !ND(r, i)->nkids || (ND(r, i)->nkids & 1u) || !all_sp(r, i))
            return IMAPK_EBAD;
        k = 0;
        while ((rc = imapk_fetch_next(r, &k, &a)) == 1)
            ;
        return rc == 0 ? IMAPK_OK : IMAPK_EBAD;
    default:
        return IMAPK_EBAD;
    }
}

int imapk_seqset_parse(const char* str, size_t n, unsigned fl, imapk_range_t* out, size_t cap, size_t* count)
{
    const uint8_t* s = (const uint8_t*)str;
    size_t i = 0, cnt = 0;
    *count = 0;
    if ((fl & IMAPK_SEQ_DOLLAR) && n == 1 && s[0] == '$')
        return IMAPK_SEQ_LAST;
    if (!n)
        return IMAPK_EBAD;
    for (;;) {
        uint32_t v[2] = { 0, 0 };
        int h;
        for (h = 0; h < 2; h++) {
            if (i < n && s[i] == '*' && (fl & IMAPK_SEQ_STAR))
                i++;
            else {
                uint64_t x = 0;
                size_t st = i;
                if (i >= n || s[i] < '1' || s[i] > '9')
                    return IMAPK_EBAD;
                while (i < n && s[i] >= '0' && s[i] <= '9') {
                    x = x * 10 + (uint64_t)(s[i++] - '0');
                    if (x > 4294967295u || i - st > 10)
                        return IMAPK_EBAD;
                }
                v[h] = (uint32_t)x;
            }
            if (h || i >= n || s[i] != ':')
                break;
            i++;
        }
        if (cnt < cap) {
            out[cnt].lo = v[0];
            out[cnt].hi = h ? v[1] : v[0];
        }
        cnt++;
        if (i == n)
            break;
        if (s[i] != ',')
            return IMAPK_EBAD;
        i++;
    }
    *count = cnt;
    return IMAPK_OK;
}

int imapk_seqset_has(const imapk_range_t* r, size_t n, uint32_t x, uint32_t star)
{
    size_t k;
    for (k = 0; k < n; k++) {
        uint32_t a = r[k].lo ? r[k].lo : star, b = r[k].hi ? r[k].hi : star;
        if ((a <= b && a <= x && x <= b) || (b < a && b <= x && x <= a))
            return 1;
    }
    return 0;
}
