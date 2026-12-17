#include "smpp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SMPP)

void smpp_eng_init(smpp_eng_t* e, const smpp_cfg_t* cfg)
{
    e->cfg = *cfg;
    smppk_frame_init(&e->frame, cfg->pdu_max);
    e->reasm = smppk_reasm_new(cfg->reasm_msgs, cfg->reasm_bytes, cfg->reasm_ms);
}

void smpp_eng_free(smpp_eng_t* e)
{
    smppk_frame_free(&e->frame);
    smppk_reasm_free(e->reasm);
    e->reasm = NULL;
}

void smpp_frame_free(smpp_frame_t* f)
{
    if (!f)
        return;
    smppk_pdu_free(&f->pdu);
    free(f->raw);
    free(f->reply);
    dyn_sb_free(&f->text);
    dyn_sb_free(&f->data);
    free(f);
}

void smpp_frames_free(smpp_frame_t* f)
{
    while (f) {
        smpp_frame_t* n = f->next;
        smpp_frame_free(f);
        f = n;
    }
}

static smpp_frame_t* frame_new(smpp_job_t* j, int kind)
{
    smpp_frame_t* f = (smpp_frame_t*)calloc(1, sizeof *f);
    if (!f)
        return NULL;
    f->kind = kind;
    dyn_sb_init(&f->text);
    dyn_sb_init(&f->data);
    if (j->ft)
        j->ft->next = f;
    else
        j->fh = f;
    j->ft = f;
    return f;
}

static int make_reply(smpp_frame_t* f, uint32_t id, uint32_t status, uint32_t seq)
{
    dyn_sb_t o;
    smppk_pdu_t p;
    dyn_sb_init(&o);
    smppk_pdu_init(&p);
    p.id = id;
    p.status = status;
    p.seq = seq;
    if (smppk_encode(&o, &p) != SMPPK_OK) {
        dyn_sb_free(&o);
        return SMPPK_ENOMEM;
    }
    free(f->reply);
    f->reply = (uint8_t*)o.p;
    f->replyn = o.n;
    return SMPPK_OK;
}

static int enc_of_dc(const smpp_cfg_t* cfg, unsigned dc)
{
    if (dc == 0)
        return cfg->smsc_alphabet == 0 ? EN_GSM7 : cfg->smsc_alphabet == 1 ? EN_LATIN1 : EN_ASCII;
    if (dc == 1)
        return EN_ASCII;
    if (dc == 3)
        return EN_LATIN1;
    if (dc == 8)
        return EN_UCS2;
    if (dc >= 0xF0)
        return (dc & 4) ? EN_BINARY : EN_GSM7;
    if (dc >= 0xE0)
        return EN_UCS2;
    if (dc >= 0xC0)
        return EN_GSM7;
    return EN_BINARY;
}

static int units_to_text(int enc, const uint8_t* u, size_t n, dyn_sb_t* out)
{
    if (enc == EN_GSM7)
        return smppk_gsm_to_utf8(u, n, out);
    if (enc == EN_UCS2)
        return smppk_ucs2_to_utf8(u, n, out);
    return smppk_latin1_to_utf8(u, n, enc == EN_ASCII, out);
}

static int redecode(smpp_frame_t* f, uint8_t* raw, size_t n)
{
    smppk_pdu_free(&f->pdu);
    free(f->raw);
    f->raw = raw;
    f->rawn = n;
    return smppk_decode(raw, n, &f->pdu) == 0 ? SMPPK_OK : SMPPK_EBAD;
}

static int finish_delivery(smpp_eng_t* e, smpp_frame_t* f, dyn_sb_t* units, int enc, int text_ok)
{
    f->encoding = enc;
    if (enc != EN_BINARY && text_ok) {
        if (units_to_text(enc, (const uint8_t*)units->p, units->n, &f->text) != SMPPK_OK)
            return SMPPK_ENOMEM;
        f->has_text = 1;
    } else {
        f->data = *units;
        dyn_sb_init(units);
    }
    if ((f->pdu.v[SV_ESM] & 0x3C) == 0x04 && !f->partial) {
        f->is_receipt = 1;
        if (f->has_text)
            f->have_dlr = smppk_dlr_parse(f->text.p ? f->text.p : "", f->text.n, &f->dlr);
    }
    (void)e;
    return SMPPK_OK;
}

static int deliver_pdu(smpp_eng_t* e, smpp_job_t* j, smpp_frame_t* f)
{
    const smppk_pdu_t* p = &f->pdu;
    const uint8_t *ud, *body, *pv;
    size_t udn, bn, ul = 0;
    uint16_t pl = 0;
    smppk_concat_t cc;
    int enc, text_ok = 1, rc;
    dyn_sb_t units;
    unsigned dc = p->v[SV_DC];
    f->kind = FK_DELIVER;
    f->seq = p->seq;
    if (!e->cfg.rx) {
        f->kind = FK_REPLY;
        return make_reply(f, SMPPK_DELIVER_SM | SMPPK_RESP, SMPPK_RINVBNDSTS, p->seq);
    }
    pv = smppk_tlv_get(p, SMPPK_TLV_MESSAGE_PAYLOAD, &pl);
    ud = pv ? pv : p->sm;
    udn = pv ? pl : p->sm_len;
    memset(&cc, 0, sizeof cc);
    body = ud;
    bn = udn;
    enc = enc_of_dc(&e->cfg, dc);
    if (p->v[SV_ESM] & 0x40) {
        if (smppk_udh_parse(ud, udn, &ul, &cc) != SMPPK_OK) {
            text_ok = 0;
            memset(&cc, 0, sizeof cc);
            ul = 0;
        } else {
            body = ud + ul;
            bn = udn - ul;
        }
    }
    if (!cc.found) {
        uint16_t l1 = 0, l2 = 0, l3 = 0;
        const uint8_t* r = smppk_tlv_get(p, SMPPK_TLV_SAR_MSG_REF_NUM, &l1);
        const uint8_t* t = smppk_tlv_get(p, SMPPK_TLV_SAR_TOTAL_SEGMENTS, &l2);
        const uint8_t* q = smppk_tlv_get(p, SMPPK_TLV_SAR_SEGMENT_SEQNUM, &l3);
        if (r && t && q && l1 == 2 && l2 == 1 && l3 == 1 && t[0] >= 1 && q[0] >= 1 && q[0] <= t[0]) {
            cc.found = 1;
            cc.ref = (uint16_t)((unsigned)r[0] << 8 | r[1]);
            cc.total = t[0];
            cc.seq = q[0];
        }
    }
    dyn_sb_init(&units);
    if (enc == EN_GSM7 && text_ok) {
        if (e->cfg.gsm7_packed)
            rc = smppk_gsm_unpack(body, bn, ul ? smppk_gsm_fill(ul) : 0, &units);
        else {
            dyn_sb_put(&units, (const char*)body, bn);
            rc = units.oom ? SMPPK_ENOMEM : SMPPK_OK;
        }
    } else {
        dyn_sb_put(&units, (const char*)body, bn);
        rc = units.oom ? SMPPK_ENOMEM : SMPPK_OK;
    }
    if (rc != SMPPK_OK) {
        dyn_sb_free(&units);
        return SMPPK_ENOMEM;
    }
    f->parts = 1;
    f->total = 1;
    if (cc.found && cc.total > 1) {
        smppk_asm_t as;
        dyn_sb_t key;
        dyn_sb_init(&key);
        dyn_sb_putc(&key, (char)p->v[SV_SRCTON]);
        dyn_sb_putc(&key, (char)p->v[SV_SRCNPI]);
        dyn_sb_put(&key, p->s[SS_SRC].p, p->s[SS_SRC].n);
        dyn_sb_putc(&key, 0);
        dyn_sb_put(&key, p->s[SS_DST].p, p->s[SS_DST].n);
        dyn_sb_putc(&key, (char)enc);
        if (key.oom) {
            dyn_sb_free(&key);
            dyn_sb_free(&units);
            return SMPPK_ENOMEM;
        }
        rc = smppk_reasm_add(e->reasm, j->now, (const uint8_t*)key.p, key.n, cc.ref, cc.total, cc.seq, (const uint8_t*)units.p, units.n, f->raw, f->rawn, &as);
        dyn_sb_free(&key);
        dyn_sb_free(&units);
        if (rc == SMPPK_ENOMEM)
            return SMPPK_ENOMEM;
        if (rc < 0) {
            f->kind = FK_REPLY;
            return make_reply(f, SMPPK_DELIVER_SM | SMPPK_RESP, SMPPK_RSYSERR, p->seq);
        }
        if (rc == 0) {
            f->kind = FK_REPLY;
            return make_reply(f, SMPPK_DELIVER_SM | SMPPK_RESP, SMPPK_ROK, p->seq);
        }
        {
            uint8_t* meta = (uint8_t*)as.meta.p;
            size_t mn = as.meta.n;
            as.meta.p = NULL;
            as.meta.n = 0;
            f->parts = as.have;
            f->total = as.total;
            dyn_sb_free(&as.meta);
            if (!meta || redecode(f, meta, mn) != SMPPK_OK) {
                free(meta);
                f->raw = NULL;
                f->rawn = 0;
                memset(&f->pdu, 0, sizeof f->pdu);
                dyn_sb_free(&as.data);
                return SMPPK_ENOMEM;
            }
            units = as.data;
        }
        if (cc.total != f->parts)
            f->partial = 1;
    }
    rc = finish_delivery(e, f, &units, enc, text_ok);
    dyn_sb_free(&units);
    return rc;
}

static void expire_sweep(smpp_eng_t* e, smpp_job_t* j)
{
    smppk_asm_t as;
    while (!j->rc && smppk_reasm_expire(e->reasm, j->now, &as) == 1) {
        smpp_frame_t* f = frame_new(j, 0);
        uint8_t* meta = (uint8_t*)as.meta.p;
        size_t mn = as.meta.n;
        dyn_sb_t units = as.data;
        int enc, rc;
        as.meta.p = NULL;
        dyn_sb_free(&as.meta);
        if (!f || !meta || redecode(f, meta, mn) != SMPPK_OK) {
            if (!f || !f->raw)
                free(meta);
            dyn_sb_free(&units);
            j->rc = SMPPK_ENOMEM;
            return;
        }
        f->seq = 0;
        f->parts = as.have;
        f->total = as.total;
        f->partial = as.have < as.total;
        enc = enc_of_dc(&e->cfg, f->pdu.v[SV_DC]);
        rc = finish_delivery(e, f, &units, enc, 1);
        dyn_sb_free(&units);
        if (rc != SMPPK_OK)
            j->rc = rc;
        else
            f->kind = FK_DELIVER;
    }
}

static void handle_pdu(smpp_eng_t* e, smpp_job_t* j)
{
    smpp_frame_t* f = frame_new(j, FK_RESP);
    uint32_t st;
    if (!f) {
        j->rc = SMPPK_ENOMEM;
        return;
    }
    f->raw = (uint8_t*)malloc(e->frame.buf.n ? e->frame.buf.n : 1);
    if (!f->raw) {
        j->rc = SMPPK_ENOMEM;
        return;
    }
    memcpy(f->raw, e->frame.buf.p, e->frame.buf.n);
    f->rawn = e->frame.buf.n;
    st = smppk_decode(f->raw, f->rawn, &f->pdu);
    f->seq = f->pdu.seq;
    if (st) {
        if (f->pdu.id & SMPPK_RESP) {
            f->kind = FK_BADRESP;
            f->ack_status = st;
        } else {
            f->kind = FK_REPLY;
            if (make_reply(f, SMPPK_GENERIC_NACK, st, f->pdu.seq))
                j->rc = SMPPK_ENOMEM;
        }
        return;
    }
    if (f->pdu.id & SMPPK_RESP)
        return;
    switch (f->pdu.id) {
    case SMPPK_DELIVER_SM:
        if (deliver_pdu(e, j, f) != SMPPK_OK) {
            f->kind = 0;
            j->rc = SMPPK_ENOMEM;
        }
        break;
    case SMPPK_ENQUIRE_LINK:
        f->kind = FK_REPLY;
        if (make_reply(f, SMPPK_ENQUIRE_LINK | SMPPK_RESP, SMPPK_ROK, f->pdu.seq))
            j->rc = SMPPK_ENOMEM;
        break;
    case SMPPK_UNBIND:
        f->kind = FK_UNBIND;
        if (make_reply(f, SMPPK_UNBIND | SMPPK_RESP, SMPPK_ROK, f->pdu.seq))
            j->rc = SMPPK_ENOMEM;
        break;
    case SMPPK_ALERT_NOTIFICATION:
        f->kind = FK_ALERT;
        break;
    default:
        f->kind = FK_REPLY;
        if (make_reply(f, SMPPK_GENERIC_NACK, SMPPK_RINVCMDID, f->pdu.seq))
            j->rc = SMPPK_ENOMEM;
        break;
    }
}

static void fail_cmd(smpp_cmd_t* c, const char* msg)
{
    c->enc_err = F_ENCODING;
    snprintf(c->enc_msg, sizeof c->enc_msg, "%s", msg);
}

static int enc_local(smpp_cmd_t* c, int rc)
{
    c->enc_err = rc == SMPPK_ENOMEM ? F_LOCAL : F_ENCODING;
    snprintf(c->enc_msg, sizeof c->enc_msg, "%s", rc == SMPPK_ENOMEM ? "out of memory" : "a field does not fit the SMPP limits");
    return rc;
}

static int new_parts(smpp_cmd_t* c, uint32_t n)
{
    uint32_t i;
    c->parts = (smpp_part_t*)calloc(n ? n : 1, sizeof *c->parts);
    if (!c->parts)
        return SMPPK_ENOMEM;
    c->nparts = n;
    for (i = 0; i < n; i++) {
        c->parts[i].cmd = c;
        c->parts[i].congestion = -1;
    }
    return SMPPK_OK;
}

static void build_single(smpp_cmd_t* c)
{
    dyn_sb_t o;
    int rc;
    dyn_sb_init(&o);
    c->tmpl.seq = 0;
    rc = smppk_encode(&o, &c->tmpl);
    if (rc == SMPPK_OK && new_parts(c, 1) != SMPPK_OK)
        rc = SMPPK_ENOMEM;
    if (rc != SMPPK_OK) {
        dyn_sb_free(&o);
        enc_local(c, rc);
        return;
    }
    c->parts[0].wire = (uint8_t*)o.p;
    c->parts[0].wn = o.n;
}

static int text_units(smpp_cmd_t* c, int enc_default_gsm_only, dyn_sb_t* units, int* enc, int* dc)
{
    int want = c->enc_req, rc;
    if (want == EN_AUTO) {
        int k = smppk_text_kind(c->text, c->text_n);
        if (k < 0) {
            fail_cmd(c, "text is not well-formed Unicode");
            return SMPPK_EBAD;
        }
        want = enc_default_gsm_only ? EN_GSM7 : k == SMPPK_ENC_GSM7 ? EN_GSM7 : EN_UCS2;
    }
    *enc = want;
    if (want == EN_GSM7)
        rc = smppk_gsm_septets(c->text, c->text_n, units);
    else if (want == EN_UCS2)
        rc = smppk_ucs2_encode(c->text, c->text_n, units);
    else
        rc = smppk_latin1_encode(c->text, c->text_n, want == EN_ASCII, units);
    if (rc == SMPPK_EBAD) {
        fail_cmd(c, want == EN_GSM7 ? "text has characters outside GSM 03.38 (use encoding ucs2)" : "text has characters outside the requested encoding");
        return rc;
    }
    if (rc != SMPPK_OK) {
        enc_local(c, rc);
        return rc;
    }
    *dc = c->dc_override >= 0 ? c->dc_override : want == EN_GSM7 ? 0 : want == EN_ASCII ? 1 : want == EN_LATIN1 ? 3 : 8;
    return SMPPK_OK;
}

static void build_replace(smpp_eng_t* e, smpp_cmd_t* c)
{
    dyn_sb_t units, body;
    int enc = 0, dc = 0;
    dyn_sb_init(&units);
    dyn_sb_init(&body);
    c->enc_req = EN_GSM7;
    if (c->is_text && text_units(c, 1, &units, &enc, &dc) == SMPPK_OK) {
        if (units.n > 160)
            fail_cmd(c, "replace_sm carries one segment of at most 160 GSM septets");
        else if (e->cfg.gsm7_packed)
            smppk_gsm_pack((const uint8_t*)units.p, units.n, 0, &body);
        else
            dyn_sb_put(&body, units.p, units.n);
        if (!c->enc_err && body.oom)
            enc_local(c, SMPPK_ENOMEM);
        if (!c->enc_err) {
            c->tmpl.sm = (const uint8_t*)body.p;
            c->tmpl.sm_len = (uint32_t)body.n;
            c->enc_used = enc;
            build_single(c);
        }
    } else if (!c->is_text)
        fail_cmd(c, "replace_sm needs text");
    dyn_sb_free(&units);
    dyn_sb_free(&body);
    c->tmpl.sm = NULL;
    c->tmpl.sm_len = 0;
}

static void build_message(smpp_eng_t* e, smpp_cmd_t* c)
{
    dyn_sb_t units;
    int enc = EN_BINARY, dc, ukind, concat;
    size_t single_cap, part_cap, np = 1, i;
    uint32_t off[256], len[256];
    smppk_tlv_t tl[SMPP_TLV_USER_MAX + 4];
    uint8_t sar_ref[2], sar_tot, sar_seq;
    dyn_sb_init(&units);
    if (!c->is_text) {
        dyn_sb_put(&units, (const char*)c->data, c->data_n);
        dc = c->dc_override >= 0 ? c->dc_override : 4;
        if (units.oom) {
            enc_local(c, SMPPK_ENOMEM);
            goto out;
        }
    } else if (text_units(c, 0, &units, &enc, &dc) != SMPPK_OK)
        goto out;
    c->enc_used = enc;
    ukind = enc == EN_GSM7 ? SMPPK_U_GSM7 : enc == EN_UCS2 ? SMPPK_U_UCS2 : SMPPK_U_BYTES;
    single_cap = enc == EN_GSM7 ? 160 : 140;
    part_cap = enc == EN_GSM7 ? 153 : 134;
    concat = c->concat == CC_AUTO ? CC_UDH : c->concat;
    if (concat == CC_PAYLOAD) {
        if (units.n > 65535) {
            fail_cmd(c, "message_payload carries at most 65535 octets");
            goto out;
        }
        off[0] = 0;
        len[0] = (uint32_t)units.n;
        np = 1;
    } else if (c->udhi && !c->is_text) {
        if (units.n > 140) {
            fail_cmd(c, "binary data with its own UDH cannot be split; use concat payload");
            goto out;
        }
        off[0] = 0;
        len[0] = (uint32_t)units.n;
        np = 1;
    } else if (smppk_split((const uint8_t*)units.p, units.n, ukind, single_cap, part_cap, off, len, e->cfg.max_segments < 255 ? e->cfg.max_segments : 255, &np) != SMPPK_OK) {
        fail_cmd(c, "the message needs more segments than limits.segments allows");
        goto out;
    }
    if (c->kind == K_MULTI && np > 1) {
        fail_cmd(c, "submit_multi carries one segment only");
        goto out;
    }
    if (new_parts(c, (uint32_t)np) != SMPPK_OK) {
        enc_local(c, SMPPK_ENOMEM);
        goto out;
    }
    for (i = 0; i < np; i++) {
        dyn_sb_t body, wire;
        smppk_pdu_t p = c->tmpl;
        const uint8_t* sl = (const uint8_t*)units.p + off[i];
        size_t sn = len[i], nt = 0, k;
        int rc = SMPPK_OK;
        unsigned esm = (unsigned)c->mode_bits;
        dyn_sb_init(&body);
        dyn_sb_init(&wire);
        if (c->udhi)
            esm |= 0x40;
        if (np > 1 && concat == CC_UDH) {
            uint8_t u[7];
            size_t ul = smppk_udh_concat(u, c->ref, (unsigned)np, (unsigned)i + 1, 0);
            esm |= 0x40;
            dyn_sb_put(&body, (const char*)u, ul);
            if (enc == EN_GSM7 && e->cfg.gsm7_packed)
                rc = smppk_gsm_pack(sl, sn, smppk_gsm_fill(ul), &body);
            else
                dyn_sb_put(&body, (const char*)sl, sn);
        } else {
            if (enc == EN_GSM7 && e->cfg.gsm7_packed)
                rc = smppk_gsm_pack(sl, sn, 0, &body);
            else
                dyn_sb_put(&body, (const char*)sl, sn);
        }
        for (k = 0; k < c->nutlv; k++)
            tl[nt++] = c->utlv[k];
        if (np > 1 && concat == CC_SAR) {
            sar_ref[0] = (uint8_t)(c->ref >> 8);
            sar_ref[1] = (uint8_t)c->ref;
            sar_tot = (uint8_t)np;
            sar_seq = (uint8_t)(i + 1);
            tl[nt].tag = SMPPK_TLV_SAR_MSG_REF_NUM;
            tl[nt].len = 2;
            tl[nt++].p = sar_ref;
            tl[nt].tag = SMPPK_TLV_SAR_TOTAL_SEGMENTS;
            tl[nt].len = 1;
            tl[nt++].p = &sar_tot;
            tl[nt].tag = SMPPK_TLV_SAR_SEGMENT_SEQNUM;
            tl[nt].len = 1;
            tl[nt++].p = &sar_seq;
        }
        if (rc != SMPPK_OK || body.oom) {
            dyn_sb_free(&body);
            enc_local(c, SMPPK_ENOMEM);
            goto out;
        }
        if (concat == CC_PAYLOAD) {
            tl[nt].tag = SMPPK_TLV_MESSAGE_PAYLOAD;
            tl[nt].len = (uint16_t)body.n;
            tl[nt++].p = (const uint8_t*)body.p;
            p.sm = NULL;
            p.sm_len = 0;
        } else {
            p.sm = (const uint8_t*)body.p;
            p.sm_len = (uint32_t)body.n;
        }
        p.seq = 0;
        p.v[SV_ESM] = (uint8_t)esm;
        p.v[SV_DC] = (uint8_t)dc;
        p.tlv = tl;
        p.ntlv = (uint32_t)nt;
        rc = smppk_encode(&wire, &p);
        dyn_sb_free(&body);
        if (rc != SMPPK_OK) {
            dyn_sb_free(&wire);
            if (rc == SMPPK_EARG)
                fail_cmd(c, "a part does not fit the SMPP limits");
            else
                enc_local(c, rc);
            goto out;
        }
        c->parts[i].wire = (uint8_t*)wire.p;
        c->parts[i].wn = wire.n;
    }
out:
    if (c->enc_err) {
        for (i = 0; i < c->nparts; i++)
            free(c->parts[i].wire);
        free(c->parts);
        c->parts = NULL;
        c->nparts = 0;
    }
    dyn_sb_free(&units);
}

static void build(smpp_eng_t* e, smpp_cmd_t* c)
{
    if (c->kind == K_SUBMIT || c->kind == K_MULTI)
        build_message(e, c);
    else if (c->kind == K_REPLACE)
        build_replace(e, c);
    else
        build_single(c);
}

void smpp_eng_work(smpp_eng_t* e, smpp_job_t* j)
{
    size_t at = 0, i;
    while (at < j->n && !j->rc) {
        size_t used = 0;
        int rc = smppk_frame_feed(&e->frame, j->in + at, j->n - at, &used);
        at += used;
        if (rc == SMPPK_OK) {
            handle_pdu(e, j);
            smppk_frame_reset(&e->frame);
        } else if (rc != SMPPK_NEED)
            j->rc = rc;
    }
    if (j->sweep && !j->rc)
        expire_sweep(e, j);
    for (i = 0; i < j->ncmd; i++)
        build(e, j->cmds[i]);
}
#endif
