#include "smpp-internal.h"

#if defined(CONFIG_NATIVE_MODULES) && defined(CONFIG_NATIVE_MODULE_SMPP)

#define DEAD(s) ((s)->st == ST_DEAD)
#define SMPP_INQ_TRIM (256u << 10)
#define SMPP_OUT_MAX (4u * 1024u * 1024u)

static uint32_t be32(const uint8_t* p)
{
    return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

smpp_cmd_t* smpp_cmd_new(int kind)
{
    smpp_cmd_t* c = (smpp_cmd_t*)calloc(1, sizeof *c);
    if (!c)
        return NULL;
    c->kind = kind;
    c->resolve = c->reject = JS_UNDEFINED;
    c->dc_override = -1;
    c->enc_req = EN_AUTO;
    smppk_pdu_init(&c->tmpl);
    return c;
}

void* smpp_cmd_alloc(smpp_cmd_t* c, size_t n)
{
    void* p;
    if (c->nown == c->capown) {
        size_t nc = c->capown ? c->capown * 2 : 8;
        void** np = (void**)realloc(c->own, nc * sizeof *np);
        if (!np)
            return NULL;
        c->own = np;
        c->capown = nc;
    }
    p = malloc(n ? n : 1);
    if (!p)
        return NULL;
    c->own[c->nown++] = p;
    return p;
}

char* smpp_cmd_dup(smpp_cmd_t* c, const char* p, size_t n)
{
    char* d = (char*)smpp_cmd_alloc(c, n + 1);
    if (!d)
        return NULL;
    if (n)
        memcpy(d, p, n);
    d[n] = 0;
    return d;
}

void smpp_part_release(smpp_part_t* p)
{
    if (p->wire) {
        volatile uint8_t* v = p->wire;
        size_t k = p->wn;
        while (k--)
            *v++ = 0;
        free(p->wire);
        p->wire = NULL;
    }
    smpp_frame_free(p->resp);
    p->resp = NULL;
}

static void cmd_free_mem(smpp_cmd_t* c)
{
    size_t i;
    if (c->kind == K_BIND && c->tmpl.s[SS_PASSWORD].n && c->tmpl.s[SS_PASSWORD].p) {
        volatile char* v = (volatile char*)(uintptr_t)c->tmpl.s[SS_PASSWORD].p;
        size_t k = c->tmpl.s[SS_PASSWORD].n;
        while (k--)
            *v++ = 0;
    }
    for (i = 0; i < c->nparts; i++)
        smpp_part_release(&c->parts[i]);
    free(c->parts);
    for (i = 0; i < c->nown; i++)
        free(c->own[i]);
    free(c->own);
    if (c->owner) {
        if (c->lprev)
            c->lprev->lnext = c->lnext;
        else
            c->owner->live_h = c->lnext;
        if (c->lnext)
            c->lnext->lprev = c->lprev;
    }
    free(c);
}

void smpp_cmd_free(JSRuntime* rt, smpp_cmd_t* c)
{
    JS_FreeValueRT(rt, c->resolve);
    JS_FreeValueRT(rt, c->reject);
    c->resolve = c->reject = JS_UNDEFINED;
    cmd_free_mem(c);
}

void smpp_cmd_adopt(smpp_t* s, smpp_cmd_t* c)
{
    c->owner = s;
    c->lprev = NULL;
    c->lnext = s->live_h;
    if (s->live_h)
        s->live_h->lprev = c;
    s->live_h = c;
}

void smpp_enqueue(smpp_t* s, smpp_cmd_t* c, int front)
{
    if (!c->owner)
        smpp_cmd_adopt(s, c);
    c->next = NULL;
    if (front) {
        c->next = s->encq_h;
        s->encq_h = c;
        if (!s->encq_t)
            s->encq_t = c;
    } else {
        if (s->encq_t)
            s->encq_t->next = c;
        else
            s->encq_h = c;
        s->encq_t = c;
    }
}

const char* smpp_fail_code(int fail)
{
    switch (fail) {
    case F_STATUS:
        return "SMPP_ERR";
    case F_TIMEOUT:
        return "SMPP_TIMEOUT";
    case F_CLOSED:
        return "SMPP_CLOSED";
    case F_CONN:
        return "SMPP_CONNECTION";
    case F_THROTTLED:
        return "SMPP_THROTTLED";
    case F_PROTO:
        return "SMPP_PROTOCOL";
    case F_ENCODING:
        return "SMPP_ENCODING";
    default:
        return "SMPP_LOCAL";
    }
}

static void write_raw(smpp_t* s, const void* p, size_t n)
{
    size_t q;
    if (DEAD(s) || s->fd < 0 || !n)
        return;
    q = dyn_aio_queued(s->aio, s->fd);
    if (q >= SMPP_OUT_MAX || (q > 0 && n > SMPP_OUT_MAX - q)) {
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: outbound write buffer limit exceeded");
        return;
    }
    if (dyn_aio_send(s->aio, s->fd, p, n, 0, NULL, NULL) < 0) {
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: cannot write to the socket");
        return;
    }
    s->st_bytes_out += n;
    s->last_activity = dyn_timer_now_ms();
}

static void close_fd(smpp_t* s)
{
    if (s->fd >= 0) {
        dyn_aio_close(s->aio, s->fd);
        s->fd = -1;
#ifdef CONFIG_TLS
        s->tconn = NULL;
#endif
        s->refs--;
    }
}

static void cmd_done(smpp_t* s, smpp_cmd_t* c);

static void part_fail(smpp_t* s, smpp_part_t* p, int fail, uint32_t status)
{
    smpp_cmd_t* c = p->cmd;
    if (p->state == PS_DONE)
        return;
    p->state = PS_DONE;
    p->fail = fail;
    p->status = status;
    if (++c->ndone == c->nparts)
        cmd_done(s, c);
}

void smpp_cmd_fail_all(smpp_t* s, smpp_cmd_t* c, int fail, const char* msg)
{
    uint32_t i, n, left;
    if (c->nparts == 0) {
        c->enc_err = fail;
        snprintf(c->enc_msg, sizeof c->enc_msg, "%s", msg);
        cmd_done(s, c);
        return;
    }
    // the last failed part frees c, so the loop counts down in locals and never reads c again
    n = c->nparts;
    left = n - c->ndone;
    for (i = 0; left && i < n; i++)
        if (c->parts[i].state != PS_DONE) {
            smpp_part_t* p = &c->parts[i];
            if (p->state == PS_QUEUED) {
                smpp_part_t **pp, *q;
                for (pp = &s->sendq_h; (q = *pp) != NULL; pp = &q->next)
                    if (q == p) {
                        *pp = p->next;
                        if (s->sendq_t == p) {
                            s->sendq_t = NULL;
                            for (q = s->sendq_h; q; q = q->next)
                                s->sendq_t = q;
                        }
                        break;
                    }
            }
            left--;
            part_fail(s, p, fail, 0);
        }
}

static void bind_failed(smpp_t* s, smpp_part_t* p)
{
    char m[200];
    JSValue rej = s->conn_rej, e;
    uint32_t st = p->fail == F_STATUS ? p->status : 0;
    const char* nm = smppk_status_name(st);
    snprintf(m, sizeof m, "SMPP: bind refused: %s", nm ? nm : "unknown status");
    s->conn_rej = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, rej)) {
        e = smpp_error(s->ctx, "SMPP_BIND", m, (int64_t)st, 0);
        {
            JSValueConst a[1] = { e };
            JSValue r = JS_Call(s->ctx, rej, JS_UNDEFINED, 1, a);
            if (JS_IsException(r))
                dyn_exc_drop(s->ctx);
            else
                JS_FreeValue(s->ctx, r);
        }
        JS_FreeValue(s->ctx, e);
    }
    JS_FreeValue(s->ctx, rej);
    smpp_kill(s, "SMPP_BIND", m);
}

static void cmd_done(smpp_t* s, smpp_cmd_t* c)
{
    if (c->internal) {
        smpp_part_t* p = c->nparts ? &c->parts[0] : NULL;
        int ok = p && p->fail == F_NONE;
        if (c->kind == K_BIND) {
            if (ok)
                smpp_bind_done(s, p);
            else if (!DEAD(s) && p && p->fail == F_STATUS)
                bind_failed(s, p);
            else if (!DEAD(s))
                smpp_kill(s, "SMPP_BIND", "SMPP: bind failed");
        } else if (c->kind == K_KEEP) {
            s->keep_out = 0;
            if (!ok && !DEAD(s) && p && p->fail == F_TIMEOUT)
                smpp_kill(s, "SMPP_TIMEOUT", "SMPP: the SMSC did not answer enquire_link");
        } else if (c->kind == K_UNBIND) {
            if (!DEAD(s))
                smpp_kill(s, "SMPP_CLOSED", "SMPP: closed");
        }
        smpp_cmd_free(s->rt, c);
        return;
    }
    if (s->nqueued)
        s->nqueued--;
    smpp_cmd_finish(s, c);
}

static void flush_hint(smpp_t* s)
{
    if (!DEAD(s))
        smpp_flush(s);
}

static int can_send(smpp_t* s, const smpp_part_t* p)
{
    int kind = p->cmd->kind;
    if (s->tls_wait || s->st == ST_IDLE || s->st == ST_CONNECTING)
        return 0;
    if (s->st == ST_BINDING)
        return kind == K_BIND;
    if (s->st == ST_UNBINDING)
        return kind == K_UNBIND && smppk_win_inflight(s->win) == 0;
    return s->st == ST_BOUND && kind != K_BIND && kind != K_UNBIND;
}

void smpp_flush(smpp_t* s)
{
    while (s->sendq_h && !DEAD(s) && s->fd >= 0) {
        smpp_part_t* p = s->sendq_h;
        uint64_t now = dyn_timer_now_ms();
        uint32_t seq;
        if (!can_send(s, p))
            break;
        if (p->cmd->kind != K_BIND && p->cmd->kind != K_UNBIND && (p->not_before > now || s->throttle_until > now))
            break;
        seq = smppk_win_open(s->win, now, be32(p->wire + 4), p);
        if (!seq)
            break;
        s->sendq_h = p->next;
        if (!s->sendq_h)
            s->sendq_t = NULL;
        p->next = NULL;
        p->seq = seq;
        p->wire[12] = (uint8_t)(seq >> 24);
        p->wire[13] = (uint8_t)(seq >> 16);
        p->wire[14] = (uint8_t)(seq >> 8);
        p->wire[15] = (uint8_t)seq;
        p->state = PS_FLIGHT;
        if (!p->cmd->internal)
            s->st_submitted++;
        write_raw(s, p->wire, p->wn);
    }
}

static void sendq_push(smpp_t* s, smpp_part_t* p, int front)
{
    p->next = NULL;
    p->state = PS_QUEUED;
    if (front) {
        p->next = s->sendq_h;
        s->sendq_h = p;
        if (!s->sendq_t)
            s->sendq_t = p;
    } else {
        if (s->sendq_t)
            s->sendq_t->next = p;
        else
            s->sendq_h = p;
        s->sendq_t = p;
    }
}

void smpp_send_ack(smpp_t* s, uint32_t seq, uint32_t status)
{
    dyn_sb_t o;
    smppk_pdu_t p;
    if (DEAD(s) || !seq)
        return;
    dyn_sb_init(&o);
    smppk_pdu_init(&p);
    p.id = SMPPK_DELIVER_SM | SMPPK_RESP;
    p.status = status;
    p.seq = seq;
    if (smppk_encode(&o, &p) == SMPPK_OK)
        write_raw(s, o.p, o.n);
    else
        smpp_kill(s, "SMPP_LOCAL", "SMPP: out of memory");
    dyn_sb_free(&o);
}

static int is_retryable(const smpp_cmd_t* c, uint32_t status)
{
    return (status == SMPPK_RTHROTTLED || status == SMPPK_RMSGQFUL) && c->kind != K_BIND && c->kind != K_UNBIND && c->kind != K_KEEP && c->kind != K_ENQUIRE;
}

static int part_resp(smpp_t* s, smpp_part_t* p, smpp_frame_t* f)
{
    smpp_cmd_t* c = p->cmd;
    uint32_t st = f->pdu.status;
    uint16_t tl = 0;
    const uint8_t* cg = smppk_tlv_get(&f->pdu, SMPPK_TLV_CONGESTION_STATE, &tl);
    if (cg && tl == 1) {
        p->congestion = cg[0];
        s->last_congestion = cg[0];
    }
    if (st != 0 && is_retryable(c, st) && p->tries < s->throttle_retries && !s->closing) {
        uint64_t now = dyn_timer_now_ms();
        uint64_t d = smppk_backoff(s->throttle_base, s->throttle_max, p->tries, (uint32_t)(now * 2654435761u + p->seq));
        p->tries++;
        p->not_before = now + d;
        if (p->not_before > s->throttle_until)
            s->throttle_until = p->not_before;
        s->st_throttled++;
        p->seq = 0;
        sendq_push(s, p, 1);
        return 0;
    }
    p->status = st;
    if (st == 0) {
        p->state = PS_DONE;
        p->resp = f;
        if (++c->ndone == c->nparts)
            cmd_done(s, c);
        return 1;
    }
    p->resp = f;
    p->state = PS_DONE;
    p->fail = is_retryable(c, st) ? F_THROTTLED : F_STATUS;
    if (++c->ndone == c->nparts)
        cmd_done(s, c);
    return 1;
}

static int handle_resp(smpp_t* s, smpp_frame_t* f)
{
    uint32_t id = 0;
    void* ck = NULL;
    smpp_part_t* p;
    s->st_responses++;
    if (!smppk_win_close(s->win, f->seq, &id, &ck)) {
        s->st_unmatched++;
        return 0;
    }
    p = (smpp_part_t*)ck;
    if (f->kind == FK_BADRESP) {
        part_fail(s, p, F_PROTO, f->ack_status);
        return 0;
    }
    if (f->pdu.id != SMPPK_GENERIC_NACK && f->pdu.id != (id | SMPPK_RESP)) {
        part_fail(s, p, F_PROTO, 0);
        if (!DEAD(s))
            smpp_kill(s, "SMPP_PROTOCOL", "SMPP: a response does not match the request it answers");
        return 0;
    }
    if (f->pdu.id == SMPPK_GENERIC_NACK && f->pdu.status == 0) {
        part_fail(s, p, F_PROTO, 0);
        return 0;
    }
    return part_resp(s, p, f);
}

static int dispatch(smpp_t* s, smpp_frame_t* f)
{
    switch (f->kind) {
    case FK_RESP:
    case FK_BADRESP:
        return handle_resp(s, f);
    case FK_REPLY:
        write_raw(s, f->reply, f->replyn);
        break;
    case FK_UNBIND:
        write_raw(s, f->reply, f->replyn);
        if (!DEAD(s))
            smpp_kill(s, "SMPP_CLOSED", "SMPP: the SMSC unbound the session");
        break;
    case FK_ALERT:
        s->st_alerts++;
        break;
    case FK_DELIVER:
        s->st_delivered++;
        if (f->is_receipt)
            s->st_receipts++;
        if (s->pending_acks >= s->max_pending)
            smpp_send_ack(s, f->seq, SMPPK_RTHROTTLED);
        else
            smpp_deliver_js(s, f);
        break;
    default:
        break;
    }
    return 0;
}

void smpp_kill(smpp_t* s, const char* code, const char* msg)
{
    uint32_t seq;
    void* ck;
    smpp_cmd_t* c;
    smpp_part_t* p;
    JSValue f, g;
    int clean;
    if (DEAD(s))
        return;
    if (s->closing && !strcmp(code, "SMPP_CONNECTION"))
        code = "SMPP_CLOSED";
    clean = !strcmp(code, "SMPP_CLOSED");
    s->st = ST_DEAD;
    s->conn_deadline_ms = s->close_deadline_ms = 0;
    snprintf(s->dead_code, sizeof s->dead_code, "%s", code);
    snprintf(s->dead_msg, sizeof s->dead_msg, "%s", msg);
    close_fd(s);
    if (smpp_in_final) {
        smpp_cmd_t* nx;
        s->final = 1;
        while (smppk_win_drain(s->win, &seq, &ck))
            ((smpp_part_t*)ck)->cmd->reclaim = 1;
        for (p = s->sendq_h; p; p = p->next)
            p->cmd->reclaim = 1;
        for (c = s->encq_h; c; c = c->next)
            c->reclaim = 1;
        s->sendq_h = s->sendq_t = NULL;
        s->encq_h = s->encq_t = NULL;
        for (c = s->live_h; c; c = nx) {
            nx = c->lnext;
            if (c->reclaim)
                smpp_cmd_free(s->rt, c);
            else {
                JS_FreeValueRT(s->rt, c->resolve);
                JS_FreeValueRT(s->rt, c->reject);
                c->resolve = c->reject = JS_UNDEFINED;
            }
        }
        JS_FreeValueRT(s->rt, s->conn_res);
        JS_FreeValueRT(s->rt, s->conn_rej);
        JS_FreeValueRT(s->rt, s->close_res);
        JS_FreeValueRT(s->rt, s->close_rej);
        s->conn_res = s->conn_rej = s->close_res = s->close_rej = JS_UNDEFINED;
        return;
    }
    if (JS_IsFunction(s->ctx, s->conn_rej)) {
        JSValue e = smpp_error(s->ctx, code, msg, -1, 0);
        JSValueConst a[1] = { e };
        JSValue r = JS_Call(s->ctx, s->conn_rej, JS_UNDEFINED, 1, a);
        if (JS_IsException(r))
            dyn_exc_drop(s->ctx);
        else
            JS_FreeValue(s->ctx, r);
        JS_FreeValue(s->ctx, e);
    }
    JS_FreeValue(s->ctx, s->conn_res);
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_res = s->conn_rej = JS_UNDEFINED;
    while (smppk_win_drain(s->win, &seq, &ck)) {
        smpp_part_t* q = (smpp_part_t*)ck;
        part_fail(s, q, !strcmp(code, "SMPP_TIMEOUT") ? F_TIMEOUT : clean ? F_CLOSED : !strcmp(code, "SMPP_PROTOCOL") ? F_PROTO : F_CONN, 0);
    }
    while ((p = s->sendq_h) != NULL) {
        s->sendq_h = p->next;
        p->next = NULL;
        p->state = PS_NEW;
        part_fail(s, p, clean ? F_CLOSED : F_CONN, 0);
    }
    s->sendq_t = NULL;
    while ((c = s->encq_h) != NULL) {
        s->encq_h = c->next;
        smpp_cmd_fail_all(s, c, clean ? F_CLOSED : F_CONN, msg);
    }
    s->encq_t = NULL;
    f = s->close_res;
    g = s->close_rej;
    s->close_res = s->close_rej = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, f) || JS_IsFunction(s->ctx, g)) {
        JSValue fn = clean ? f : g;
        if (JS_IsFunction(s->ctx, fn)) {
            JSValue e = clean ? JS_UNDEFINED : smpp_error(s->ctx, code, msg, -1, 0);
            JSValueConst a[1] = { e };
            JSValue r = JS_Call(s->ctx, fn, JS_UNDEFINED, JS_IsUndefined(e) ? 0 : 1, a);
            if (JS_IsException(r))
                dyn_exc_drop(s->ctx);
            else
                JS_FreeValue(s->ctx, r);
            JS_FreeValue(s->ctx, e);
        }
    }
    JS_FreeValue(s->ctx, f);
    JS_FreeValue(s->ctx, g);
    if (JS_IsFunction(s->ctx, s->on_close)) {
        JSValue e = clean ? JS_UNDEFINED : smpp_error(s->ctx, code, msg, -1, 0);
        JSValueConst a[1] = { e };
        JSValue r = JS_Call(s->ctx, s->on_close, JS_UNDEFINED, JS_IsUndefined(e) ? 0 : 1, a);
        if (JS_IsException(r))
            dyn_exc_drop(s->ctx);
        else
            JS_FreeValue(s->ctx, r);
        JS_FreeValue(s->ctx, e);
    }
    smpp_release_if_idle(s);
}

static void eof_now(smpp_t* s)
{
    if (s->closing)
        smpp_kill(s, "SMPP_CLOSED", "SMPP: closed");
    else
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: the SMSC closed the connection");
}

static void job_work(void* arg)
{
    smpp_job_t* j = (smpp_job_t*)arg;
    smpp_eng_work(&j->s->eng, j);
}

static void cmds_to_sendq(smpp_t* s, smpp_job_t* j)
{
    size_t i;
    for (i = 0; i < j->ncmd; i++) {
        smpp_cmd_t* c = j->cmds[i];
        uint32_t k;
        if (DEAD(s)) {
            smpp_cmd_fail_all(s, c, !strcmp(s->dead_code, "SMPP_CLOSED") ? F_CLOSED : F_CONN, s->dead_msg);
            continue;
        }
        if (c->enc_err) {
            if (c->internal) {
                smpp_cmd_free(s->rt, c);
                smpp_kill(s, "SMPP_LOCAL", "SMPP: cannot encode a session PDU");
            } else
                cmd_done(s, c);
            continue;
        }
        if (s->closing && !c->internal) {
            smpp_cmd_fail_all(s, c, F_CLOSED, "SMPP: closed before the command was sent");
            continue;
        }
        for (k = 0; k < c->nparts; k++)
            sendq_push(s, &c->parts[k], c->kind == K_BIND || c->kind == K_UNBIND ? 1 : 0);
    }
}

static void release_inq_slot(smpp_t* s, smpp_job_t* j)
{
    if (j->inq_slot >= 0) {
        dyn_sb_t* used_sb = &s->inq[j->inq_slot];
        if (used_sb->cap > SMPP_INQ_TRIM)
            dyn_sb_free(used_sb);
        else
            used_sb->n = 0;
        j->inq_slot = -1;
    }
}

static void job_done(void* arg)
{
    smpp_job_t* j = (smpp_job_t*)arg;
    smpp_t* s = j->s;
    smpp_frame_t* f;
    smpp_enter(s);
    if (s->final) {
        while ((f = j->fh) != NULL) {
            j->fh = f->next;
            smpp_frame_free(f);
        }
        while (j->ncmd)
            smpp_cmd_free(s->rt, j->cmds[--j->ncmd]);
        release_inq_slot(s, j);
        s->busy = 0;
        s->refs--;
        smpp_leave(s);
        return;
    }
    while ((f = j->fh) != NULL) {
        j->fh = f->next;
        f->next = NULL;
        if (DEAD(s) || !dispatch(s, f))
            smpp_frame_free(f);
    }
    if (!DEAD(s) && j->rc)
        smpp_kill(s, j->rc == SMPPK_ENOMEM ? "SMPP_LOCAL" : "SMPP_PROTOCOL", j->rc == SMPPK_ENOMEM ? "SMPP: out of memory" : j->rc == SMPPK_ELONG ? "SMPP: a PDU is over limits.pduBytes" : "SMPP: invalid command_length");
    cmds_to_sendq(s, j);
    release_inq_slot(s, j);
    s->busy = 0;
    if (!DEAD(s))
        smpp_flush(s);
    if (!DEAD(s) && s->eof && !s->inq[s->inq_idx].n)
        eof_now(s);
    if (!DEAD(s))
        smpp_pump(s);
    s->refs--;
    smpp_release_if_idle(s);
    smpp_leave(s);
}

static void submit_job(smpp_t* s, smpp_job_t* j)
{
    j->s = s;
    s->busy = 1;
    s->refs++;
    if (dyn_aio_offload_cpu(s->aio, job_work, job_done, j) != 0)
        s->parked = 1;
}

void smpp_run_parked(smpp_t* s)
{
    while (s->parked && dyn_aio_pool_warm(s->aio) != 0) {
        s->parked = 0;
        job_work(&s->job);
        job_done(&s->job);
    }
}

void smpp_pump(smpp_t* s)
{
    smpp_job_t* j = NULL;
    if (DEAD(s) || s->busy)
        return;
    if (s->fd >= 0 && !s->tls_wait && s->st != ST_IDLE && s->st != ST_CONNECTING)
        smpp_flush(s);
    while (s->encq_h && (s->st != ST_IDLE)) {
        smpp_cmd_t* c = s->encq_h;
        if (s->st == ST_CONNECTING && !c->internal)
            break;
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        if (j->ncmd == SMPP_BUILD_MAX)
            break;
        s->encq_h = c->next;
        if (!s->encq_h)
            s->encq_t = NULL;
        c->next = NULL;
        j->cmds[j->ncmd++] = c;
    }
    if (s->inq[s->inq_idx].n && !s->tls_wait) {
        int slot = s->inq_idx;
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        j->inq_slot = slot;
        j->in = (uint8_t*)s->inq[slot].p;
        j->n = s->inq[slot].n;
        s->inq_idx ^= 1;
        s->inq[s->inq_idx].n = 0;
        s->inq[s->inq_idx].oom = 0;
    }
    if (s->sweep_due && s->eng.reasm) {
        if (!j) {
            j = &s->job;
            memset(j, 0, sizeof *j);
            j->inq_slot = -1;
        }
        j->sweep = 1;
        s->sweep_due = 0;
    }
    if (j) {
        j->now = dyn_timer_now_ms();
        submit_job(s, j);
    }
    smpp_release_if_idle(s);
}

static void on_recv(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    smpp_t* s = (smpp_t*)ud;
    (void)aio;
    if (DEAD(s))
        return;
    smpp_enter(s);
    if ((res < 0 || (res == 0 && len == 0)) && (s->busy || s->inq[s->inq_idx].n))
        s->eof = 1;
    else if (res < 0 || (res == 0 && len == 0))
        eof_now(s);
    else if ((uint64_t)s->inq[s->inq_idx].n + len > (uint64_t)s->eng.cfg.pdu_max * 4u + 65536u)
        smpp_kill(s, "SMPP_PROTOCOL", "SMPP: the SMSC sent more than limits.pduBytes allows while a parse was running");
    else {
        dyn_sb_t* inq = &s->inq[s->inq_idx];
        s->st_bytes_in += len;
        s->last_activity = dyn_timer_now_ms();
        dyn_sb_put(inq, (const char*)buf, len);
        if (inq->oom)
            smpp_kill(s, "SMPP_LOCAL", "SMPP: out of memory");
        else
            smpp_pump(s);
    }
    smpp_leave(s);
}

static int bind_start(smpp_t* s)
{
    smpp_cmd_t* c = smpp_cmd_new(K_BIND);
    smppk_pdu_t* p;
    if (!c) {
        smpp_kill(s, "SMPP_LOCAL", "SMPP: out of memory");
        return -1;
    }
    c->internal = 1;
    p = &c->tmpl;
    p->id = s->mode == MODE_TX ? SMPPK_BIND_TRANSMITTER : s->mode == MODE_RX ? SMPPK_BIND_RECEIVER : SMPPK_BIND_TRANSCEIVER;
    p->s[SS_SYSID].p = smpp_cmd_dup(c, s->system_id, strlen(s->system_id));
    p->s[SS_SYSID].n = (uint32_t)strlen(s->system_id);
    p->s[SS_PASSWORD].p = smpp_cmd_dup(c, s->password, strlen(s->password));
    p->s[SS_PASSWORD].n = (uint32_t)strlen(s->password);
    p->s[SS_SYSTYPE].p = smpp_cmd_dup(c, s->system_type, strlen(s->system_type));
    p->s[SS_SYSTYPE].n = (uint32_t)strlen(s->system_type);
    p->s[SS_RANGE].p = smpp_cmd_dup(c, s->address_range, strlen(s->address_range));
    p->s[SS_RANGE].n = (uint32_t)strlen(s->address_range);
    p->v[SV_VERSION] = s->version;
    p->v[SV_SRCTON] = s->addr_ton;
    p->v[SV_SRCNPI] = s->addr_npi;
    if (!p->s[SS_SYSID].p || !p->s[SS_PASSWORD].p || !p->s[SS_SYSTYPE].p || !p->s[SS_RANGE].p) {
        smpp_cmd_free(s->rt, c);
        smpp_kill(s, "SMPP_LOCAL", "SMPP: out of memory");
        return -1;
    }
    s->st = ST_BINDING;
    smpp_enqueue(s, c, 1);
    smpp_pump(s);
    return 0;
}

#ifdef CONFIG_TLS
static void on_tls_done(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    smpp_t* s = (smpp_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    smpp_enter(s);
    if (res < 0)
        smpp_kill(s, "SMPP_TLS", "SMPP: TLS handshake failed");
    else if (s->tls_wait) {
        s->tls_wait = 0;
        bind_start(s);
    }
    smpp_leave(s);
}

static int start_tls(smpp_t* s)
{
    dyn_tls_opts_t to;
    char terr[192];
    dyn_tls_conn_t* t;
    memset(&to, 0, sizeof to);
    to.ca_file = s->ca;
    if (!s->tls_ctx)
        s->tls_ctx = dyn_tls_ctx_client(&to, terr, sizeof terr);
    if (!s->tls_ctx) {
        smpp_kill(s, "SMPP_TLS", terr);
        return -1;
    }
    t = dyn_tls_conn_new(s->tls_ctx, s->servername ? s->servername : s->host, terr, sizeof terr);
    if (!t) {
        smpp_kill(s, "SMPP_TLS", terr);
        return -1;
    }
    if (dyn_aio_tls_attach(s->aio, s->fd, t, on_tls_done, s) < 0) {
        dyn_tls_conn_free(t);
        smpp_kill(s, "SMPP_TLS", "SMPP: cannot attach the TLS engine");
        return -1;
    }
    s->tls_wait = 1;
    s->tconn = t;
    if (dyn_aio_tls_start(s->aio, s->fd) < 0) {
        smpp_kill(s, "SMPP_TLS", "SMPP: TLS handshake failed to start");
        return -1;
    }
    return 0;
}
#endif

static void on_connect(dyn_aio_t* aio, int res, const uint8_t* buf, unsigned len, void* ud)
{
    smpp_t* s = (smpp_t*)ud;
    (void)aio;
    (void)buf;
    (void)len;
    if (DEAD(s))
        return;
    smpp_enter(s);
    if (res < 0)
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: connect failed");
    else if (dyn_aio_recv(s->aio, s->fd, 0, 1, on_recv, s) < 0)
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: cannot read from the socket");
    else {
        s->last_activity = dyn_timer_now_ms();
#ifdef CONFIG_TLS
        if (s->tls)
            start_tls(s);
        else
            bind_start(s);
#else
        bind_start(s);
#endif
    }
    smpp_leave(s);
}

int smpp_open(smpp_t* s)
{
    s->st = ST_CONNECTING;
    s->conn_deadline_ms = dyn_timer_now_ms() + s->connect_ms;
    s->refs++;
    s->fd = dyn_aio_connect(s->aio, s->host, s->port, on_connect, s);
    if (s->fd < 0) {
        s->refs--;
        smpp_kill(s, "SMPP_CONNECTION", "SMPP: connect failed");
        return -1;
    }
    return 0;
}

void smpp_bind_done(smpp_t* s, smpp_part_t* p)
{
    JSValue f = s->conn_res, v = JS_UNDEFINED;
    uint16_t tl = 0;
    const uint8_t* ver = p->resp ? smppk_tlv_get(&p->resp->pdu, SMPPK_TLV_SC_INTERFACE_VERSION, &tl) : NULL;
    size_t n = p->resp ? p->resp->pdu.s[SS_SYSID].n : 0;
    if (n > 16)
        n = 16;
    if (n)
        memcpy(s->peer_id, p->resp->pdu.s[SS_SYSID].p, n);
    s->peer_id[n] = 0;
    s->peer_version = ver && tl == 1 ? ver[0] : 0x34;
    s->st = ST_BOUND;
    s->bound_ok = 1;
    s->conn_deadline_ms = 0;
    s->conn_res = JS_UNDEFINED;
    JS_FreeValue(s->ctx, s->conn_rej);
    s->conn_rej = JS_UNDEFINED;
    if (JS_IsFunction(s->ctx, f)) {
        JSValue o = JS_NewObject(s->ctx);
        if (!JS_IsException(o)) {
            if (JS_DefinePropertyValueStr(s->ctx, o, "systemId", JS_NewString(s->ctx, s->peer_id), JS_PROP_C_W_E) < 0
                || JS_DefinePropertyValueStr(s->ctx, o, "version", JS_NewString(s->ctx, s->peer_version >= 0x50 ? "5.0" : "3.4"), JS_PROP_C_W_E) < 0) {
                JS_FreeValue(s->ctx, o);
                o = JS_UNDEFINED;
                dyn_exc_drop(s->ctx);
            }
        } else {
            dyn_exc_drop(s->ctx);
            o = JS_UNDEFINED;
        }
        v = o;
        {
            JSValueConst a[1] = { v };
            JSValue r = JS_Call(s->ctx, f, JS_UNDEFINED, 1, a);
            if (JS_IsException(r))
                dyn_exc_drop(s->ctx);
            else
                JS_FreeValue(s->ctx, r);
        }
        JS_FreeValue(s->ctx, v);
    }
    JS_FreeValue(s->ctx, f);
    if (!DEAD(s))
        flush_hint(s);
}

void smpp_begin_close(smpp_t* s)
{
    smpp_cmd_t *c, *keep = NULL, **tail = &keep;
    smpp_part_t *p, **pp;
    s->closing = 1;
    while ((c = s->encq_h) != NULL) {
        s->encq_h = c->next;
        c->next = NULL;
        if (c->internal) {
            *tail = c;
            tail = &c->next;
            continue;
        }
        smpp_cmd_fail_all(s, c, F_CLOSED, "SMPP: closed before the command was sent");
    }
    s->encq_h = keep;
    for (s->encq_t = keep; s->encq_t && s->encq_t->next; s->encq_t = s->encq_t->next)
        ;
    for (pp = &s->sendq_h; (p = *pp) != NULL;) {
        if (!p->cmd->internal) {
            *pp = p->next;
            p->next = NULL;
            p->state = PS_NEW;
            part_fail(s, p, F_CLOSED, 0);
            pp = &s->sendq_h;
            continue;
        }
        pp = &p->next;
    }
    s->sendq_t = NULL;
    for (p = s->sendq_h; p; p = p->next)
        s->sendq_t = p;
    if (s->st == ST_BOUND) {
        smpp_cmd_t* u = smpp_cmd_new(K_UNBIND);
        if (!u) {
            smpp_kill(s, "SMPP_CLOSED", "SMPP: closed");
            return;
        }
        u->internal = 1;
        u->tmpl.id = SMPPK_UNBIND;
        s->st = ST_UNBINDING;
        s->close_deadline_ms = dyn_timer_now_ms() + s->response_ms * 2;
        smpp_enqueue(s, u, 0);
        smpp_pump(s);
    } else if (s->st != ST_UNBINDING)
        smpp_kill(s, "SMPP_CLOSED", "SMPP: closed");
}

void smpp_tick(void* ud)
{
    smpp_t* s = (smpp_t*)ud;
    uint64_t now = dyn_timer_now_ms();
    uint32_t seq;
    void* ck;
    smpp_enter(s);
    if (s->parked && dyn_aio_cpu_room(s->aio)) {
        s->parked = 0;
        if (dyn_aio_offload_cpu(s->aio, job_work, job_done, &s->job) != 0)
            s->parked = 1;
    }
    if (!DEAD(s) && s->conn_deadline_ms && now >= s->conn_deadline_ms)
        smpp_kill(s, "SMPP_TIMEOUT", "SMPP: timed out connecting, negotiating TLS or binding");
    if (!DEAD(s) && s->close_deadline_ms && now >= s->close_deadline_ms)
        smpp_kill(s, "SMPP_CLOSED", "SMPP: closed");
    while (!DEAD(s) && smppk_win_expire(s->win, now, &seq, &ck)) {
        smpp_part_t* p = (smpp_part_t*)ck;
        s->st_timeouts++;
        if (p->cmd->internal && p->cmd->kind == K_BIND)
            smpp_kill(s, "SMPP_TIMEOUT", "SMPP: the SMSC did not answer the bind");
        part_fail(s, p, F_TIMEOUT, 0);
    }
    if (!DEAD(s) && s->st == ST_BOUND && !s->closing && s->keepalive_ms && !s->keep_out && now - s->last_activity >= s->keepalive_ms) {
        smpp_cmd_t* k = smpp_cmd_new(K_KEEP);
        if (k) {
            k->internal = 1;
            k->tmpl.id = SMPPK_ENQUIRE_LINK;
            s->keep_out = 1;
            smpp_enqueue(s, k, 1);
        }
    }
    if (!DEAD(s) && s->st == ST_BOUND && s->eng.cfg.rx && !s->busy && s->eng.reasm && smppk_reasm_count(s->eng.reasm) && now >= s->next_sweep) {
        s->sweep_due = 1;
        s->next_sweep = now + 250;
    }
    if (!DEAD(s)) {
        smpp_flush(s);
        smpp_pump(s);
    }
    smpp_leave(s);
}
#endif
