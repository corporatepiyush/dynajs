#include "imap-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_IMAP)

static void wipe(void* p, size_t n)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (p && n--)
        *v++ = 0;
}

static void sb_wipe_free(dyn_sb_t* b)
{
    wipe(b->p, b->n);
    dyn_sb_free(b);
}

void imap_eng_init(imap_eng_t* e, const imapk_cfg_t* cfg)
{
    imap_eng_t keep = *e;
    memset(e, 0, sizeof *e);
    e->user = keep.user;
    e->pass = keep.pass;
    e->token = keep.token;
    e->authzid = keep.authzid;
    e->host = keep.host;
    e->port = keep.port;
    e->scram_max = keep.scram_max;
    e->cfg = *cfg;
    imapk_parser_init(&e->p, &e->cfg);
    mailk_scram_init(&e->scram, MAILK_SCRAM_SHA256);
    dyn_sb_init(&e->ir);
}

void imap_eng_free(imap_eng_t* e)
{
    imapk_parser_free(&e->p);
    mailk_scram_free(&e->scram);
    sb_wipe_free(&e->ir);
}

void imap_frames_free(imap_frame_t* f)
{
    while (f) {
        imap_frame_t* n = f->next;
        free(f->van);
        if (f->reply) {
            wipe(f->reply, f->replyn);
            free(f->reply);
        }
        wipe(f + 1, (size_t)f->r.nnodes * sizeof(imapk_node_t) + f->r.len);
        free(f);
        f = n;
    }
}

static imap_frame_t* frame_copy(const imapk_resp_t* r)
{
    size_t nb = (size_t)r->nnodes * sizeof(imapk_node_t);
    imap_frame_t* f = (imap_frame_t*)malloc(sizeof *f + nb + r->len + 1);
    imapk_node_t* nodes;
    uint8_t* b;
    if (!f)
        return NULL;
    memset(f, 0, sizeof *f);
    f->r = *r;
    nodes = (imapk_node_t*)(void*)(f + 1);
    if (nb)
        memcpy(nodes, r->nodes, nb);
    b = (uint8_t*)nodes + nb;
    memcpy(b, r->base, r->len);
    b[r->len] = 0;
    f->r.nodes = nodes;
    f->r.base = b;
    return f;
}

static int put_reply(imap_frame_t* f, const char* s, size_t n)
{
    if (f->reply) {
        wipe(f->reply, f->replyn);
        free(f->reply);
        f->reply = NULL;
        f->replyn = 0;
    }
    f->reply = (uint8_t*)malloc(n + 2);
    if (!f->reply)
        return MAILK_ENOMEM;
    if (n)
        memcpy(f->reply, s, n);
    memcpy(f->reply + n, "\r\n", 2);
    f->replyn = n + 2;
    return MAILK_OK;
}

static int reply_b64(imap_frame_t* f, const uint8_t* p, size_t n)
{
    dyn_sb_t t;
    int rc;
    dyn_sb_init(&t);
    rc = mailk_b64_encode(&t, p, n);
    if (rc == MAILK_OK)
        rc = t.oom ? MAILK_ENOMEM : put_reply(f, t.p ? t.p : "", t.n);
    sb_wipe_free(&t);
    return rc;
}

static int is_scram(int m)
{
    return m == (int)MAILK_MECH_SCRAM_SHA1 || m == (int)MAILK_MECH_SCRAM_SHA256 || m == (int)MAILK_MECH_SCRAM_SHA512;
}

static void sasl_step(imap_eng_t* e, imap_frame_t* f)
{
    dyn_sb_t ch, t;
    int rc = MAILK_OK;
    const char* txt = (const char*)f->r.base + f->r.text;
    size_t tn = f->r.textn;
    dyn_sb_init(&ch);
    dyn_sb_init(&t);
    f->sasl = 1;
    if (e->ir_pending) {
        e->ir_pending = 0;
        rc = e->ir.n ? reply_b64(f, (const uint8_t*)e->ir.p, e->ir.n) : put_reply(f, "", 0);
        goto out;
    }
    if (tn && mailk_b64_decode(txt, tn, &ch) != MAILK_OK) {
        rc = MAILK_EBAD;
        goto out;
    }
    if (e->mech == (int)MAILK_MECH_XOAUTH2)
        rc = e->sub++ ? MAILK_EBAD : put_reply(f, "", 0);
    else if (e->mech == (int)MAILK_MECH_OAUTHBEARER)
        rc = e->sub++ ? MAILK_EBAD : put_reply(f, "AQ==", 4);
    else if (!is_scram(e->mech))
        rc = MAILK_EBAD;
    else if (e->sub == 0) {
        rc = mailk_scram_client_final(&e->scram, (const uint8_t*)ch.p, ch.n, &t);
        if (rc == MAILK_OK)
            rc = reply_b64(f, (const uint8_t*)t.p, t.n);
        e->sub = 1;
    } else if (e->sub == 1) {
        rc = mailk_scram_client_verify(&e->scram, (const uint8_t*)ch.p, ch.n);
        if (rc == MAILK_OK)
            rc = put_reply(f, "", 0);
        e->sub = rc == MAILK_OK ? 2 : 3;
    } else
        rc = MAILK_EBAD;
out:
    if (rc != MAILK_OK) {
        f->sasl = rc == MAILK_EAUTH ? -2 : -1;
        if (put_reply(f, "*", 1) != MAILK_OK)
            f->sasl = -4;
    }
    sb_wipe_free(&ch);
    sb_wipe_free(&t);
}

static int auth_start(imap_eng_t* e, imapk_cmd_t* b, unsigned mech, int ir)
{
    dyn_sb_t t, enc;
    const char* name;
    int rc;
    dyn_sb_init(&t);
    dyn_sb_init(&enc);
    e->mech = (int)mech;
    e->sub = 0;
    e->ir_pending = 0;
    sb_wipe_free(&e->ir);
    dyn_sb_init(&e->ir);
    if (!e->user)
        return MAILK_EBAD;
    switch (mech) {
    case MAILK_MECH_PLAIN:
        name = "PLAIN";
        rc = e->pass ? mailk_plain_build(&t, e->authzid, e->user, e->pass) : MAILK_EBAD;
        break;
    case MAILK_MECH_XOAUTH2:
        name = "XOAUTH2";
        rc = e->token ? mailk_xoauth2_build(&t, e->user, e->token) : MAILK_EBAD;
        break;
    case MAILK_MECH_OAUTHBEARER:
        name = "OAUTHBEARER";
        rc = e->token ? mailk_oauthbearer_build(&t, e->authzid ? e->authzid : e->user, e->host, e->port, e->token) : MAILK_EBAD;
        break;
    default:
        name = mech == MAILK_MECH_SCRAM_SHA1 ? "SCRAM-SHA-1" : mech == MAILK_MECH_SCRAM_SHA512 ? "SCRAM-SHA-512" : "SCRAM-SHA-256";
        mailk_scram_free(&e->scram);
        mailk_scram_init(&e->scram, mech == MAILK_MECH_SCRAM_SHA1 ? MAILK_SCRAM_SHA1 : mech == MAILK_MECH_SCRAM_SHA512 ? MAILK_SCRAM_SHA512 : MAILK_SCRAM_SHA256);
        if (e->scram_max)
            e->scram.max_iters = e->scram_max;
        rc = e->pass ? mailk_scram_client_first(&e->scram, e->user, e->authzid, e->pass, NULL, &t) : MAILK_EBAD;
        break;
    }
    if (rc == MAILK_OK && t.oom)
        rc = MAILK_ENOMEM;
    if (rc == MAILK_OK)
        rc = imapk_cmd_atom(b, name, strlen(name)) == IMAPK_OK ? MAILK_OK : MAILK_ENOMEM;
    if (rc == MAILK_OK && ir) {
        imapk_cmd_sp(b);
        if (!t.n)
            imapk_cmd_raw(b, "=", 1);
        else if ((rc = mailk_b64_encode(&enc, (const uint8_t*)t.p, t.n)) == MAILK_OK && !enc.oom)
            imapk_cmd_raw(b, enc.p, enc.n);
        else if (rc == MAILK_OK)
            rc = MAILK_ENOMEM;
    } else if (rc == MAILK_OK) {
        e->ir_pending = 1;
        dyn_sb_put(&e->ir, t.p ? t.p : "", t.n);
        if (e->ir.oom)
            rc = MAILK_ENOMEM;
    }
    sb_wipe_free(&t);
    sb_wipe_free(&enc);
    return rc;
}

void imap_eng_build(imap_eng_t* e, imap_cmd_t* c, unsigned flags)
{
    imapk_cmd_t b;
    imapk_cfg_t cfg = e->cfg;
    size_t i;
    cfg.flags = flags;
    imapk_cmd_init(&b, &cfg);
    imapk_cmd_begin(&b, c->tag, c->verb);
    for (i = 0; i < c->nargs && !b.err; i++) {
        imap_arg_t* a = &c->args[i];
        switch (a->k) {
        case IA_SP:
            imapk_cmd_sp(&b);
            break;
        case IA_OPEN:
            imapk_cmd_open(&b);
            break;
        case IA_CLOSE:
            imapk_cmd_close(&b);
            break;
        case IA_ATOM:
            imapk_cmd_atom(&b, a->s, a->n);
            break;
        case IA_RAW:
            imapk_cmd_raw(&b, a->s, a->n);
            break;
        case IA_ASTR:
            imapk_cmd_astring(&b, a->s, a->n);
            break;
        case IA_STR:
            imapk_cmd_string(&b, a->s, a->n);
            break;
        case IA_MBOX:
            imapk_cmd_mailbox(&b, a->s, a->n);
            break;
        case IA_FLAG:
            imapk_cmd_flag(&b, a->s, a->n);
            break;
        case IA_NUM:
            imapk_cmd_num(&b, a->v);
            break;
        case IA_DATE:
            imapk_cmd_date(&b, (int)(a->v / 10000u), (int)(a->v / 100u % 100u), (int)(a->v % 100u));
            break;
        case IA_DTIME:
            imapk_cmd_datetime(&b, a->t, 0);
            break;
        case IA_LIT:
            imapk_cmd_literal(&b, a->s, a->n, a->bin);
            break;
        case IA_SEQ:
            if (a->u)
                imapk_cmd_seqset(&b, a->u, a->n);
            else
                imapk_cmd_raw(&b, a->s, a->n);
            break;
        case IA_AUTH:
            if (auth_start(e, &b, (unsigned)a->v, a->bin) != MAILK_OK && !b.err)
                b.err = IMAPK_EBAD;
            break;
        case IA_LOGIN:
            if (!e->user || !e->pass)
                b.err = IMAPK_EBAD;
            else {
                imapk_cmd_astring(&b, e->user, strlen(e->user));
                imapk_cmd_sp(&b);
                imapk_cmd_astring(&b, e->pass, strlen(e->pass));
            }
            break;
        default:
            b.err = IMAPK_EBAD;
            break;
        }
    }
    imapk_cmd_end(&b);
    if (b.err) {
        c->berr = b.err;
        wipe(b.b.p, b.b.n);
        imapk_cmd_free(&b);
        return;
    }
    c->wire = (uint8_t*)b.b.p;
    c->wn = b.b.n;
    c->sync = b.sync;
    c->nsync = b.nsync;
    c->built = 1;
    if (c->kind == K_STARTTLS)
        memcpy(e->stop, c->tag, sizeof e->stop);
    if (c->kind == K_AUTH) {
        memcpy(e->atag, c->tag, sizeof e->atag);
        e->inauth = 1;
    }
}

static int tag_is(const imap_frame_t* f, const char* tag)
{
    size_t n = strlen(tag);
    return n && f->r.tagn == n && !memcmp(f->r.base + f->r.tag, tag, n);
}

void imap_eng_feed(imap_eng_t* e, imap_job_t* j)
{
    size_t off = 0;
    e->p.cfg.flags = j->flags & (IMAPK_F_UTF8 | IMAPK_F_LITNUL);
    while (off < j->n) {
        size_t used = 0;
        int rc = imapk_feed(&e->p, j->in + off, j->n - off, &used);
        imap_frame_t* f;
        off += used;
        if (rc == IMAPK_NEED) {
            if (!used)
                break;
            continue;
        }
        if (rc != IMAPK_OK) {
            j->rc = rc;
            return;
        }
        f = frame_copy(&e->p.resp);
        if (!f) {
            j->rc = IMAPK_ENOMEM;
            return;
        }
        if (j->ft)
            j->ft->next = f;
        else
            j->fh = f;
        j->ft = f;
        if (f->r.kind == IMAPK_R_UNTAGGED && f->r.data == IMAPK_D_VANISHED && f->r.nitems) {
            uint32_t v = f->r.nitems == 2 ? f->r.nodes[f->r.first].end : f->r.first;
            f->vrc = imap_set_expand((const char*)f->r.base + f->r.nodes[v].off, f->r.nodes[v].len, &f->van, &f->nvan, e->cfg.items_max);
        }
        if (f->r.kind == IMAPK_R_CONT && e->inauth)
            sasl_step(e, f);
        else if (f->r.kind == IMAPK_R_TAGGED) {
            if (e->inauth && tag_is(f, e->atag)) {
                e->inauth = 0;
                e->ir_pending = 0;
                if (f->r.status == IMAPK_S_OK && is_scram(e->mech) && e->sub != 2)
                    f->sasl = -3;
            }
            if (e->stop[0] && tag_is(f, e->stop)) {
                e->stop[0] = 0;
                j->stopped = 1;
                j->rest = j->n - off;
                return;
            }
        }
    }
}
#endif
