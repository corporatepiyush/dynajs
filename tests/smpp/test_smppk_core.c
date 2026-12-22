/*
 * test_smppk_core.c -- src/core/smppk, the SMPP 3.4/5.0 codec kit behind dyna:smpp, as a standalone C17 library.
 * External oracles: SMPP v5.0 (SMS Forum 2012) section 2.7.1 bind_transmitter example PDU (47 octets), tables 4-42..4-58
 * (field sizes, esm_class, data_coding, message_state, time formats), 4.8 TLV tags; 3GPP TS 23.038 default alphabet and
 * extension table, "hellohello" packs to E8329BFD4697D9EC37; 3GPP TS 23.040 9.2.3.24.1 concatenation UDH 05 00 03 ref tot seq.
 * Models inside this file: a bit-string septet packer, a brute-force alphabet scan, a flat-array window model, a linear
 * reassembly model. Seeded property loops (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales.
 * Tags: [spec] [pdu-rt] [pdu-mut] [frame] [gsm-table] [gsm-pack] [text] [split] [udh] [time] [addr] [dlr] [win] [reasm].
 */
#include "dyn-smppk.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c, ...) FK_CHECK(c, __VA_ARGS__)

static void hex(const uint8_t* p, size_t n, char* o)
{
    size_t i;
    for (i = 0; i < n; i++)
        snprintf(o + 2 * i, 3, "%02X", p[i]);
    o[2 * n] = 0;
}

static smppk_str_t S(const char* s)
{
    smppk_str_t r;
    r.p = s;
    r.n = (uint32_t)strlen(s);
    return r;
}

static int enc(dyn_sb_t* o, const smppk_pdu_t* p)
{
    return smppk_encode(o, p);
}

static void spec_vectors(void)
{
    static const uint8_t bind[] = { 0x00, 0x00, 0x00, 0x2F, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
        0x53, 0x4D, 0x50, 0x50, 0x33, 0x54, 0x45, 0x53, 0x54, 0x00, 0x73, 0x65, 0x63, 0x72, 0x65, 0x74, 0x30, 0x38, 0x00,
        0x53, 0x55, 0x42, 0x4D, 0x49, 0x54, 0x31, 0x00, 0x50, 0x01, 0x01, 0x00 };
    smppk_pdu_t p, q;
    dyn_sb_t o;
    uint32_t st;
    fk_case = "spec";
    smppk_pdu_init(&p);
    st = smppk_decode(bind, sizeof bind, &p);
    CHECK(st == 0 && p.id == SMPPK_BIND_TRANSMITTER && p.seq == 1 && p.status == 0, "[spec] bind header st=%u", st);
    CHECK(p.s[SS_SYSID].n == 9 && !memcmp(p.s[SS_SYSID].p, "SMPP3TEST", 9), "[spec] system_id");
    CHECK(p.s[SS_PASSWORD].n == 8 && !memcmp(p.s[SS_PASSWORD].p, "secret08", 8), "[spec] password");
    CHECK(p.s[SS_SYSTYPE].n == 7 && !memcmp(p.s[SS_SYSTYPE].p, "SUBMIT1", 7), "[spec] system_type");
    CHECK(p.v[SV_VERSION] == 0x50 && p.v[SV_SRCTON] == 1 && p.v[SV_SRCNPI] == 1 && p.s[SS_RANGE].n == 0, "[spec] version ton npi range");
    dyn_sb_init(&o);
    CHECK(enc(&o, &p) == 0 && o.n == sizeof bind && !memcmp(o.p, bind, sizeof bind), "[spec] re-encode is byte-identical");
    dyn_sb_free(&o);
    smppk_pdu_free(&p);
    {
        static const uint8_t el[] = { 0, 0, 0, 0x10, 0, 0, 0, 0x15, 0, 0, 0, 0, 0, 0, 0, 7 };
        static const uint8_t elr[] = { 0, 0, 0, 0x10, 0x80, 0, 0, 0x15, 0, 0, 0, 0, 0, 0, 0, 7 };
        static const uint8_t gn[] = { 0, 0, 0, 0x10, 0x80, 0, 0, 0, 0, 0, 0, 3, 0, 0, 0, 0 };
        smppk_pdu_init(&q);
        CHECK(smppk_decode(el, sizeof el, &q) == 0 && q.id == SMPPK_ENQUIRE_LINK && q.seq == 7, "[spec] enquire_link");
        static const uint8_t elx[] = { 0, 0, 0, 0x14, 0, 0, 0, 0x15, 0, 0, 0, 0, 0, 0, 0, 7, 0xFF, 0xFF, 0xFF, 0xFF };
        smppk_pdu_init(&q);
        CHECK(smppk_decode(elx, sizeof elx, &q) == 0 && q.id == SMPPK_ENQUIRE_LINK && q.ntlv == 0, "[spec] a header-only command ignores trailing bytes");
        smppk_pdu_free(&q);
        smppk_pdu_init(&q);
        CHECK(smppk_decode(elr, sizeof elr, &q) == 0 && q.id == (SMPPK_ENQUIRE_LINK | SMPPK_RESP), "[spec] enquire_link_resp");
        smppk_pdu_init(&q);
        CHECK(smppk_decode(gn, sizeof gn, &q) == 0 && q.id == SMPPK_GENERIC_NACK && q.status == 3 && q.seq == 0, "[spec] generic_nack");
        dyn_sb_init(&o);
        smppk_pdu_init(&p);
        p.id = SMPPK_ENQUIRE_LINK;
        p.seq = 7;
        CHECK(enc(&o, &p) == 0 && o.n == 16 && !memcmp(o.p, el, 16), "[spec] encode enquire_link");
        dyn_sb_free(&o);
    }
    {
        char h[256];
        static const uint8_t ud[] = { 0x05, 0x00, 0x03, 0xCC, 0x02, 0x01 };
        uint8_t u[7];
        size_t l = smppk_udh_concat(u, 0xCC, 2, 1, 0);
        hex(u, l, h);
        CHECK(l == 6 && !memcmp(u, ud, 6), "[udh] 8-bit concat UDH %s", h);
        l = smppk_udh_concat(u, 0x1234, 3, 2, 1);
        hex(u, l, h);
        CHECK(l == 7 && !strcmp(h, "06080412340302"), "[udh] 16-bit concat UDH %s", h);
    }
    {
        static const char* const names[][2] = { { "ESME_ROK", "" }, { "ESME_RTHROTTLED", "" }, { "ESME_RINVBCASTCHANIND", "" } };
        CHECK(!strcmp(smppk_status_name(0), names[0][0]) && !strcmp(smppk_status_name(0x58), names[1][0]) && !strcmp(smppk_status_name(0x112), names[2][0]) && !smppk_status_name(0x9999), "[spec] status names");
        CHECK(!strcmp(smppk_command_name(SMPPK_SUBMIT_SM | SMPPK_RESP), "submit_sm_resp") && !smppk_command_name(0x7777), "[spec] command names");
        CHECK(!strcmp(smppk_state_name(2), "DELIVRD") && !strcmp(smppk_state_name(9), "SKIPPED") && !smppk_state_name(10), "[spec] state names");
    }
}

static void pdu_vectors(void)
{
    smppk_pdu_t p, q;
    dyn_sb_t o;
    char h[512];
    static const uint8_t body[] = { 'h', 'i' };
    static const uint8_t pay[] = { 1, 2, 3 };
    smppk_tlv_t tl[2];
    uint16_t tn = 0;
    dyn_sb_init(&o);
    smppk_pdu_init(&p);
    p.id = SMPPK_SUBMIT_SM;
    p.seq = 0x01020304;
    p.s[SS_SVC] = S("CMT");
    p.v[SV_SRCTON] = 5;
    p.v[SV_SRCNPI] = 0;
    p.s[SS_SRC] = S("Acme");
    p.v[SV_DSTTON] = 1;
    p.v[SV_DSTNPI] = 1;
    p.s[SS_DST] = S("491701234567");
    p.v[SV_REGDLV] = 1;
    p.v[SV_DC] = 8;
    p.sm = body;
    p.sm_len = 2;
    tl[0].tag = SMPPK_TLV_SAR_MSG_REF_NUM;
    tl[0].len = 2;
    tl[0].p = (const uint8_t*)"\x12\x34";
    tl[1].tag = SMPPK_TLV_MESSAGE_PAYLOAD;
    tl[1].len = 3;
    tl[1].p = pay;
    p.tlv = tl;
    p.ntlv = 2;
    CHECK(enc(&o, &p) == 0, "[spec] encode submit_sm");
    hex((const uint8_t*)o.p, o.n, h);
    CHECK(!strcmp(h, "00000043000000040000000001020304434D54000500" "41636D6500" "0101" "34393137303132333435363700" "000000" "00" "00" "01000800" "026869" "020C00021234" "04240003010203"), "[spec] submit_sm bytes %s", h);
    smppk_pdu_init(&q);
    CHECK(smppk_decode((const uint8_t*)o.p, o.n, &q) == 0 && q.ntlv == 2, "[spec] decode submit_sm");
    CHECK(q.len == o.n && q.seq == 0x01020304 && q.sm_len == 2 && !memcmp(q.sm, "hi", 2) && q.v[SV_DC] == 8 && q.v[SV_REGDLV] == 1 && q.v[SV_SRCTON] == 5, "[spec] submit_sm fields");
    CHECK(q.s[SS_SVC].n == 3 && q.s[SS_SRC].n == 4 && q.s[SS_DST].n == 12 && q.s[SS_SCHED].n == 0 && q.s[SS_VALID].n == 0, "[spec] submit_sm strings");
    CHECK(smppk_tlv_get(&q, SMPPK_TLV_MESSAGE_PAYLOAD, &tn) && tn == 3 && !memcmp(smppk_tlv_get(&q, SMPPK_TLV_MESSAGE_PAYLOAD, &tn), pay, 3), "[spec] tlv get");
    CHECK(!smppk_tlv_get(&q, 0x1234, &tn), "[spec] tlv absent");
    smppk_pdu_free(&q);
    {
        size_t cut;
        int bad = 0;
        for (cut = 0; cut < o.n; cut++) {
            smppk_pdu_t t;
            uint32_t st = smppk_decode((const uint8_t*)o.p, cut, &t);
            if (st == 0 && cut != o.n)
                bad++;
            smppk_pdu_free(&t);
        }
        CHECK(!bad, "[pdu-mut] truncated submit_sm decoded ok %d times", bad);
    }
    dyn_sb_free(&o);
    {
        smppk_dest_t d[3];
        smppk_pdu_init(&p);
        p.id = SMPPK_SUBMIT_MULTI;
        p.seq = 9;
        p.s[SS_SRC] = S("1234");
        d[0].flag = 1;
        d[0].ton = 1;
        d[0].npi = 1;
        d[0].addr = S("4915");
        d[1].flag = 2;
        d[1].ton = d[1].npi = 0;
        d[1].addr = S("friends");
        d[2].flag = 1;
        d[2].ton = 0;
        d[2].npi = 1;
        d[2].addr = S("77");
        p.dests = d;
        p.ndests = 3;
        p.sm = body;
        p.sm_len = 2;
        dyn_sb_init(&o);
        CHECK(enc(&o, &p) == 0, "[spec] encode submit_multi");
        smppk_pdu_init(&q);
        CHECK(smppk_decode((const uint8_t*)o.p, o.n, &q) == 0 && q.ndests == 3 && q.dests[0].flag == 1 && q.dests[1].flag == 2 && q.dests[1].addr.n == 7 && q.dests[2].addr.n == 2 && q.sm_len == 2, "[spec] decode submit_multi");
        smppk_pdu_free(&q);
        p.ndests = 0;
        CHECK(enc(&o, &p) == SMPPK_EARG, "[spec] zero destinations refused");
        p.ndests = 3;
        d[1].flag = 7;
        CHECK(enc(&o, &p) == SMPPK_EARG, "[spec] bad dest_flag refused");
        dyn_sb_free(&o);
    }
    {
        smppk_unsuc_t u[2];
        smppk_pdu_init(&p);
        p.id = SMPPK_SUBMIT_MULTI | SMPPK_RESP;
        p.seq = 3;
        p.s[SS_MSGID] = S("mid-1");
        u[0].ton = 1;
        u[0].npi = 1;
        u[0].addr = S("49");
        u[0].status = 0x0B;
        u[1].ton = 0;
        u[1].npi = 0;
        u[1].addr = S("");
        u[1].status = 0x58;
        p.unsuc = u;
        p.nunsuc = 2;
        dyn_sb_init(&o);
        CHECK(enc(&o, &p) == 0, "[spec] encode submit_multi_resp");
        smppk_pdu_init(&q);
        CHECK(smppk_decode((const uint8_t*)o.p, o.n, &q) == 0 && q.nunsuc == 2 && q.unsuc[0].status == 0x0B && q.unsuc[1].status == 0x58 && q.unsuc[0].addr.n == 2, "[spec] decode submit_multi_resp");
        smppk_pdu_free(&q);
        dyn_sb_free(&o);
    }
    {
        static const uint8_t err_resp[] = { 0, 0, 0, 0x10, 0x80, 0, 0, 0x04, 0, 0, 0, 0x58, 0, 0, 0, 5 };
        static const uint8_t err_body[] = { 0, 0, 0, 0x11, 0x80, 0, 0, 0x04, 0, 0, 0, 0x58, 0, 0, 0, 5, 0 };
        static const uint8_t bad_ok[] = { 0, 0, 0, 0x10, 0x80, 0, 0, 0x04, 0, 0, 0, 0, 0, 0, 0, 5 };
        smppk_pdu_init(&q);
        CHECK(smppk_decode(err_resp, sizeof err_resp, &q) == 0 && q.status == 0x58 && q.seq == 5 && q.s[SS_MSGID].n == 0, "[spec] error response without body");
        smppk_pdu_init(&q);
        CHECK(smppk_decode(err_body, sizeof err_body, &q) == 0 && q.status == 0x58, "[spec] error response with empty message_id");
        smppk_pdu_init(&q);
        CHECK(smppk_decode(bad_ok, sizeof bad_ok, &q) == SMPPK_RINVMSGLEN && q.seq == 5, "[spec] success response without body is a length error");
    }
    {
        static const uint8_t unk[] = { 0, 0, 0, 0x10, 0, 0, 0x77, 0x77, 0, 0, 0, 0, 0, 0, 0, 9 };
        static const uint8_t len_bad[] = { 0, 0, 0, 0x20, 0, 0, 0, 0x15, 0, 0, 0, 0, 0, 0, 0, 9 };
        smppk_pdu_init(&q);
        CHECK(smppk_decode(unk, sizeof unk, &q) == SMPPK_RINVCMDID && q.seq == 9, "[spec] unknown command id keeps the sequence");
        smppk_pdu_init(&q);
        CHECK(smppk_decode(len_bad, sizeof len_bad, &q) == SMPPK_RINVCMDLEN, "[spec] length mismatch");
        smppk_pdu_init(&q);
        CHECK(smppk_decode(unk, 15, &q) == SMPPK_RINVCMDLEN, "[spec] short header");
    }
    {
        smppk_pdu_t b;
        smppk_pdu_init(&b);
        b.id = SMPPK_BIND_TRANSCEIVER;
        b.seq = 1;
        b.s[SS_SYSID] = S("0123456789abcdef");
        dyn_sb_init(&o);
        CHECK(enc(&o, &b) == SMPPK_EARG, "[spec] system_id of 16 chars refused (max 15 + NUL)");
        b.s[SS_SYSID] = S("0123456789abcde");
        b.s[SS_PASSWORD] = S("123456789");
        CHECK(enc(&o, &b) == SMPPK_EARG, "[spec] password of 9 chars refused");
        b.s[SS_PASSWORD] = S("12345678");
        b.s[SS_SYSTYPE] = S("0123456789abc");
        CHECK(enc(&o, &b) == SMPPK_EARG, "[spec] system_type of 13 chars refused");
        b.s[SS_SYSTYPE] = S("0123456789ab");
        b.s[SS_RANGE] = S("0123456789012345678901234567890123456789");
        CHECK(enc(&o, &b) == 0 && o.n == 16 + 16 + 9 + 13 + 3 + 41, "[spec] limits accepted at max-1: %zu", o.n);
        o.n = 0;
        b.s[SS_SVC] = S("x");
        b.id = SMPPK_SUBMIT_SM;
        b.s[SS_SCHED] = S("2301011200");
        CHECK(enc(&o, &b) == SMPPK_EARG, "[spec] short time refused");
        b.s[SS_SCHED] = S("");
        b.s[SS_VALID] = S("000007000000000R");
        CHECK(enc(&o, &b) == 0, "[spec] relative time accepted");
        b.sm_len = 256;
        b.sm = (const uint8_t*)"x";
        CHECK(enc(&o, &b) == SMPPK_EARG, "[spec] sm_length 256 refused");
        dyn_sb_free(&o);
    }
}

static void time_addr_tests(void)
{
    char t[17];
    const char* o;
    size_t on;
    uint8_t ton, npi;
    CHECK(smppk_time_ok("", 0) && smppk_time_ok("020610233429000R", 16) && smppk_time_ok("231231235959048-", 16) && smppk_time_ok("000000000000000R", 16), "[time] valid");
    CHECK(!smppk_time_ok("231301000000000+", 16) && !smppk_time_ok("230001000000000+", 16) && !smppk_time_ok("230132000000000+", 16) && !smppk_time_ok("230101240000000+", 16)
            && !smppk_time_ok("230101006000000+", 16) && !smppk_time_ok("230101000060000+", 16) && !smppk_time_ok("230101000000049+", 16) && !smppk_time_ok("23010100000000X+", 16)
            && !smppk_time_ok("2301010000000", 13) && !smppk_time_ok("23010100000000000+", 17) && !smppk_time_ok("23010100000000a0+", 16),
        "[time] invalid");
    CHECK(smppk_time_absolute(t, 946684800000LL) == 0 && !strcmp(t, "000101000000000+"), "[time] 2000-01-01: %s", t);
    CHECK(smppk_time_absolute(t, 1709210096700LL) == 0 && !strcmp(t, "240229123456700+"), "[time] leap day: %s", t);
    CHECK(smppk_time_absolute(t, 4102444799999LL) == 0 && !strcmp(t, "991231235959900+"), "[time] 2099-12-31: %s", t);
    CHECK(smppk_time_absolute(t, 946684799999LL) < 0 && smppk_time_absolute(t, 4102444800000LL) < 0 && smppk_time_absolute(t, -1) < 0, "[time] absolute range");
    CHECK(smppk_time_relative(t, 7 * 86400000ull + 3723000) == 0 && !strcmp(t, "000007010203000R"), "[time] relative: %s", t);
    CHECK(smppk_time_relative(t, 999) < 0 && smppk_time_relative(t, 2678400001ull) < 0 && smppk_time_relative(t, 2678400000ull) == 0 && !strcmp(t, "000031000000000R"), "[time] relative range");
    CHECK(smppk_addr_classify("+491701234567", 13, &ton, &npi, &o, &on) && ton == 1 && npi == 1 && on == 12 && !memcmp(o, "491701234567", 12), "[addr] international");
    CHECK(smppk_addr_classify("4915", 4, &ton, &npi, &o, &on) && ton == 0 && npi == 1 && on == 4, "[addr] digits");
    CHECK(smppk_addr_classify("Acme Inc", 8, &ton, &npi, &o, &on) && ton == 5 && npi == 0 && on == 8, "[addr] alphanumeric");
    CHECK(smppk_addr_classify("", 0, &ton, &npi, &o, &on) && on == 0, "[addr] empty");
    CHECK(!smppk_addr_classify("+", 1, &ton, &npi, &o, &on) && !smppk_addr_classify("+12a", 4, &ton, &npi, &o, &on) && !smppk_addr_classify("123456789012345678901", 21, &ton, &npi, &o, &on)
            && !smppk_addr_classify("a\001b", 3, &ton, &npi, &o, &on) && !smppk_addr_classify("+1234567890123456789012", 22, &ton, &npi, &o, &on),
        "[addr] invalid");
}

static uint32_t u8dec(const char** p)
{
    const uint8_t* s = (const uint8_t*)*p;
    uint32_t c = s[0];
    if (c < 0x80) {
        *p += 1;
        return c;
    }
    if (c < 0xE0) {
        *p += 2;
        return (c & 0x1Fu) << 6 | (s[1] & 0x3Fu);
    }
    if (c < 0xF0) {
        *p += 3;
        return (c & 0x0Fu) << 12 | (uint32_t)(s[1] & 0x3F) << 6 | (s[2] & 0x3Fu);
    }
    *p += 4;
    return (c & 0x07u) << 18 | (uint32_t)(s[1] & 0x3F) << 12 | (uint32_t)(s[2] & 0x3F) << 6 | (s[3] & 0x3Fu);
}

static uint32_t ref_cp[128];
static int ref_ext_n;
static uint32_t ref_ext_cp[16];
static uint8_t ref_ext_code[16];

static void ref_init(void)
{
    static const char alpha[] = "@\xC2\xA3$\xC2\xA5\xC3\xA8\xC3\xA9\xC3\xB9\xC3\xAC\xC3\xB2\xC3\x87\n\xC3\x98\xC3\xB8\r\xC3\x85\xC3\xA5"
                                "\xCE\x94_\xCE\xA6\xCE\x93\xCE\x9B\xCE\xA9\xCE\xA0\xCE\xA8\xCE\xA3\xCE\x98\xCE\x9E\x1B\xC3\x86\xC3\xA6\xC3\x9F\xC3\x89"
                                " !\"#\xC2\xA4%&'()*+,-./0123456789:;<=>?"
                                "\xC2\xA1" "ABCDEFGHIJKLMNOPQRSTUVWXYZ\xC3\x84\xC3\x96\xC3\x91\xC3\x9C\xC2\xA7"
                                "\xC2\xBF" "abcdefghijklmnopqrstuvwxyz\xC3\xA4\xC3\xB6\xC3\xB1\xC3\xBC\xC3\xA0";
    static const char extc[] = "\f^{}\\[~]|\xE2\x82\xAC";
    static const uint8_t codes[] = { 0x0A, 0x14, 0x28, 0x29, 0x2F, 0x3C, 0x3D, 0x3E, 0x40, 0x65 };
    const char* p = alpha;
    int i;
    for (i = 0; i < 128; i++)
        ref_cp[i] = u8dec(&p);
    p = extc;
    for (i = 0; i < 10; i++) {
        ref_ext_cp[i] = u8dec(&p);
        ref_ext_code[i] = codes[i];
    }
    ref_ext_n = 10;
}

static int ref_code(uint32_t cp)
{
    int i;
    for (i = 0; i < 128; i++)
        if (i != 0x1B && ref_cp[i] == cp)
            return i;
    for (i = 0; i < ref_ext_n; i++)
        if (ref_ext_cp[i] == cp)
            return 0x100 | ref_ext_code[i];
    return -1;
}

static void put_u8(dyn_sb_t* o, uint32_t cp)
{
    char b[4];
    size_t n;
    if (cp < 0x80) {
        b[0] = (char)cp;
        n = 1;
    } else if (cp < 0x800) {
        b[0] = (char)(0xC0 | cp >> 6);
        b[1] = (char)(0x80 | (cp & 0x3F));
        n = 2;
    } else if (cp < 0x10000) {
        b[0] = (char)(0xE0 | cp >> 12);
        b[1] = (char)(0x80 | (cp >> 6 & 0x3F));
        b[2] = (char)(0x80 | (cp & 0x3F));
        n = 3;
    } else {
        b[0] = (char)(0xF0 | cp >> 18);
        b[1] = (char)(0x80 | (cp >> 12 & 0x3F));
        b[2] = (char)(0x80 | (cp >> 6 & 0x3F));
        b[3] = (char)(0x80 | (cp & 0x3F));
        n = 4;
    }
    dyn_sb_put(o, b, n);
}

static void gsm_table_tests(void)
{
    uint32_t cp;
    int bad = 0;
    for (cp = 0; cp < 0x30000; cp++) {
        dyn_sb_t u, s;
        int r = ref_code(cp), rc;
        if (cp >= 0xD800 && cp <= 0xDFFF)
            continue;
        dyn_sb_init(&u);
        dyn_sb_init(&s);
        put_u8(&u, cp);
        rc = smppk_gsm_septets((const uint8_t*)u.p, u.n, &s);
        if (r < 0) {
            if (rc != SMPPK_EBAD || s.n != 0 || smppk_text_kind((const uint8_t*)u.p, u.n) != SMPPK_ENC_UCS2)
                { if (bad < 5) printf("neg cp %x rc=%d n=%zu\n", cp, rc, s.n); bad++; }
        } else {
            size_t want = (r & 0x100) ? 2 : 1;
            if (rc != 0 || s.n != want || (uint8_t)s.p[s.n - 1] != (uint8_t)(r & 0x7F) || ((r & 0x100) && s.p[0] != 0x1B) || smppk_text_kind((const uint8_t*)u.p, u.n) != SMPPK_ENC_GSM7) {
                if (bad < 5)
                    printf("gsm cp %x r=%x rc=%d n=%zu\n", cp, r, rc, s.n);
                bad++;
            } else {
                dyn_sb_t back;
                dyn_sb_init(&back);
                smppk_gsm_to_utf8((const uint8_t*)s.p, s.n, &back);
                if (back.n != u.n || memcmp(back.p, u.p, u.n))
                { if (bad < 5) printf("back cp %x\n", cp); bad++; }
                dyn_sb_free(&back);
            }
        }
        dyn_sb_free(&u);
        dyn_sb_free(&s);
    }
    CHECK(!bad, "[gsm-table] %d code points differ from the 03.38 reference over U+0000..U+2FFFF", bad);
    {
        dyn_sb_t o;
        static const uint8_t sp[] = { 0x1B, 0x65, 0x1B, 0x40, 0x1B, 0x7F, 0x1B, 0x1B, 0x41, 0x1B, 0x80, 0x1B };
        const char* want = "\xE2\x82\xAC|\xC3\xA0 A\xEF\xBF\xBD ";
        dyn_sb_init(&o);
        smppk_gsm_to_utf8(sp, sizeof sp, &o);
        CHECK(o.n == strlen(want) && !memcmp(o.p, want, o.n), "[gsm-table] escape edge cases");
        dyn_sb_free(&o);
    }
}

static size_t ref_pack(const uint8_t* s, size_t n, unsigned fill, uint8_t* out)
{
    static char bits[1 << 16];
    size_t nb = 0, i, k;
    unsigned b;
    for (i = 0; i < fill; i++)
        bits[nb++] = 0;
    for (i = 0; i < n; i++)
        for (b = 0; b < 7; b++)
            bits[nb++] = (char)((s[i] >> b) & 1);
    for (i = 0; i < (nb + 7) / 8; i++) {
        out[i] = 0;
        for (k = 0; k < 8 && i * 8 + k < nb; k++)
            out[i] = (uint8_t)(out[i] | bits[i * 8 + k] << k);
    }
    return (nb + 7) / 8;
}

static void pack_tests(void)
{
    dyn_sb_t sept, pk, un;
    char h[128];
    uint8_t ref[4096];
    fk_rng_t r = fk_stream("gsm-pack");
    unsigned long it;
    dyn_sb_init(&sept);
    dyn_sb_init(&pk);
    smppk_gsm_septets((const uint8_t*)"hellohello", 10, &sept);
    smppk_gsm_pack((const uint8_t*)sept.p, sept.n, 0, &pk);
    hex((const uint8_t*)pk.p, pk.n, h);
    CHECK(!strcmp(h, "E8329BFD4697D9EC37"), "[gsm-pack] 23.038 hellohello: %s", h);
    pk.n = 0;
    smppk_gsm_pack((const uint8_t*)sept.p, 5, 0, &pk);
    hex((const uint8_t*)pk.p, pk.n, h);
    CHECK(!strcmp(h, "E8329BFD06"), "[gsm-pack] hello: %s", h);
    dyn_sb_free(&sept);
    dyn_sb_free(&pk);
    CHECK(smppk_gsm_fill(6) == 1 && smppk_gsm_fill(7) == 0 && smppk_gsm_fill(1) == 6 && smppk_gsm_fill(0) == 0 && smppk_gsm_fill(5) == 2, "[gsm-pack] fill bits");
    for (it = 0; it < fk_iters(3000); it++) {
        size_t n = fk_size(&r, 400), i, rn;
        unsigned fill = fk_below(&r, 7);
        uint8_t s[400];
        int ambiguous;
        for (i = 0; i < n; i++)
            s[i] = (uint8_t)fk_below(&r, 128);
        dyn_sb_init(&pk);
        dyn_sb_init(&un);
        CHECK(smppk_gsm_pack(s, n, fill, &pk) == 0, "pack");
        rn = n ? ref_pack(s, n, fill, ref) : 0;
        CHECK(pk.n == rn && (rn == 0 || !memcmp(pk.p, ref, rn)), "[gsm-pack] differs from the bit-string model n=%zu fill=%u", n, fill);
        CHECK(smppk_gsm_unpack((const uint8_t*)pk.p, pk.n, fill, &un) == 0, "unpack");
        ambiguous = n > 0 && s[n - 1] == 0 && 8 * pk.n - fill - 7 * n == 0;
        if (ambiguous)
            CHECK(un.n == n - 1 && (n == 1 || !memcmp(un.p, s, n - 1)), "[gsm-pack] ambiguous trailing '@' rule n=%zu fill=%u", n, fill);
        else
            CHECK(un.n == n && (n == 0 || !memcmp(un.p, s, n)), "[gsm-pack] unpack(pack(x)) n=%zu fill=%u got=%zu", n, fill, un.n);
        dyn_sb_free(&pk);
        dyn_sb_free(&un);
    }
}

static void text_tests(void)
{
    fk_rng_t r = fk_stream("text");
    unsigned long it;
    static const uint32_t pool[] = { 'a', 'Z', '0', ' ', '@', '$', '_', 0xA3, 0xE9, 0x394, '{', '}', '[', ']', '\\', '|', '^', '~', 0x20AC, 0x0A, 0x0D, 0x0C, 0xE7, 0x4E2D, 0x1F600, 0x10FFFF, 0xFF, 0x80, 0x7F, '`', 0x2018 };
    static const uint8_t bad[][4] = { { 0xC0, 0x80 }, { 0xED, 0xA0, 0x80 }, { 0xF4, 0x90, 0x80, 0x80 }, { 0xE0, 0x80, 0x80 }, { 0xC2 }, { 0x80 }, { 0xFF }, { 0xF8, 0x88, 0x80, 0x80 } };
    size_t i;
    dyn_sb_t o;
    for (i = 0; i < sizeof bad / sizeof bad[0]; i++) {
        size_t l = bad[i][0] >= 0xF0 ? 4 : bad[i][0] >= 0xE0 ? 3 : bad[i][0] >= 0xC0 ? 2 : 1;
        dyn_sb_init(&o);
        CHECK(!smppk_utf8_valid(bad[i], l) && smppk_text_kind(bad[i], l) == SMPPK_EBAD && smppk_ucs2_encode(bad[i], l, &o) == SMPPK_EBAD && smppk_gsm_septets(bad[i], l, &o) == SMPPK_EBAD
                && smppk_latin1_encode(bad[i], l, 0, &o) == SMPPK_EBAD && o.n == 0,
            "[text] invalid utf-8 vector %zu", i);
        dyn_sb_free(&o);
    }
    for (it = 0; it < fk_iters(4000); it++) {
        size_t n = fk_size(&r, 60), i;
        dyn_sb_t u, a, b, c;
        int gsm_ok = 1, l1_ok = 1, as_ok = 1;
        dyn_sb_init(&u);
        for (i = 0; i < n; i++) {
            uint32_t cp = pool[fk_below(&r, sizeof pool / sizeof pool[0])];
            if (ref_code(cp) < 0)
                gsm_ok = 0;
            if (cp > 0xFF)
                l1_ok = 0;
            if (cp > 0x7F)
                as_ok = 0;
            put_u8(&u, cp);
        }
        CHECK(smppk_utf8_valid((const uint8_t*)u.p, u.n), "[text] generated text valid");
        CHECK(smppk_text_kind((const uint8_t*)u.p, u.n) == (gsm_ok ? SMPPK_ENC_GSM7 : SMPPK_ENC_UCS2), "[text] kind");
        dyn_sb_init(&a);
        dyn_sb_init(&b);
        dyn_sb_init(&c);
        CHECK(smppk_ucs2_encode((const uint8_t*)u.p, u.n, &a) == 0 && smppk_ucs2_to_utf8((const uint8_t*)a.p, a.n, &b) == 0 && b.n == u.n && (u.n == 0 || !memcmp(b.p, u.p, u.n)), "[text] ucs2 round trip");
        a.n = b.n = 0;
        if (gsm_ok) {
            CHECK(smppk_gsm_septets((const uint8_t*)u.p, u.n, &a) == 0 && smppk_gsm_to_utf8((const uint8_t*)a.p, a.n, &b) == 0 && b.n == u.n && (u.n == 0 || !memcmp(b.p, u.p, u.n)), "[text] gsm round trip");
        } else
            CHECK(smppk_gsm_septets((const uint8_t*)u.p, u.n, &a) == SMPPK_EBAD, "[text] gsm refuses");
        a.n = b.n = 0;
        CHECK((smppk_latin1_encode((const uint8_t*)u.p, u.n, 0, &a) == 0) == l1_ok, "[text] latin1 acceptance");
        if (l1_ok)
            CHECK(smppk_latin1_to_utf8((const uint8_t*)a.p, a.n, 0, &b) == 0 && b.n == u.n && (u.n == 0 || !memcmp(b.p, u.p, u.n)), "[text] latin1 round trip");
        a.n = b.n = 0;
        CHECK((smppk_latin1_encode((const uint8_t*)u.p, u.n, 1, &c) == 0) == as_ok, "[text] ascii acceptance");
        dyn_sb_free(&u);
        dyn_sb_free(&a);
        dyn_sb_free(&b);
        dyn_sb_free(&c);
    }
    {
        static const uint8_t lone[] = { 0xD8, 0x00, 0x00, 0x41, 0xDC, 0x00, 0xD8, 0x3D, 0xDE, 0x00, 0x00 };
        dyn_sb_init(&o);
        smppk_ucs2_to_utf8(lone, sizeof lone, &o);
        CHECK(o.n == 3 + 1 + 3 + 4 + 3 && !memcmp(o.p, "\xEF\xBF\xBD" "A\xEF\xBF\xBD\xF0\x9F\x98\x80\xEF\xBF\xBD", o.n), "[text] ucs2 decode of lone surrogates and odd tail: %zu", o.n);
        dyn_sb_free(&o);
    }
}

static void split_tests(void)
{
    fk_rng_t r = fk_stream("split");
    unsigned long it;
    uint32_t off[300], len[300];
    size_t np;
    uint8_t u[2048];
    CHECK(smppk_split(u, 0, SMPPK_U_BYTES, 140, 134, off, len, 255, &np) == 0 && np == 1 && len[0] == 0, "[split] empty is one part");
    memset(u, 'a', sizeof u);
    CHECK(smppk_split(u, 160, SMPPK_U_GSM7, 160, 153, off, len, 255, &np) == 0 && np == 1 && len[0] == 160, "[split] 160 septets fit one");
    CHECK(smppk_split(u, 161, SMPPK_U_GSM7, 160, 153, off, len, 255, &np) == 0 && np == 2 && len[0] == 153 && len[1] == 8 && off[1] == 153, "[split] 161 septets are 153+8");
    CHECK(smppk_split(u, 300, SMPPK_U_BYTES, 140, 134, off, len, 2, &np) == SMPPK_EARG, "[split] more parts than allowed");
    CHECK(smppk_split(u, 3, SMPPK_U_UCS2, 140, 134, off, len, 255, &np) == SMPPK_EARG, "[split] odd ucs2 length");
    CHECK(smppk_split(u, 10, SMPPK_U_GSM7, 1, 1, off, len, 255, &np) == SMPPK_EARG, "[split] cap below one escape pair");
    for (it = 0; it < fk_iters(3000); it++) {
        size_t kind = fk_below(&r, 3), n = fk_size(&r, 1200), i, pos = 0, first, part;
        int rc;
        if (kind == SMPPK_U_UCS2)
            n &= ~(size_t)1;
        if (kind == SMPPK_U_GSM7) {
            for (i = 0; i < n; i++)
                u[i] = fk_chance(&r, 15) ? 0x1B : (uint8_t)fk_below(&r, 0x7F);
            for (i = 0; i + 1 < n; i++)
                if (u[i] == 0x1B)
                    u[++i] = (uint8_t)(0x28 + fk_below(&r, 4));
            if (n && u[n - 1] == 0x1B)
                n--;
        } else if (kind == SMPPK_U_UCS2) {
            for (i = 0; i + 1 < n; i += 2) {
                if (fk_chance(&r, 20) && i + 3 < n) {
                    u[i] = (uint8_t)(0xD8 + fk_below(&r, 4));
                    u[i + 1] = (uint8_t)fk_next(&r);
                    u[i + 2] = (uint8_t)(0xDC + fk_below(&r, 4));
                    u[i + 3] = (uint8_t)fk_next(&r);
                    i += 2;
                } else {
                    u[i] = (uint8_t)fk_below(&r, 0xD0);
                    u[i + 1] = (uint8_t)fk_next(&r);
                }
            }
        } else
            fk_bytes(&r, u, n);
        part = kind == SMPPK_U_GSM7 ? 153 : kind == SMPPK_U_UCS2 ? 134 : 134;
        first = kind == SMPPK_U_GSM7 ? 160 : 140;
        rc = smppk_split(u, n, (int)kind, first, part, off, len, 255, &np);
        if (rc != 0) {
            CHECK(n > part * 255 - 4 || 0, "[split] refused n=%zu kind=%zu", n, kind);
            continue;
        }
        for (i = 0; i < np; i++) {
            CHECK(off[i] == pos && len[i] <= (np == 1 ? first : part) && (len[i] > 0 || n == 0), "[split] part %zu off=%u len=%u", i, off[i], len[i]);
            pos += len[i];
            if (np > 1 && i + 1 < np) {
                size_t e = off[i] + len[i];
                if (kind == SMPPK_U_GSM7) {
                    size_t k = off[i], boundary = 0;
                    while (k < e) {
                        k += u[k] == 0x1B ? 2 : 1;
                    }
                    boundary = k == e;
                    CHECK(boundary, "[split] cut inside an ESC pair");
                } else if (kind == SMPPK_U_UCS2)
                    CHECK((len[i] & 1) == 0 && (u[e - 2] & 0xFC) != 0xD8, "[split] cut inside a surrogate pair");
                if (np > 1 && i + 1 < np)
                    CHECK(len[i] + (kind == SMPPK_U_GSM7 ? 2 : kind == SMPPK_U_UCS2 ? 4 : 1) > part || len[i] >= part - 3, "[split] parts are greedy: %u of %zu", len[i], part);
            }
        }
        CHECK(pos == n, "[split] covers input: %zu of %zu", pos, n);
    }
}

static void udh_tests(void)
{
    smppk_concat_t c;
    size_t l;
    static const uint8_t ok8[] = { 0x05, 0x00, 0x03, 0x2A, 0x03, 0x02, 'x' };
    static const uint8_t ok16[] = { 0x06, 0x08, 0x04, 0x01, 0x02, 0x04, 0x04 };
    static const uint8_t multi[] = { 0x0E, 0x24, 0x01, 0xAA, 0x05, 0x04, 0x0B, 0x84, 0x23, 0xF0, 0x00, 0x03, 0x07, 0x02, 0x01 };
    static const uint8_t trunc[] = { 0x05, 0x00, 0x03, 0x2A };
    static const uint8_t over[] = { 0x03, 0x00, 0x03, 0x2A, 0x03, 0x02, 0x01 };
    static const uint8_t zero_total[] = { 0x05, 0x00, 0x03, 0x2A, 0x00, 0x01 };
    static const uint8_t seq_over[] = { 0x05, 0x00, 0x03, 0x2A, 0x02, 0x03 };
    CHECK(smppk_udh_parse(ok8, sizeof ok8, &l, &c) == 0 && l == 6 && c.found && c.ref == 0x2A && c.total == 3 && c.seq == 2, "[udh] 8-bit parse");
    CHECK(smppk_udh_parse(ok16, sizeof ok16, &l, &c) == 0 && l == 7 && c.found && c.ref == 0x0102 && c.total == 4 && c.seq == 4, "[udh] 16-bit parse");
    CHECK(smppk_udh_parse(multi, sizeof multi, &l, &c) == 0 && l == 15 && c.found && c.ref == 7 && c.total == 2 && c.seq == 1, "[udh] concat after other elements (ports)");
    CHECK(smppk_udh_parse(trunc, sizeof trunc, &l, &c) == SMPPK_EBAD, "[udh] truncated UDH");
    CHECK(smppk_udh_parse(over, sizeof over, &l, &c) == SMPPK_EBAD, "[udh] element overruns UDHL");
    CHECK(smppk_udh_parse(zero_total, sizeof zero_total, &l, &c) == 0 && !c.found, "[udh] total 0 ignored");
    CHECK(smppk_udh_parse(seq_over, sizeof seq_over, &l, &c) == 0 && !c.found, "[udh] seq above total ignored");
    CHECK(smppk_udh_parse(ok8, 0, &l, &c) == SMPPK_EBAD, "[udh] empty");
}

static void dlr_tests(void)
{
    smppk_dlr_t d;
    static const char a[] = "id:0123456789 sub:001 dlvrd:001 submit date:2301011200 done date:2301011205 stat:DELIVRD err:000 text:Hello World";
    static const char b[] = "ID:abc-DEF_1 SUB:002 DLVRD:000 SUBMIT DATE:230101120000 DONE DATE:230101120500 STAT:UNDELIV ERR:069 Text:";
    static const char c[] = "id:7 stat:EXPIRED text:sub:1 stat:x id:9";
    static const char e[] = "sub:001 dlvrd:001 stat:DELIVRD";
    static const char f[] = "id:42 sub:001 dlvrd:001";
    dyn_sb_t o;
    CHECK(smppk_dlr_parse(a, sizeof a - 1, &d) && d.id_n == 10 && !memcmp(d.id, "0123456789", 10) && d.sub_n == 3 && d.dlvrd_n == 3 && d.submit_date_n == 10 && d.done_date_n == 10 && d.stat_n == 7
            && !memcmp(d.stat, "DELIVRD", 7) && d.err_n == 3 && d.text_n == 11 && !memcmp(d.text, "Hello World", 11),
        "[dlr] spec layout");
    CHECK(smppk_dlr_parse(b, sizeof b - 1, &d) && d.id_n == 9 && d.stat_n == 7 && !memcmp(d.stat, "UNDELIV", 7) && d.submit_date_n == 12 && d.err_n == 3 && d.text_n == 0, "[dlr] upper case keys, empty text");
    CHECK(smppk_dlr_parse(c, sizeof c - 1, &d) && d.id_n == 1 && d.stat_n == 7 && d.text_n == strlen("sub:1 stat:x id:9") && d.sub_n == 0, "[dlr] text swallows later keys");
    CHECK(!smppk_dlr_parse(e, sizeof e - 1, &d) && !smppk_dlr_parse(f, sizeof f - 1, &d) && !smppk_dlr_parse("", 0, &d) && !smppk_dlr_parse("hello", 5, &d), "[dlr] id and stat required");
    dyn_sb_init(&o);
    smppk_dlr_format(&o, "99", "001", "001", "2301011200", "2301011201", "DELIVRD", "000", "Hi");
    CHECK(smppk_dlr_parse(o.p, o.n, &d) && d.id_n == 2 && d.done_date_n == 10 && d.text_n == 2, "[dlr] format then parse");
    dyn_sb_free(&o);
}

typedef struct {
    uint32_t seq, cmd;
    uint64_t deadline;
    void* cookie;
    int live;
} wm_t;

static void win_tests(void)
{
    fk_rng_t r = fk_stream("win");
    unsigned long it;
    smppk_win_t* w;
    wm_t m[64];
    uint64_t now = 1000;
    uint32_t window = 8, i;
    size_t live = 0;
    uint32_t seq, cmd;
    void* ck;
    memset(m, 0, sizeof m);
    CHECK(!smppk_win_new(0, 10), "[win] window 0 refused");
    w = smppk_win_new(window, 500);
    CHECK(w && smppk_win_size(w) == 8 && smppk_win_inflight(w) == 0 && smppk_win_deadline(w) == 0, "[win] new");
    for (i = 0; i < 8; i++)
        CHECK(smppk_win_open(w, now, SMPPK_SUBMIT_SM, (void*)(uintptr_t)(i + 1)) == i + 1, "[win] sequential numbers start at 1");
    CHECK(smppk_win_open(w, now, SMPPK_SUBMIT_SM, NULL) == 0 && smppk_win_inflight(w) == 8, "[win] full window refuses");
    CHECK(smppk_win_close(w, 3, &cmd, &ck) == 1 && cmd == SMPPK_SUBMIT_SM && ck == (void*)(uintptr_t)3, "[win] close");
    CHECK(smppk_win_close(w, 3, &cmd, &ck) == 0 && smppk_win_close(w, 0, &cmd, &ck) == 0 && smppk_win_close(w, 99, &cmd, &ck) == 0, "[win] unknown or repeated seq");
    CHECK(smppk_win_open(w, now, SMPPK_QUERY_SM, NULL) == 9, "[win] number after close continues");
    for (i = 0; smppk_win_drain(w, &seq, &ck); i++)
        ;
    CHECK(i == 8 && smppk_win_inflight(w) == 0, "[win] drain %u", i);
    smppk_win_free(w);
    if (getenv("SMPPK_LONG")) {
        uint64_t k;
        uint32_t s = 0, last = 0, cid;
        void* ck;
        smppk_win_t* v = smppk_win_new(2, 100);
        CHECK(v != NULL, "[win] long wrap window");
        for (k = 0; v && k < 0x80000001ull; k++) {
            s = smppk_win_open(v, 0, 1, NULL);
            if (s == 0 || (k > 0 && s != (last >= 0x7FFFFFFFu ? 1u : last + 1)))
                break;
            last = s;
            smppk_win_close(v, s, &cid, &ck);
        }
        CHECK(v && k == 0x80000001ull && s == 2, "[win] sequence numbers wrap from 0x7FFFFFFF to 1 and never yield 0");
        smppk_win_free(v);
    }
    w = smppk_win_new(4, 100);
    {
        smppk_win_t* v = w;
        uint32_t k;
        for (k = 0; k < 5; k++) {
            uint32_t s1 = smppk_win_open(v, 0, 1, NULL);
            CHECK(s1 != 0, "open");
            smppk_win_close(v, s1, &cmd, &ck);
        }
    }
    smppk_win_free(w);
    {
        uint32_t s1, s2, s3;
        w = smppk_win_new(3, 100);
        s1 = smppk_win_open(w, 10, 1, (void*)1);
        s2 = smppk_win_open(w, 20, 1, (void*)2);
        s3 = smppk_win_open(w, 30, 1, (void*)3);
        CHECK(smppk_win_deadline(w) == 110, "[win] deadline of the oldest");
        CHECK(!smppk_win_expire(w, 109, &seq, &ck), "[win] nothing due before the deadline");
        smppk_win_close(w, s1, &cmd, &ck);
        CHECK(smppk_win_deadline(w) == 120, "[win] deadline moves after close");
        CHECK(smppk_win_expire(w, 125, &seq, &ck) == 1 && seq == s2 && ck == (void*)2 && !smppk_win_expire(w, 125, &seq, &ck), "[win] expire one in order");
        CHECK(smppk_win_expire(w, 1000, &seq, &ck) == 1 && seq == s3 && smppk_win_inflight(w) == 0 && !smppk_win_expire(w, 1000, &seq, &ck), "[win] expire last");
        smppk_win_free(w);
    }
    {
        smppk_win_t* v = smppk_win_new(2, 1);
        uint32_t k, a = 0, b;
        for (k = 0; k < 3; k++) {
            if (k == 0) {
                a = smppk_win_open(v, 0, 1, NULL);
                CHECK(a == 1, "first seq");
            }
        }
        b = smppk_win_open(v, 0, 1, NULL);
        CHECK(b == 2, "second seq");
        smppk_win_free(v);
    }
    w = smppk_win_new(window, 300);
    for (it = 0; it < fk_iters(20000); it++) {
        uint32_t op = fk_below(&r, 4);
        now += fk_below(&r, 60);
        if (op <= 1) {
            uint32_t s = smppk_win_open(w, now, 4 + op, (void*)(uintptr_t)(it + 1));
            if (live >= window)
                CHECK(s == 0, "[win] open on a full window");
            else {
                size_t k;
                CHECK(s != 0, "[win] open with room");
                for (k = 0; k < 64; k++)
                    CHECK(!(m[k].live && m[k].seq == s), "[win] seq reuse while in flight %u", s);
                for (k = 0; k < 64 && m[k].live; k++)
                    ;
                m[k].live = 1;
                m[k].seq = s;
                m[k].cmd = 4 + op;
                m[k].deadline = now + 300;
                m[k].cookie = (void*)(uintptr_t)(it + 1);
                live++;
            }
        } else if (op == 2 && live) {
            size_t k = fk_below(&r, 64);
            while (!m[k % 64].live)
                k++;
            k %= 64;
            CHECK(smppk_win_close(w, m[k].seq, &cmd, &ck) == 1 && cmd == m[k].cmd && ck == m[k].cookie, "[win] close matches the model");
            m[k].live = 0;
            live--;
        } else if (op == 3) {
            uint32_t es;
            void* ec;
            size_t best = 64, k;
            for (k = 0; k < 64; k++)
                if (m[k].live && (best == 64 || m[k].deadline < m[best].deadline || (m[k].deadline == m[best].deadline && (uintptr_t)m[k].cookie < (uintptr_t)m[best].cookie)))
                    best = k;
            if (best != 64 && m[best].deadline <= now) {
                CHECK(smppk_win_expire(w, now, &es, &ec) == 1 && es == m[best].seq && ec == m[best].cookie, "[win] expire order vs model");
                m[best].live = 0;
                live--;
            } else
                CHECK(smppk_win_expire(w, now, &es, &ec) == 0, "[win] expire when nothing is due");
        }
        CHECK(smppk_win_inflight(w) == live, "[win] in flight %u vs %zu", smppk_win_inflight(w), live);
    }
    smppk_win_free(w);
    CHECK(smppk_backoff(100, 1000, 0, 0) == 50 && smppk_backoff(100, 1000, 0, 1000) == 100 && smppk_backoff(100, 1000, 3, 1000) == 800 && smppk_backoff(100, 1000, 4, 1000) == 1000
            && smppk_backoff(100, 1000, 60, 1000) == 1000 && smppk_backoff(100, 1000, 60, 0) == 500 && smppk_backoff(1, 1, 5, 7) <= 1,
        "[win] backoff bounds");
    CHECK(smppk_backoff((uint64_t)40000000000000000, (uint64_t)40000000000000000, 0, 1000) == (uint64_t)40000000000000000
            && smppk_backoff(1, UINT64_MAX, 64, 1000) == UINT64_MAX - 1 && smppk_backoff(3, UINT64_MAX, 70, 500) == 13835058055282163710ull,
        "[win] backoff near 2^64");
    {
        uint32_t a = 0, k;
        smppk_win_t* v = smppk_win_new(2, 1000);
        for (k = 0; k < 4; k++) {
            uint32_t s = smppk_win_open(v, 0, 1, NULL);
            if (k == 0)
                a = s;
            smppk_win_close(v, s, &cmd, &ck);
        }
        CHECK(a == 1, "[win] first");
        smppk_win_free(v);
    }
}

typedef struct {
    int live;
    uint8_t key;
    unsigned ref, total, have;
    uint8_t got[8];
    uint8_t data[8][3];
} rm_t;

static void reasm_tests(void)
{
    fk_rng_t r = fk_stream("reasm");
    unsigned long it;
    smppk_reasm_t* a;
    smppk_asm_t out;
    uint64_t now = 0, ev, du, ex;
    rm_t m[4];
    size_t k, order[4], nord = 0;
    memset(m, 0, sizeof m);
    a = smppk_reasm_new(3, 0, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"k", 1, 5, 2, 2, (const uint8_t*)"BB", 2, (const uint8_t*)"M", 1, &out) == 0, "[reasm] first part stored");
    CHECK(smppk_reasm_add(a, 1, (const uint8_t*)"k", 1, 5, 2, 2, (const uint8_t*)"XX", 2, (const uint8_t*)"M", 1, &out) == 0, "[reasm] duplicate ignored");
    CHECK(smppk_reasm_add(a, 2, (const uint8_t*)"k", 1, 5, 2, 1, (const uint8_t*)"AA", 2, (const uint8_t*)"N", 1, &out) == 1 && out.data.n == 4 && !memcmp(out.data.p, "AABB", 4) && out.meta.n == 1 && out.meta.p[0] == 'M' && out.have == 2 && out.total == 2, "[reasm] complete in order");
    dyn_sb_free(&out.data);
    dyn_sb_free(&out.meta);
    CHECK(smppk_reasm_count(a) == 0 && smppk_reasm_bytes(a) == 0, "[reasm] empty after completion");
    CHECK(smppk_reasm_add(a, 3, (const uint8_t*)"k", 1, 6, 3, 2, (const uint8_t*)"22", 2, (const uint8_t*)"", 0, &out) == 0, "stored");
    CHECK(smppk_reasm_add(a, 3, (const uint8_t*)"k", 1, 6, 4, 2, (const uint8_t*)"22", 2, (const uint8_t*)"", 0, &out) == 0 && smppk_reasm_count(a) == 1, "[reasm] total mismatch replaces the entry");
    CHECK(smppk_reasm_add(a, 3, (const uint8_t*)"k", 1, 6, 4, 0, (const uint8_t*)"22", 2, (const uint8_t*)"", 0, &out) == SMPPK_EARG && smppk_reasm_add(a, 3, (const uint8_t*)"k", 1, 6, 4, 5, (const uint8_t*)"22", 2, (const uint8_t*)"", 0, &out) == SMPPK_EARG
            && smppk_reasm_add(a, 3, (const uint8_t*)"k", 1, 6, 0, 1, (const uint8_t*)"22", 2, (const uint8_t*)"", 0, &out) == SMPPK_EARG,
        "[reasm] seq and total range");
    CHECK(!smppk_reasm_expire(a, 500, &out), "[reasm] not yet expired");
    CHECK(smppk_reasm_expire(a, 1003, &out) == 1 && out.have == 1 && out.total == 4 && out.data.n == 2, "[reasm] expired partial message");
    dyn_sb_free(&out.data);
    dyn_sb_free(&out.meta);
    smppk_reasm_stats(a, &ev, &du, &ex);
    CHECK(ev == 1 && du == 1 && ex == 1, "[reasm] counters %llu %llu %llu", (unsigned long long)ev, (unsigned long long)du, (unsigned long long)ex);
    smppk_reasm_free(a);
    a = smppk_reasm_new(2, 6, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 2, 1, (const uint8_t*)"1234", 4, (const uint8_t*)"", 0, &out) == 0, "stored a");
    CHECK(smppk_reasm_add(a, 1, (const uint8_t*)"b", 1, 1, 2, 1, (const uint8_t*)"abc", 3, (const uint8_t*)"", 0, &out) == 0 && smppk_reasm_count(a) == 1 && smppk_reasm_bytes(a) == 3, "[reasm] byte cap evicts the oldest");
    CHECK(smppk_reasm_add(a, 1, (const uint8_t*)"c", 1, 1, 2, 1, (const uint8_t*)"1234567", 7, (const uint8_t*)"", 0, &out) == SMPPK_ELONG, "[reasm] one part over the byte cap");
    smppk_reasm_free(a);
    a = smppk_reasm_new(3, 8, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 2, 1, (const uint8_t*)"1234", 4, (const uint8_t*)"", 0, &out) == 0 && smppk_reasm_add(a, 1, (const uint8_t*)"b", 1, 1, 2, 1, (const uint8_t*)"5678", 4, (const uint8_t*)"", 0, &out) == 0, "[reasm] two entries at the cap");
    CHECK(smppk_reasm_add(a, 2, (const uint8_t*)"a", 1, 1, 2, 2, (const uint8_t*)"ZZ", 2, (const uint8_t*)"", 0, &out) == 1 && out.data.n == 6 && !memcmp(out.data.p, "1234ZZ", 6) && smppk_reasm_count(a) == 0, "[reasm] the part's own entry survives the eviction of another");
    dyn_sb_free(&out.data);
    dyn_sb_free(&out.meta);
    smppk_reasm_free(a);
    a = smppk_reasm_new(3, 8, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 2, 1, (const uint8_t*)"1234", 4, (const uint8_t*)"", 0, &out) == 0 && smppk_reasm_add(a, 1, (const uint8_t*)"b", 1, 1, 2, 1, (const uint8_t*)"5678", 4, (const uint8_t*)"", 0, &out) == 0, "[reasm] two entries at the cap again");
    CHECK(smppk_reasm_add(a, 2, (const uint8_t*)"b", 1, 1, 2, 2, (const uint8_t*)"ZZ", 2, (const uint8_t*)"", 0, &out) == 1 && out.data.n == 6 && !memcmp(out.data.p, "5678ZZ", 6) && smppk_reasm_count(a) == 0, "[reasm] eviction of an older entry keeps the target index valid");
    dyn_sb_free(&out.data);
    dyn_sb_free(&out.meta);
    smppk_reasm_free(a);
    a = smppk_reasm_new(3, 20, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 3, 1, (const uint8_t*)"1234", 4, (const uint8_t*)"MMMMMMMMMM", 10, &out) == 0 && smppk_reasm_bytes(a) == 14, "[reasm] the kept first PDU is counted");
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 3, 2, (const uint8_t*)"5678", 4, (const uint8_t*)"NNNNNNNNNN", 10, &out) == 0 && smppk_reasm_bytes(a) == 18, "[reasm] a later PDU is not kept");
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"b", 1, 1, 2, 1, (const uint8_t*)"ab", 2, (const uint8_t*)"M", 1, &out) == 0 && smppk_reasm_count(a) == 1 && smppk_reasm_bytes(a) == 3, "[reasm] the first PDU counts towards eviction");
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"c", 1, 1, 2, 1, (const uint8_t*)"1234567890", 10, (const uint8_t*)"MMMMMMMMMMM", 11, &out) == SMPPK_ELONG && smppk_reasm_count(a) == 1 && smppk_reasm_bytes(a) == 3, "[reasm] part and first PDU over the cap, nothing evicted");
    smppk_reasm_free(a);
    a = smppk_reasm_new(3, 8, 1000);
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 3, 1, (const uint8_t*)"1234", 4, (const uint8_t*)"MM", 2, &out) == 0 && smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 3, 2, (const uint8_t*)"567", 3, (const uint8_t*)"MM", 2, &out) == 0 && smppk_reasm_count(a) == 1 && smppk_reasm_bytes(a) == 5, "[reasm] an entry over the cap alone restarts with this PDU");
    CHECK(smppk_reasm_add(a, 0, (const uint8_t*)"a", 1, 1, 3, 3, (const uint8_t*)"1234567", 7, (const uint8_t*)"MMMMM", 5, &out) == SMPPK_ELONG && smppk_reasm_count(a) == 0 && smppk_reasm_bytes(a) == 0, "[reasm] restart that cannot fit");
    smppk_reasm_free(a);
    a = smppk_reasm_new(300, 0, 1000);
    {
        unsigned m, done = 0;
        for (m = 0; m < 200; m++) {
            uint8_t kk[2] = { (uint8_t)m, (uint8_t)(m >> 8) };
            if (smppk_reasm_add(a, 0, kk, 2, 7, 2, 1, (const uint8_t*)"ab", 2, (const uint8_t*)"m", 1, &out) != 0)
                break;
        }
        CHECK(m == 200 && smppk_reasm_count(a) == 200 && smppk_reasm_bytes(a) == 600, "[reasm] 200 concurrent messages grow the table");
        for (m = 200; m-- > 0;) {
            uint8_t kk[2] = { (uint8_t)m, (uint8_t)(m >> 8) };
            if (smppk_reasm_add(a, 1, kk, 2, 7, 2, 2, (const uint8_t*)"cd", 2, (const uint8_t*)"m", 1, &out) == 1) {
                if (out.data.n == 4 && !memcmp(out.data.p, "abcd", 4))
                    done++;
                dyn_sb_free(&out.data);
                dyn_sb_free(&out.meta);
            }
        }
        CHECK(done == 200 && smppk_reasm_count(a) == 0 && smppk_reasm_bytes(a) == 0, "[reasm] all 200 complete");
    }
    smppk_reasm_free(a);
    a = smppk_reasm_new(3, 0, 100);
    for (it = 0; it < fk_iters(8000); it++) {
        unsigned key = fk_below(&r, 4), ref = 1 + fk_below(&r, 2), total = 1 + fk_below(&r, 4), seq = 1 + fk_below(&r, total);
        uint8_t kb = (uint8_t)('a' + key), d[3];
        int rc, idx = -1;
        size_t i;
        now += fk_below(&r, 30);
        while (smppk_reasm_expire(a, now, &out) == 1) {
            size_t j;
            int found = 0;
            for (j = 0; j < nord; j++) {
                rm_t* e = &m[order[j]];
                if (e->have == out.have && e->total == out.total) {
                    size_t q, want = 0;
                    for (q = 0; q < e->total; q++)
                        if (e->got[q])
                            want += 3;
                    if (want == out.data.n) {
                        found = 1;
                        e->live = 0;
                        memmove(&order[j], &order[j + 1], (nord - j - 1) * sizeof order[0]);
                        nord--;
                        break;
                    }
                }
            }
            CHECK(found, "[reasm] expired entry matches the model (have=%u total=%u)", out.have, out.total);
            dyn_sb_free(&out.data);
            dyn_sb_free(&out.meta);
        }
        for (i = 0; i < 4; i++)
            if (m[i].live && m[i].key == kb && m[i].ref == ref)
                idx = (int)i;
        d[0] = kb;
        d[1] = (uint8_t)seq;
        d[2] = (uint8_t)ref;
        if (idx >= 0 && m[idx].total != total) {
            size_t j;
            m[idx].live = 0;
            for (j = 0; j < nord; j++)
                if (order[j] == (size_t)idx) {
                    memmove(&order[j], &order[j + 1], (nord - j - 1) * sizeof order[0]);
                    nord--;
                    break;
                }
            idx = -1;
        }
        if (idx < 0 && nord == 3) {
            m[order[0]].live = 0;
            memmove(&order[0], &order[1], 2 * sizeof order[0]);
            nord--;
        }
        rc = smppk_reasm_add(a, now, &kb, 1, ref, total, seq, d, 3, (const uint8_t*)"m", 1, &out);
        if (idx < 0) {
            for (idx = 0; idx < 4 && m[idx].live; idx++)
                ;
            memset(&m[idx], 0, sizeof m[idx]);
            m[idx].live = 1;
            m[idx].key = kb;
            m[idx].ref = ref;
            m[idx].total = total;
            order[nord++] = (size_t)idx;
            now = now + 0;
            m[idx].have = 0;
            (void)0;
        }
        if (!m[idx].got[seq - 1]) {
            m[idx].got[seq - 1] = 1;
            m[idx].have++;
            memcpy(m[idx].data[seq - 1], d, 3);
        }
        if (m[idx].have == m[idx].total) {
            CHECK(rc == 1 && out.data.n == 3u * total && out.have == total, "[reasm] completes exactly when the model does");
            for (k = 0; rc == 1 && k < total; k++)
                CHECK(!memcmp(out.data.p + 3 * k, m[idx].data[k], 3), "[reasm] part order %zu", k);
            if (rc == 1) {
                dyn_sb_free(&out.data);
                dyn_sb_free(&out.meta);
            }
            m[idx].live = 0;
            for (k = 0; k < nord; k++)
                if (order[k] == (size_t)idx) {
                    memmove(&order[k], &order[k + 1], (nord - k - 1) * sizeof order[0]);
                    nord--;
                    break;
                }
        } else
            CHECK(rc == 0, "[reasm] stored (rc=%d)", rc);
        CHECK(smppk_reasm_count(a) == nord, "[reasm] entries %zu vs %zu", smppk_reasm_count(a), nord);
    }
    smppk_reasm_free(a);
}

static void frame_tests(void)
{
    fk_rng_t r = fk_stream("frame");
    unsigned long it;
    smppk_frame_t f;
    size_t used;
    uint8_t buf[300];
    dyn_sb_t o;
    smppk_pdu_t p;
    smppk_frame_init(&f, 64);
    {
        static const uint8_t a[] = { 0, 0, 0, 15, 0, 0, 0, 0 };
        static const uint8_t b[] = { 0, 0, 0, 65 };
        static const uint8_t c[] = { 0xFF, 0xFF, 0xFF, 0xFF };
        CHECK(smppk_frame_feed(&f, a, sizeof a, &used) == SMPPK_EBAD, "[frame] length 15");
        smppk_frame_reset(&f);
        CHECK(smppk_frame_feed(&f, b, sizeof b, &used) == SMPPK_ELONG, "[frame] length over the cap");
        smppk_frame_reset(&f);
        CHECK(smppk_frame_feed(&f, c, sizeof c, &used) == SMPPK_ELONG, "[frame] length 4 GiB");
        smppk_frame_reset(&f);
        CHECK(smppk_frame_feed(&f, a, 0, &used) == SMPPK_NEED && used == 0, "[frame] empty feed");
    }
    smppk_frame_free(&f);
    for (it = 0; it < fk_iters(2000); it++) {
        size_t n = 0, at = 0, got = 0, want = fk_below(&r, 6), i;
        dyn_sb_init(&o);
        for (i = 0; i < want; i++) {
            smppk_pdu_init(&p);
            p.id = SMPPK_ENQUIRE_LINK;
            p.seq = (uint32_t)(i + 1);
            if (fk_chance(&r, 50)) {
                p.id = SMPPK_DELIVER_SM | SMPPK_RESP;
                p.s[SS_MSGID] = S("m");
            }
            smppk_encode(&o, &p);
        }
        n = o.n;
        if (n)
            memcpy(buf, o.p, n);
        dyn_sb_free(&o);
        smppk_frame_init(&f, 64);
        while (at < n) {
            size_t c = fk_split(&r, n - at);
            size_t u2 = 0;
            int rc = smppk_frame_feed(&f, buf + at, c, &u2);
            at += u2;
            if (rc == SMPPK_OK) {
                smppk_pdu_init(&p);
                CHECK(smppk_decode((const uint8_t*)f.buf.p, f.buf.n, &p) == 0 && p.seq == got + 1, "[frame] pdu %zu", got);
                got++;
                smppk_frame_reset(&f);
            } else
                CHECK(rc == SMPPK_NEED && u2 == c, "[frame] need rc=%d used=%zu of %zu", rc, u2, c);
        }
        CHECK(got == want, "[frame] pdus %zu of %zu", got, want);
        smppk_frame_free(&f);
    }
}

typedef struct {
    smppk_pdu_t p;
    char strs[SS_COUNT][80];
    uint8_t sm[260];
    smppk_dest_t dests[4];
    char dstr[4][24];
    smppk_unsuc_t unsuc[3];
    char ustr[3][24];
    smppk_tlv_t tlv[4];
    uint8_t tv[4][12];
} gen_t;

static const uint32_t gen_ids[] = { SMPPK_BIND_TRANSMITTER, SMPPK_BIND_RECEIVER, SMPPK_BIND_TRANSCEIVER, SMPPK_BIND_TRANSMITTER | SMPPK_RESP, SMPPK_SUBMIT_SM, SMPPK_DELIVER_SM, SMPPK_SUBMIT_SM | SMPPK_RESP,
    SMPPK_DELIVER_SM | SMPPK_RESP, SMPPK_SUBMIT_MULTI, SMPPK_SUBMIT_MULTI | SMPPK_RESP, SMPPK_QUERY_SM, SMPPK_QUERY_SM | SMPPK_RESP, SMPPK_CANCEL_SM, SMPPK_CANCEL_SM | SMPPK_RESP, SMPPK_REPLACE_SM,
    SMPPK_REPLACE_SM | SMPPK_RESP, SMPPK_ENQUIRE_LINK, SMPPK_ENQUIRE_LINK | SMPPK_RESP, SMPPK_UNBIND, SMPPK_UNBIND | SMPPK_RESP, SMPPK_GENERIC_NACK, SMPPK_ALERT_NOTIFICATION, SMPPK_OUTBIND };

static const unsigned slot_max[SS_COUNT] = { 15, 8, 12, 40, 5, 64, 0, 0, 0, 20, 20, 20 };

static void gen_str(fk_rng_t* r, gen_t* g, int slot)
{
    unsigned n = slot_max[slot] ? fk_below(r, slot_max[slot] + 1) : 0;
    unsigned i;
    for (i = 0; i < n; i++)
        g->strs[slot][i] = (char)(0x20 + fk_below(r, 0x5F));
    g->strs[slot][n] = 0;
    g->p.s[slot].p = g->strs[slot];
    g->p.s[slot].n = n;
}

static void gen_time(fk_rng_t* r, gen_t* g, int slot)
{
    if (fk_chance(r, 50)) {
        strcpy(g->strs[slot], "");
        g->p.s[slot].n = 0;
    } else {
        snprintf(g->strs[slot], 24, "%02u%02u%02u%02u%02u%02u%u%02u%c", fk_below(r, 100), 1 + fk_below(r, 12), 1 + fk_below(r, 31), fk_below(r, 24), fk_below(r, 60), fk_below(r, 60), fk_below(r, 10), fk_below(r, 49), "+-"[fk_below(r, 2)]);
        g->p.s[slot].n = 16;
    }
    g->p.s[slot].p = g->strs[slot];
}

static void gen_pdu(fk_rng_t* r, gen_t* g)
{
    int i;
    uint32_t k;
    memset(g, 0, sizeof *g);
    smppk_pdu_init(&g->p);
    g->p.id = gen_ids[fk_below(r, sizeof gen_ids / sizeof gen_ids[0])];
    g->p.seq = fk_below(r, 0x7FFFFFFF) + 1;
    g->p.status = fk_chance(r, 80) ? 0 : fk_below(r, 0x200);
    for (i = 0; i < SS_COUNT; i++)
        gen_str(r, g, i);
    gen_time(r, g, SS_SCHED);
    gen_time(r, g, SS_VALID);
    gen_time(r, g, SS_FINAL);
    for (i = 0; i < SV_COUNT; i++)
        g->p.v[i] = (uint8_t)fk_next(r);
    g->p.sm_len = fk_below(r, 256);
    fk_bytes(r, g->sm, g->p.sm_len);
    g->p.sm = g->sm;
    g->p.ndests = 1 + fk_below(r, 4);
    for (k = 0; k < g->p.ndests; k++) {
        unsigned n = fk_below(r, 21), q;
        g->dests[k].flag = (uint8_t)(1 + fk_below(r, 2));
        g->dests[k].ton = (uint8_t)fk_next(r);
        g->dests[k].npi = (uint8_t)fk_next(r);
        for (q = 0; q < n; q++)
            g->dstr[k][q] = (char)(0x21 + fk_below(r, 0x5E));
        g->dstr[k][n] = 0;
        g->dests[k].addr.p = g->dstr[k];
        g->dests[k].addr.n = n;
        if (g->dests[k].flag == 2)
            g->dests[k].ton = g->dests[k].npi = 0;
    }
    g->p.dests = g->dests;
    g->p.nunsuc = fk_below(r, 4);
    for (k = 0; k < g->p.nunsuc; k++) {
        unsigned n = fk_below(r, 21), q;
        g->unsuc[k].ton = (uint8_t)fk_next(r);
        g->unsuc[k].npi = (uint8_t)fk_next(r);
        for (q = 0; q < n; q++)
            g->ustr[k][q] = (char)(0x21 + fk_below(r, 0x5E));
        g->ustr[k][n] = 0;
        g->unsuc[k].addr.p = g->ustr[k];
        g->unsuc[k].addr.n = n;
        g->unsuc[k].status = fk_next(r) & 0xFFFFFFFFu;
    }
    g->p.unsuc = g->unsuc;
    g->p.ntlv = fk_below(r, 5);
    if (g->p.id == SMPPK_UNBIND || g->p.id == SMPPK_ENQUIRE_LINK || g->p.id == SMPPK_GENERIC_NACK || (g->p.id & SMPPK_RESP && ((g->p.id & 0xFF) == 6 || (g->p.id & 0xFF) == 7 || (g->p.id & 0xFF) == 8 || (g->p.id & 0xFF) == 0x15)))
        g->p.ntlv = 0;
    for (k = 0; k < g->p.ntlv; k++) {
        g->tlv[k].tag = (uint16_t)fk_next(r);
        g->tlv[k].len = (uint16_t)fk_below(r, 12);
        fk_bytes(r, g->tv[k], g->tlv[k].len);
        g->tlv[k].p = g->tv[k];
    }
    g->p.tlv = g->tlv;
}

static void pdu_property_tests(void)
{
    fk_rng_t r = fk_stream("pdu-rt");
    unsigned long it;
    gen_t* g = (gen_t*)malloc(sizeof *g);
    if (!g)
        return;
    for (it = 0; it < fk_iters(6000); it++) {
        dyn_sb_t a, b;
        smppk_pdu_t q;
        uint32_t st;
        int rc;
        gen_pdu(&r, g);
        if (g->p.id & SMPPK_RESP && g->p.status)
            g->p.status = 0;
        if (g->p.id == SMPPK_GENERIC_NACK)
            g->p.status = fk_below(&r, 0x100);
        dyn_sb_init(&a);
        dyn_sb_init(&b);
        rc = enc(&a, &g->p);
        CHECK(rc == 0, "[pdu-rt] encode id=%08x rc=%d", g->p.id, rc);
        if (rc) {
            dyn_sb_free(&a);
            dyn_sb_free(&b);
            continue;
        }
        st = smppk_decode((const uint8_t*)a.p, a.n, &q);
        CHECK(st == 0 && q.id == g->p.id && q.seq == g->p.seq && q.status == g->p.status && q.len == a.n, "[pdu-rt] decode id=%08x st=%u", g->p.id, st);
        if (st == 0) {
            smppk_pdu_t q2;
            CHECK(enc(&b, &q) == 0 && b.n == a.n && !memcmp(a.p, b.p, a.n), "[pdu-rt] encode(decode(x)) != x for id=%08x", g->p.id);
            if (g->p.id == SMPPK_SUBMIT_SM || g->p.id == SMPPK_DELIVER_SM) {
                int i;
                for (i = 0; i < SS_COUNT; i++) {
                    int used = i == SS_SVC || i == SS_SRC || i == SS_DST || i == SS_SCHED || i == SS_VALID;
                    if (used)
                        CHECK(q.s[i].n == g->p.s[i].n && (q.s[i].n == 0 || !memcmp(q.s[i].p, g->p.s[i].p, q.s[i].n)), "[pdu-rt] string slot %d", i);
                }
                CHECK(q.sm_len == g->p.sm_len && (q.sm_len == 0 || !memcmp(q.sm, g->p.sm, q.sm_len)) && q.ntlv == g->p.ntlv && q.v[SV_DC] == g->p.v[SV_DC] && q.v[SV_ESM] == g->p.v[SV_ESM], "[pdu-rt] message and tlvs");
            }
            (void)q2;
        }
        smppk_pdu_free(&q);
        dyn_sb_free(&a);
        dyn_sb_free(&b);
    }
    r = fk_stream("pdu-mut");
    for (it = 0; it < fk_iters(20000); it++) {
        dyn_sb_t a;
        smppk_pdu_t q;
        uint32_t st;
        size_t len;
        uint8_t* copy;
        gen_pdu(&r, g);
        g->p.status = 0;
        dyn_sb_init(&a);
        if (enc(&a, &g->p) != 0) {
            dyn_sb_free(&a);
            continue;
        }
        len = a.n;
        copy = (uint8_t*)malloc(len + 1);
        if (!copy) {
            dyn_sb_free(&a);
            return;
        }
        memcpy(copy, a.p, len);
        fk_mutate(&r, copy, len, 1 + fk_below(&r, 4));
        if (fk_chance(&r, 30) && len > 16)
            len -= fk_below(&r, len - 16);
        if (fk_chance(&r, 70)) {
            copy[0] = (uint8_t)(len >> 24);
            copy[1] = (uint8_t)(len >> 16);
            copy[2] = (uint8_t)(len >> 8);
            copy[3] = (uint8_t)len;
        }
        st = smppk_decode(copy, len, &q);
        if (st == 0) {
            uint32_t i;
            for (i = 0; i < SS_COUNT; i++)
                CHECK(q.s[i].n == 0 || ((const uint8_t*)q.s[i].p >= copy && (const uint8_t*)q.s[i].p + q.s[i].n < copy + len && q.s[i].p[q.s[i].n] == 0), "[pdu-mut] string %u outside the buffer or not NUL-terminated", i);
            for (i = 0; i < q.ntlv; i++)
                CHECK(q.tlv[i].p >= copy && q.tlv[i].p + q.tlv[i].len <= copy + len, "[pdu-mut] tlv %u outside the buffer", i);
            CHECK(q.sm_len == 0 || (q.sm >= copy && q.sm + q.sm_len <= copy + len), "[pdu-mut] short_message outside the buffer");
            CHECK(q.ndests <= SMPPK_MAX_DESTS && q.nunsuc <= 255 && q.ntlv <= SMPPK_MAX_TLVS, "[pdu-mut] counts");
        } else
            CHECK(q.tlv == NULL && q.dests == NULL && q.unsuc == NULL, "[pdu-mut] failed decode leaves no allocation");
        smppk_pdu_free(&q);
        free(copy);
        dyn_sb_free(&a);
    }
    free(g);
}

int main(void)
{
    fk_init("test_smppk_core");
    ref_init();
    spec_vectors();
    pdu_vectors();
    time_addr_tests();
    gsm_table_tests();
    pack_tests();
    text_tests();
    split_tests();
    udh_tests();
    dlr_tests();
    win_tests();
    reasm_tests();
    frame_tests();
    pdu_property_tests();
    return fk_done("test_smppk_core");
}
