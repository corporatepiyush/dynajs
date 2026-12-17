#include "../dyn-smppk.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    char k;
    uint8_t slot, max;
} op_t;

#define OP_S(slot, max) { 'S', slot, max }
#define OP_I(slot) { 'I', slot, 0 }
#define OP_T(slot) { 'T', slot, 0 }
#define OP_M { 'M', 0, 0 }
#define OP_D { 'D', 0, 0 }
#define OP_U { 'U', 0, 0 }

#define DEC_CSTR_MAX 255u

static const op_t ops_bind[] = { OP_S(SS_SYSID, 16), OP_S(SS_PASSWORD, 9), OP_S(SS_SYSTYPE, 13), OP_I(SV_VERSION), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_RANGE, 41) };
static const op_t ops_bind_resp[] = { OP_S(SS_SYSID, 16) };
static const op_t ops_outbind[] = { OP_S(SS_SYSID, 16), OP_S(SS_PASSWORD, 9) };
static const op_t ops_submit[] = { OP_S(SS_SVC, 6), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 21), OP_I(SV_DSTTON), OP_I(SV_DSTNPI), OP_S(SS_DST, 21), OP_I(SV_ESM), OP_I(SV_PROTO), OP_I(SV_PRIO),
    OP_T(SS_SCHED), OP_T(SS_VALID), OP_I(SV_REGDLV), OP_I(SV_REPL), OP_I(SV_DC), OP_I(SV_DEFMSG), OP_M };
static const op_t ops_msgid_resp[] = { OP_S(SS_MSGID, 65) };
static const op_t ops_multi[] = { OP_S(SS_SVC, 6), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 21), OP_D, OP_I(SV_ESM), OP_I(SV_PROTO), OP_I(SV_PRIO),
    OP_T(SS_SCHED), OP_T(SS_VALID), OP_I(SV_REGDLV), OP_I(SV_REPL), OP_I(SV_DC), OP_I(SV_DEFMSG), OP_M };
static const op_t ops_multi_resp[] = { OP_S(SS_MSGID, 65), OP_U };
static const op_t ops_query[] = { OP_S(SS_MSGID, 65), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 21) };
static const op_t ops_query_resp[] = { OP_S(SS_MSGID, 65), OP_T(SS_FINAL), OP_I(SV_STATE), OP_I(SV_ERRCODE) };
static const op_t ops_cancel[] = { OP_S(SS_SVC, 6), OP_S(SS_MSGID, 65), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 21), OP_I(SV_DSTTON), OP_I(SV_DSTNPI), OP_S(SS_DST, 21) };
static const op_t ops_replace[] = { OP_S(SS_MSGID, 65), OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 21), OP_T(SS_SCHED), OP_T(SS_VALID), OP_I(SV_REGDLV), OP_I(SV_DEFMSG), OP_M };
static const op_t ops_alert[] = { OP_I(SV_SRCTON), OP_I(SV_SRCNPI), OP_S(SS_SRC, 65), OP_I(SV_ESMETON), OP_I(SV_ESMENPI), OP_S(SS_ESME, 65) };

typedef struct {
    uint32_t id;
    const char* name;
    const op_t* ops;
    uint8_t nops;
} cmd_t;

#define NOPS(a) ((uint8_t)(sizeof(a) / sizeof((a)[0])))
#define C(id, name, ops) { id, name, ops, NOPS(ops) }
#define CN(id, name) { id, name, NULL, 0 }

static const cmd_t cmds[] = {
    C(SMPPK_BIND_RECEIVER, "bind_receiver", ops_bind),
    C(SMPPK_BIND_TRANSMITTER, "bind_transmitter", ops_bind),
    C(SMPPK_BIND_TRANSCEIVER, "bind_transceiver", ops_bind),
    C(SMPPK_BIND_RECEIVER | SMPPK_RESP, "bind_receiver_resp", ops_bind_resp),
    C(SMPPK_BIND_TRANSMITTER | SMPPK_RESP, "bind_transmitter_resp", ops_bind_resp),
    C(SMPPK_BIND_TRANSCEIVER | SMPPK_RESP, "bind_transceiver_resp", ops_bind_resp),
    C(SMPPK_OUTBIND, "outbind", ops_outbind),
    C(SMPPK_SUBMIT_SM, "submit_sm", ops_submit),
    C(SMPPK_SUBMIT_SM | SMPPK_RESP, "submit_sm_resp", ops_msgid_resp),
    C(SMPPK_DELIVER_SM, "deliver_sm", ops_submit),
    C(SMPPK_DELIVER_SM | SMPPK_RESP, "deliver_sm_resp", ops_msgid_resp),
    C(SMPPK_SUBMIT_MULTI, "submit_multi", ops_multi),
    C(SMPPK_SUBMIT_MULTI | SMPPK_RESP, "submit_multi_resp", ops_multi_resp),
    C(SMPPK_QUERY_SM, "query_sm", ops_query),
    C(SMPPK_QUERY_SM | SMPPK_RESP, "query_sm_resp", ops_query_resp),
    C(SMPPK_CANCEL_SM, "cancel_sm", ops_cancel),
    CN(SMPPK_CANCEL_SM | SMPPK_RESP, "cancel_sm_resp"),
    C(SMPPK_REPLACE_SM, "replace_sm", ops_replace),
    CN(SMPPK_REPLACE_SM | SMPPK_RESP, "replace_sm_resp"),
    CN(SMPPK_ENQUIRE_LINK, "enquire_link"),
    CN(SMPPK_ENQUIRE_LINK | SMPPK_RESP, "enquire_link_resp"),
    CN(SMPPK_UNBIND, "unbind"),
    CN(SMPPK_UNBIND | SMPPK_RESP, "unbind_resp"),
    CN(SMPPK_GENERIC_NACK, "generic_nack"),
    C(SMPPK_ALERT_NOTIFICATION, "alert_notification", ops_alert),
};

static const cmd_t* cmd_find(uint32_t id)
{
    size_t i;
    for (i = 0; i < sizeof cmds / sizeof cmds[0]; i++)
        if (cmds[i].id == id)
            return &cmds[i];
    return NULL;
}

const char* smppk_command_name(uint32_t id)
{
    const cmd_t* c = cmd_find(id);
    return c ? c->name : NULL;
}

static const struct {
    uint32_t code;
    const char* name;
} statuses[] = {
    { 0x00, "ESME_ROK" }, { 0x01, "ESME_RINVMSGLEN" }, { 0x02, "ESME_RINVCMDLEN" }, { 0x03, "ESME_RINVCMDID" }, { 0x04, "ESME_RINVBNDSTS" },
    { 0x05, "ESME_RALYBND" }, { 0x06, "ESME_RINVPRTFLG" }, { 0x07, "ESME_RINVREGDLVFLG" }, { 0x08, "ESME_RSYSERR" }, { 0x0A, "ESME_RINVSRCADR" },
    { 0x0B, "ESME_RINVDSTADR" }, { 0x0C, "ESME_RINVMSGID" }, { 0x0D, "ESME_RBINDFAIL" }, { 0x0E, "ESME_RINVPASWD" }, { 0x0F, "ESME_RINVSYSID" },
    { 0x11, "ESME_RCANCELFAIL" }, { 0x13, "ESME_RREPLACEFAIL" }, { 0x14, "ESME_RMSGQFUL" }, { 0x15, "ESME_RINVSERTYP" }, { 0x33, "ESME_RINVNUMDESTS" },
    { 0x34, "ESME_RINVDLNAME" }, { 0x40, "ESME_RINVDESTFLAG" }, { 0x42, "ESME_RINVSUBREP" }, { 0x43, "ESME_RINVESMCLASS" }, { 0x44, "ESME_RCNTSUBDL" },
    { 0x45, "ESME_RSUBMITFAIL" }, { 0x48, "ESME_RINVSRCTON" }, { 0x49, "ESME_RINVSRCNPI" }, { 0x50, "ESME_RINVDSTTON" }, { 0x51, "ESME_RINVDSTNPI" },
    { 0x53, "ESME_RINVSYSTYP" }, { 0x54, "ESME_RINVREPFLAG" }, { 0x55, "ESME_RINVNUMMSGS" }, { 0x58, "ESME_RTHROTTLED" }, { 0x61, "ESME_RINVSCHED" },
    { 0x62, "ESME_RINVEXPIRY" }, { 0x63, "ESME_RINVDFTMSGID" }, { 0x64, "ESME_RX_T_APPN" }, { 0x65, "ESME_RX_P_APPN" }, { 0x66, "ESME_RX_R_APPN" },
    { 0x67, "ESME_RQUERYFAIL" }, { 0xC0, "ESME_RINVTLVSTREAM" }, { 0xC1, "ESME_RTLVNOTALLWD" }, { 0xC2, "ESME_RINVTLVLEN" }, { 0xC3, "ESME_RMISSINGTLV" },
    { 0xC4, "ESME_RINVTLVVAL" }, { 0xFE, "ESME_RDELIVERYFAILURE" }, { 0xFF, "ESME_RUNKNOWNERR" }, { 0x100, "ESME_RSERTYPUNAUTH" }, { 0x101, "ESME_RPROHIBITED" },
    { 0x102, "ESME_RSERTYPUNAVAIL" }, { 0x103, "ESME_RSERTYPDENIED" }, { 0x104, "ESME_RINVDCS" }, { 0x105, "ESME_RINVSRCADDRSUBUNIT" }, { 0x106, "ESME_RINVDSTADDRSUBUNIT" },
    { 0x107, "ESME_RINVBCASTFREQINT" }, { 0x108, "ESME_RINVBCASTALIAS_NAME" }, { 0x109, "ESME_RINVBCASTAREAFMT" }, { 0x10A, "ESME_RINVNUMBCAST_AREAS" },
    { 0x10B, "ESME_RINVBCASTCNTTYPE" }, { 0x10C, "ESME_RINVBCASTMSGCLASS" }, { 0x10D, "ESME_RBCASTFAIL" }, { 0x10E, "ESME_RBCASTQUERYFAIL" },
    { 0x10F, "ESME_RBCASTCANCELFAIL" }, { 0x110, "ESME_RINVBCAST_REP" }, { 0x111, "ESME_RINVBCASTSRVGRP" }, { 0x112, "ESME_RINVBCASTCHANIND" },
};

const char* smppk_status_name(uint32_t status)
{
    size_t i;
    for (i = 0; i < sizeof statuses / sizeof statuses[0]; i++)
        if (statuses[i].code == status)
            return statuses[i].name;
    return NULL;
}

void smppk_pdu_init(smppk_pdu_t* p)
{
    memset(p, 0, sizeof *p);
}

void smppk_pdu_free(smppk_pdu_t* p)
{
    if (p->owns) {
        free(p->dests);
        free(p->unsuc);
        free(p->tlv);
    }
    p->dests = NULL;
    p->unsuc = NULL;
    p->tlv = NULL;
    p->ndests = p->nunsuc = p->ntlv = 0;
    p->owns = 0;
}

static uint32_t rd32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

static void wr32(dyn_sb_t* o, uint32_t v)
{
    char b[4] = { (char)(v >> 24), (char)(v >> 16), (char)(v >> 8), (char)v };
    dyn_sb_put(o, b, 4);
}

static int digits(const char* s, size_t from, size_t to)
{
    size_t i;
    for (i = from; i < to; i++)
        if (s[i] < '0' || s[i] > '9')
            return 0;
    return 1;
}

static unsigned two(const char* s)
{
    return (unsigned)(s[0] - '0') * 10u + (unsigned)(s[1] - '0');
}

int smppk_time_ok(const char* s, size_t n)
{
    if (n == 0)
        return 1;
    if (n != 16 || !digits(s, 0, 15))
        return 0;
    if (s[15] == 'R')
        return 1;
    if (s[15] != '+' && s[15] != '-')
        return 0;
    return two(s + 2) >= 1 && two(s + 2) <= 12 && two(s + 4) >= 1 && two(s + 4) <= 31 && two(s + 6) <= 23 && two(s + 8) <= 59 && two(s + 10) <= 59 && two(s + 13) <= 48;
}

static void put2(char* o, unsigned v)
{
    o[0] = (char)('0' + v / 10);
    o[1] = (char)('0' + v % 10);
}

int smppk_time_absolute(char out[17], int64_t unix_ms)
{
    int64_t secs, days, rem, z, era, doe, yoe, y, doy, mp, d, m;
    if (unix_ms < 946684800000LL || unix_ms >= 4102444800000LL)
        return -1;
    secs = unix_ms / 1000;
    days = secs / 86400;
    rem = secs % 86400;
    z = days + 719468;
    era = z / 146097;
    doe = z - era * 146097;
    yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    y = yoe + era * 400;
    doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    if (m <= 2)
        y++;
    put2(out, (unsigned)(y % 100));
    put2(out + 2, (unsigned)m);
    put2(out + 4, (unsigned)d);
    put2(out + 6, (unsigned)(rem / 3600));
    put2(out + 8, (unsigned)(rem % 3600 / 60));
    put2(out + 10, (unsigned)(rem % 60));
    out[12] = (char)('0' + (unix_ms % 1000) / 100);
    out[13] = '0';
    out[14] = '0';
    out[15] = '+';
    out[16] = 0;
    return 0;
}

int smppk_time_relative(char out[17], uint64_t ms)
{
    uint64_t s;
    if (ms < 1000 || ms > 2678400000ull)
        return -1;
    s = ms / 1000;
    memcpy(out, "0000", 4);
    put2(out + 4, (unsigned)(s / 86400));
    put2(out + 6, (unsigned)(s % 86400 / 3600));
    put2(out + 8, (unsigned)(s % 3600 / 60));
    put2(out + 10, (unsigned)(s % 60));
    memcpy(out + 12, "000R", 4);
    out[16] = 0;
    return 0;
}

int smppk_addr_classify(const char* s, size_t n, uint8_t* ton, uint8_t* npi, const char** out, size_t* outn)
{
    size_t i;
    *out = s;
    *outn = n;
    *ton = 0;
    *npi = 0;
    if (n == 0)
        return 1;
    if (s[0] == '+') {
        if (n < 2 || n > 21 || !digits(s, 1, n))
            return 0;
        *ton = 1;
        *npi = 1;
        *out = s + 1;
        *outn = n - 1;
        return 1;
    }
    if (n > 20)
        return 0;
    if (digits(s, 0, n)) {
        *npi = 1;
        return 1;
    }
    for (i = 0; i < n; i++)
        if ((uint8_t)s[i] < 0x20 || (uint8_t)s[i] > 0x7E)
            return 0;
    *ton = 5;
    return 1;
}

typedef struct {
    const uint8_t* p;
    size_t n, at;
    int bad;
} rd_t;

static uint8_t rd_u8(rd_t* r)
{
    if (r->at >= r->n) {
        r->bad = 1;
        return 0;
    }
    return r->p[r->at++];
}

static uint32_t rd_u32(rd_t* r)
{
    uint32_t v;
    if (r->n - r->at < 4) {
        r->bad = 1;
        r->at = r->n;
        return 0;
    }
    v = rd32(r->p + r->at);
    r->at += 4;
    return v;
}

static smppk_str_t rd_cstr(rd_t* r)
{
    smppk_str_t s = { "", 0 };
    size_t i = r->at, lim = r->n - r->at < DEC_CSTR_MAX + 1u ? r->n : r->at + DEC_CSTR_MAX + 1u;
    while (i < lim && r->p[i])
        i++;
    if (i >= lim) {
        r->bad = 1;
        r->at = r->n;
        return s;
    }
    s.p = (const char*)r->p + r->at;
    s.n = (uint32_t)(i - r->at);
    r->at = i + 1;
    return s;
}

static uint32_t decode_body(const cmd_t* c, rd_t* r, smppk_pdu_t* out)
{
    size_t k;
    for (k = 0; k < c->nops; k++) {
        const op_t* o = &c->ops[k];
        switch (o->k) {
        case 'S':
            out->s[o->slot] = rd_cstr(r);
            break;
        case 'T':
            out->s[o->slot] = rd_cstr(r);
            if (!r->bad && out->s[o->slot].n != 0 && out->s[o->slot].n != 16)
                r->bad = 1;
            break;
        case 'I':
            out->v[o->slot] = rd_u8(r);
            break;
        case 'M': {
            uint8_t n = rd_u8(r);
            if (r->bad || r->n - r->at < n) {
                r->bad = 1;
                break;
            }
            out->sm = r->p + r->at;
            out->sm_len = n;
            r->at += n;
            break;
        }
        case 'D': {
            uint8_t n = rd_u8(r);
            uint32_t i;
            if (r->bad)
                break;
            if (n != 0 && r->n - r->at < (size_t)n * 2) {
                r->bad = 1;
                break;
            }
            if (n == 0)
                return 0x33;
            free(out->dests);
            out->dests = (smppk_dest_t*)calloc(n, sizeof *out->dests);
            if (!out->dests)
                return SMPPK_RSYSERR;
            out->owns = 1;
            for (i = 0; i < n && !r->bad; i++) {
                smppk_dest_t* d = &out->dests[i];
                d->flag = rd_u8(r);
                if (d->flag == 1) {
                    d->ton = rd_u8(r);
                    d->npi = rd_u8(r);
                    d->addr = rd_cstr(r);
                } else if (d->flag == 2)
                    d->addr = rd_cstr(r);
                else if (!r->bad)
                    return 0x40;
                out->ndests = i + 1;
            }
            break;
        }
        case 'U': {
            uint8_t n = rd_u8(r);
            uint32_t i;
            if (r->bad || n == 0)
                break;
            if (r->n - r->at < (size_t)n * 7) {
                r->bad = 1;
                break;
            }
            free(out->unsuc);
            out->unsuc = (smppk_unsuc_t*)calloc(n, sizeof *out->unsuc);
            if (!out->unsuc)
                return SMPPK_RSYSERR;
            out->owns = 1;
            for (i = 0; i < n && !r->bad; i++) {
                smppk_unsuc_t* u = &out->unsuc[i];
                u->ton = rd_u8(r);
                u->npi = rd_u8(r);
                u->addr = rd_cstr(r);
                u->status = rd_u32(r);
                out->nunsuc = i + 1;
            }
            break;
        }
        default:
            break;
        }
        if (r->bad)
            return SMPPK_RINVMSGLEN;
    }
    return 0;
}

static uint32_t decode_tlvs(rd_t* r, smppk_pdu_t* out)
{
    size_t at = r->at, cnt = 0, i;
    while (at < r->n) {
        size_t l;
        if (r->n - at < 4)
            return SMPPK_RINVTLVSTREAM;
        l = (size_t)r->p[at + 2] << 8 | r->p[at + 3];
        if (l > r->n - at - 4)
            return SMPPK_RINVTLVLEN;
        at += 4 + l;
        if (++cnt > SMPPK_MAX_TLVS)
            return SMPPK_RINVTLVSTREAM;
    }
    if (!cnt)
        return 0;
    out->tlv = (smppk_tlv_t*)calloc(cnt, sizeof *out->tlv);
    if (!out->tlv)
        return SMPPK_RSYSERR;
    out->owns = 1;
    at = r->at;
    for (i = 0; i < cnt; i++) {
        out->tlv[i].tag = (uint16_t)((unsigned)r->p[at] << 8 | r->p[at + 1]);
        out->tlv[i].len = (uint16_t)((unsigned)r->p[at + 2] << 8 | r->p[at + 3]);
        out->tlv[i].p = r->p + at + 4;
        at += 4u + out->tlv[i].len;
    }
    out->ntlv = (uint32_t)cnt;
    r->at = at;
    return 0;
}

uint32_t smppk_decode(const uint8_t* raw, size_t n, smppk_pdu_t* out)
{
    const cmd_t* c;
    rd_t r;
    uint32_t st;
    smppk_pdu_init(out);
    if (n < SMPPK_HDR_LEN)
        return SMPPK_RINVCMDLEN;
    out->len = rd32(raw);
    out->id = rd32(raw + 4);
    out->status = rd32(raw + 8);
    out->seq = rd32(raw + 12);
    if (out->len != n)
        return SMPPK_RINVCMDLEN;
    c = cmd_find(out->id);
    if (!c)
        return SMPPK_RINVCMDID;
    r.p = raw;
    r.n = n;
    r.at = SMPPK_HDR_LEN;
    r.bad = 0;
    if ((out->id & SMPPK_RESP) && out->status != 0) {
        smppk_pdu_t tmp;
        smppk_pdu_init(&tmp);
        tmp.len = out->len;
        tmp.id = out->id;
        tmp.status = out->status;
        tmp.seq = out->seq;
        st = decode_body(c, &r, &tmp);
        if (!st && !r.bad) {
            st = decode_tlvs(&r, &tmp);
            if (!st) {
                *out = tmp;
                return 0;
            }
        }
        smppk_pdu_free(&tmp);
        return 0;
    }
    st = decode_body(c, &r, out);
    if (!st && c->nops == 0)
        return 0;
    if (!st)
        st = decode_tlvs(&r, out);
    if (st)
        smppk_pdu_free(out);
    return st;
}

const uint8_t* smppk_tlv_get(const smppk_pdu_t* p, uint16_t tag, uint16_t* len)
{
    uint32_t i;
    for (i = 0; i < p->ntlv; i++)
        if (p->tlv[i].tag == tag) {
            if (len)
                *len = p->tlv[i].len;
            return p->tlv[i].p;
        }
    return NULL;
}

static int put_cstr(dyn_sb_t* o, smppk_str_t s, unsigned max)
{
    if (s.n > max - 1u || (s.n && (!s.p || memchr(s.p, 0, s.n))))
        return SMPPK_EARG;
    dyn_sb_put(o, s.p, s.n);
    dyn_sb_putc(o, 0);
    return SMPPK_OK;
}

static int encode_body(dyn_sb_t* o, const cmd_t* c, const smppk_pdu_t* in)
{
    size_t k;
    for (k = 0; k < c->nops; k++) {
        const op_t* op = &c->ops[k];
        switch (op->k) {
        case 'S':
            if (put_cstr(o, in->s[op->slot], op->max))
                return SMPPK_EARG;
            break;
        case 'T':
            if (!smppk_time_ok(in->s[op->slot].p, in->s[op->slot].n) || put_cstr(o, in->s[op->slot], 17))
                return SMPPK_EARG;
            break;
        case 'I':
            dyn_sb_putc(o, (char)in->v[op->slot]);
            break;
        case 'M':
            if (in->sm_len > SMPPK_SM_MAX || (in->sm_len && !in->sm))
                return SMPPK_EARG;
            dyn_sb_putc(o, (char)in->sm_len);
            dyn_sb_put(o, (const char*)in->sm, in->sm_len);
            break;
        case 'D': {
            uint32_t i;
            if (in->ndests < 1 || in->ndests > SMPPK_MAX_DESTS || !in->dests)
                return SMPPK_EARG;
            dyn_sb_putc(o, (char)in->ndests);
            for (i = 0; i < in->ndests; i++) {
                const smppk_dest_t* d = &in->dests[i];
                if (d->flag == 1) {
                    dyn_sb_putc(o, 1);
                    dyn_sb_putc(o, (char)d->ton);
                    dyn_sb_putc(o, (char)d->npi);
                } else if (d->flag == 2)
                    dyn_sb_putc(o, 2);
                else
                    return SMPPK_EARG;
                if (put_cstr(o, d->addr, 21))
                    return SMPPK_EARG;
            }
            break;
        }
        case 'U': {
            uint32_t i;
            if (in->nunsuc > 255 || (in->nunsuc && !in->unsuc))
                return SMPPK_EARG;
            dyn_sb_putc(o, (char)in->nunsuc);
            for (i = 0; i < in->nunsuc; i++) {
                dyn_sb_putc(o, (char)in->unsuc[i].ton);
                dyn_sb_putc(o, (char)in->unsuc[i].npi);
                if (put_cstr(o, in->unsuc[i].addr, 21))
                    return SMPPK_EARG;
                wr32(o, in->unsuc[i].status);
            }
            break;
        }
        default:
            break;
        }
    }
    return SMPPK_OK;
}

int smppk_encode(dyn_sb_t* out, const smppk_pdu_t* in)
{
    const cmd_t* c = cmd_find(in->id);
    size_t start = out->n, i;
    int rc;
    if (!c || in->ntlv > SMPPK_MAX_TLVS || (in->ntlv && !in->tlv))
        return SMPPK_EARG;
    if (out->oom)
        return SMPPK_ENOMEM;
    wr32(out, 0);
    wr32(out, in->id);
    wr32(out, in->status);
    wr32(out, in->seq);
    rc = encode_body(out, c, in);
    for (i = 0; !rc && i < in->ntlv; i++) {
        char h[4] = { (char)(in->tlv[i].tag >> 8), (char)in->tlv[i].tag, (char)(in->tlv[i].len >> 8), (char)in->tlv[i].len };
        if (in->tlv[i].len && !in->tlv[i].p) {
            rc = SMPPK_EARG;
            break;
        }
        dyn_sb_put(out, h, 4);
        dyn_sb_put(out, (const char*)in->tlv[i].p, in->tlv[i].len);
    }
    if (!rc && out->oom)
        rc = SMPPK_ENOMEM;
    if (rc) {
        out->n = start;
        return rc;
    }
    {
        uint32_t len = (uint32_t)(out->n - start);
        out->p[start] = (char)(len >> 24);
        out->p[start + 1] = (char)(len >> 16);
        out->p[start + 2] = (char)(len >> 8);
        out->p[start + 3] = (char)len;
    }
    return SMPPK_OK;
}

void smppk_frame_init(smppk_frame_t* f, uint32_t max_len)
{
    dyn_sb_init(&f->buf);
    f->max = max_len;
    f->need = 0;
}

void smppk_frame_free(smppk_frame_t* f)
{
    dyn_sb_free(&f->buf);
    f->need = 0;
}

void smppk_frame_reset(smppk_frame_t* f)
{
    f->buf.n = 0;
    f->need = 0;
}

int smppk_frame_feed(smppk_frame_t* f, const uint8_t* p, size_t n, size_t* used)
{
    size_t take;
    *used = 0;
    if (f->need && f->buf.n == f->need)
        return SMPPK_OK;
    if (f->buf.n < 4) {
        take = 4 - f->buf.n < n ? 4 - f->buf.n : n;
        dyn_sb_put(&f->buf, (const char*)p, take);
        *used = take;
        if (f->buf.oom)
            return SMPPK_ENOMEM;
        if (f->buf.n < 4)
            return SMPPK_NEED;
        f->need = rd32((const uint8_t*)f->buf.p);
        if (f->need < SMPPK_HDR_LEN)
            return SMPPK_EBAD;
        if (f->need > f->max)
            return SMPPK_ELONG;
        if (!dyn_sb_reserve((void**)&f->buf.p, &f->buf.cap, f->need, 64)) {
            f->buf.oom = 1;
            return SMPPK_ENOMEM;
        }
    }
    take = f->need - f->buf.n < n - *used ? f->need - f->buf.n : n - *used;
    dyn_sb_put(&f->buf, (const char*)p + *used, take);
    *used += take;
    if (f->buf.oom)
        return SMPPK_ENOMEM;
    return f->buf.n == f->need ? SMPPK_OK : SMPPK_NEED;
}
