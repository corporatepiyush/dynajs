/*
 * test_smppk_sim.c -- the SMPP session machinery of src/core/smppk against a simulated SMSC in virtual time: windowing, response
 * correlation, timeouts with late answers, ESME_RTHROTTLED backoff and retry, out-of-order and chunked responses, a lost connection.
 * Oracle: per-request bookkeeping kept outside the kit (every request settles exactly once; in flight never exceeds the window;
 * sequence numbers on the wire never repeat while unanswered; an accepted message id matches the SMSC's own table).
 * Seeded loops (tests/lib/dyn-fuzzkit.h): DYN_FUZZ_SEED replays, DYN_FUZZ_ITERS scales.
 */
#include "dyn-smppk.h"
#include "../lib/dyn-fuzzkit.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c, ...) FK_CHECK(c, __VA_ARGS__)
#define MAXREQ 400

enum { Q_NEW, Q_QUEUED, Q_FLIGHT, Q_OK, Q_TIMEOUT, Q_THROTTLED, Q_LOST };

typedef struct {
    int state;
    unsigned tries;
    uint64_t not_before;
    uint32_t seq;
    int settled;
    char id[16];
} req_t;

typedef struct {
    uint64_t at;
    uint32_t seq;
    int kind;
    int req;
    int live;
} wire_t;

typedef struct {
    req_t r[MAXREQ];
    wire_t net[2 * MAXREQ * 4];
    size_t nnet;
    smppk_win_t* w;
    smppk_frame_t fr;
    uint32_t window;
    uint64_t now, timeout;
    unsigned settled, retries, sent_max;
    int dead;
    fk_rng_t rng;
    int accepted[MAXREQ];
    uint32_t seq_of_req[MAXREQ];
} sim_t;

static void settle(sim_t* s, int i, int st)
{
    CHECK(!s->r[i].settled, "[sim] request %d settled twice", i);
    s->r[i].settled = 1;
    s->r[i].state = st;
    s->settled++;
}

static void encode_request(int i, uint32_t seq, dyn_sb_t* o)
{
    smppk_pdu_t p;
    smppk_pdu_init(&p);
    p.id = SMPPK_SUBMIT_SM;
    p.seq = seq;
    p.s[SS_SRC].p = "S";
    p.s[SS_SRC].n = 1;
    p.s[SS_DST].p = "1";
    p.s[SS_DST].n = 1;
    p.sm = (const uint8_t*)&i;
    p.sm_len = sizeof i;
    CHECK(smppk_encode(o, &p) == SMPPK_OK, "[sim] encode");
}

static void send_ready(sim_t* s)
{
    int i;
    for (i = 0; i < MAXREQ; i++) {
        req_t* q = &s->r[i];
        uint32_t seq;
        dyn_sb_t o;
        smppk_pdu_t d;
        uint32_t st;
        size_t k;
        if (q->state != Q_QUEUED || q->not_before > s->now)
            continue;
        seq = smppk_win_open(s->w, s->now, SMPPK_SUBMIT_SM, (void*)(uintptr_t)(i + 1));
        if (!seq) {
            CHECK(smppk_win_inflight(s->w) == s->window, "[sim] open refused with room (%u of %u)", smppk_win_inflight(s->w), s->window);
            return;
        }
        CHECK(smppk_win_inflight(s->w) <= s->window, "[sim] window exceeded");
        for (k = 0; k < s->nnet; k++)
            CHECK(!(s->net[k].live && s->net[k].kind == 0 && s->net[k].seq == seq), "[sim] seq %u on the wire twice", seq);
        dyn_sb_init(&o);
        encode_request(i, seq, &o);
        smppk_pdu_init(&d);
        st = smppk_decode((const uint8_t*)o.p, o.n, &d);
        CHECK(st == 0 && d.seq == seq && d.sm_len == sizeof i && !memcmp(d.sm, &i, sizeof i), "[sim] request round trip");
        smppk_pdu_free(&d);
        dyn_sb_free(&o);
        q->state = Q_FLIGHT;
        q->seq = seq;
        s->seq_of_req[i] = seq;
        if (s->nnet < sizeof s->net / sizeof s->net[0]) {
            wire_t* n = &s->net[s->nnet++];
            n->at = s->now + 1 + fk_below(&s->rng, 20);
            n->seq = seq;
            n->kind = 0;
            n->req = i;
            n->live = 1;
        }
    }
}

static void feed_response(sim_t* s, uint32_t seq, uint32_t status, const char* id)
{
    smppk_pdu_t p;
    dyn_sb_t o;
    const uint8_t* b;
    size_t at = 0, n;
    smppk_pdu_init(&p);
    p.id = SMPPK_SUBMIT_SM | SMPPK_RESP;
    p.status = status;
    p.seq = seq;
    if (!status) {
        p.s[SS_MSGID].p = id;
        p.s[SS_MSGID].n = (uint32_t)strlen(id);
    }
    dyn_sb_init(&o);
    CHECK(smppk_encode(&o, &p) == SMPPK_OK, "[sim] encode response");
    b = (const uint8_t*)o.p;
    n = o.n;
    while (at < n) {
        size_t c = 1 + fk_below(&s->rng, 9), u = 0;
        int rc;
        if (c > n - at)
            c = n - at;
        rc = smppk_frame_feed(&s->fr, b + at, c, &u);
        at += u;
        if (rc == SMPPK_OK) {
            smppk_pdu_t d;
            uint32_t id2, st;
            void* ck;
            smppk_pdu_init(&d);
            st = smppk_decode((const uint8_t*)s->fr.buf.p, s->fr.buf.n, &d);
            CHECK(st == 0 && d.id == (SMPPK_SUBMIT_SM | SMPPK_RESP), "[sim] response decode");
            if (smppk_win_close(s->w, d.seq, &id2, &ck)) {
                int i = (int)(uintptr_t)ck - 1;
                CHECK(i >= 0 && i < MAXREQ && s->r[i].state == Q_FLIGHT && s->r[i].seq == d.seq && id2 == SMPPK_SUBMIT_SM, "[sim] response correlated to the wrong request");
                if (i >= 0 && i < MAXREQ && s->r[i].state == Q_FLIGHT) {
                    if (d.status == SMPPK_RTHROTTLED && s->r[i].tries < s->retries) {
                        s->r[i].tries++;
                        s->r[i].not_before = s->now + smppk_backoff(5, 80, s->r[i].tries - 1, (uint32_t)fk_below(&s->rng, 1001));
                        s->r[i].state = Q_QUEUED;
                    } else if (d.status == SMPPK_RTHROTTLED)
                        settle(s, i, Q_THROTTLED);
                    else {
                        CHECK(d.s[SS_MSGID].n > 0 && d.s[SS_MSGID].n < sizeof s->r[i].id, "[sim] message id");
                        memcpy(s->r[i].id, d.s[SS_MSGID].p, d.s[SS_MSGID].n);
                        s->r[i].id[d.s[SS_MSGID].n] = 0;
                        settle(s, i, Q_OK);
                    }
                }
            }
            smppk_pdu_free(&d);
            smppk_frame_reset(&s->fr);
        } else
            CHECK(rc == SMPPK_NEED, "[sim] frame feed rc %d", rc);
    }
    dyn_sb_free(&o);
}

static void run_one(unsigned long case_no)
{
    sim_t* s = (sim_t*)calloc(1, sizeof *s);
    unsigned nreq, i;
    uint32_t seq;
    void* ck;
    char name[32];
    unsigned drop_pct, throttle_pct, late_pct, lose_at;
    if (!s)
        return;
    snprintf(name, sizeof name, "sim%lu", case_no);
    s->rng = fk_stream(name);
    s->rng.s ^= case_no * 0x9E3779B97F4A7C15ULL;
    s->window = 1 + fk_below(&s->rng, 12);
    s->timeout = 30 + fk_below(&s->rng, 100);
    s->retries = fk_below(&s->rng, 4);
    nreq = 1 + fk_below(&s->rng, MAXREQ);
    drop_pct = fk_below(&s->rng, 15);
    throttle_pct = fk_below(&s->rng, 40);
    late_pct = fk_below(&s->rng, 50);
    lose_at = fk_chance(&s->rng, 15) ? 50 + fk_below(&s->rng, 500) : 0;
    s->w = smppk_win_new(s->window, s->timeout);
    smppk_frame_init(&s->fr, 65536);
    CHECK(s->w, "[sim] window");
    for (i = 0; i < nreq; i++)
        s->r[i].state = Q_QUEUED;
    for (; i < MAXREQ; i++) {
        s->r[i].state = Q_OK;
        s->r[i].settled = 1;
    }
    while (s->settled < nreq && !s->dead && s->now < 200000) {
        size_t k;
        s->now++;
        if (lose_at && s->now == lose_at) {
            for (i = 0; i < nreq; i++)
                if (s->r[i].state == Q_FLIGHT || s->r[i].state == Q_QUEUED)
                    settle(s, (int)i, Q_LOST);
            while (smppk_win_drain(s->w, &seq, &ck))
                ;
            s->dead = 1;
            break;
        }
        send_ready(s);
        for (k = 0; k < s->nnet; k++) {
            wire_t* n = &s->net[k];
            if (!n->live || n->at > s->now)
                continue;
            n->live = 0;
            if (n->kind == 0) {
                uint32_t roll = fk_below(&s->rng, 100);
                if (roll < drop_pct)
                    continue;
                if (s->nnet < sizeof s->net / sizeof s->net[0]) {
                    wire_t* m = &s->net[s->nnet++];
                    m->at = s->now + 1 + fk_below(&s->rng, s->timeout / 2 + 1) + (fk_below(&s->rng, 100) < late_pct ? s->timeout : 0);
                    m->seq = n->seq;
                    m->req = n->req;
                    m->kind = roll < drop_pct + throttle_pct ? 2 : 1;
                    m->live = 1;
                }
            } else {
                char id[16];
                snprintf(id, sizeof id, "m%u", n->seq);
                feed_response(s, n->seq, n->kind == 2 ? SMPPK_RTHROTTLED : 0, id);
            }
        }
        while (smppk_win_expire(s->w, s->now, &seq, &ck)) {
            int i2 = (int)(uintptr_t)ck - 1;
            CHECK(i2 >= 0 && i2 < MAXREQ && s->r[i2].state == Q_FLIGHT && s->r[i2].seq == seq, "[sim] expired request mismatch");
            if (i2 >= 0 && i2 < MAXREQ && s->r[i2].state == Q_FLIGHT)
                settle(s, i2, Q_TIMEOUT);
        }
        CHECK(smppk_win_inflight(s->w) <= s->window, "[sim] in flight %u over window %u", smppk_win_inflight(s->w), s->window);
        {
            unsigned flight = 0;
            for (i = 0; i < nreq; i++)
                flight += s->r[i].state == Q_FLIGHT;
            CHECK(flight == smppk_win_inflight(s->w), "[sim] bookkeeping %u vs window %u", flight, smppk_win_inflight(s->w));
        }
    }
    for (i = 0; i < nreq; i++) {
        CHECK(s->r[i].settled, "[sim] request %u never settled (state %d, now %llu)", i, s->r[i].state, (unsigned long long)s->now);
        if (s->r[i].state == Q_OK) {
            char want[16];
            snprintf(want, sizeof want, "m%u", s->r[i].seq);
            CHECK(!strcmp(s->r[i].id, want), "[sim] accepted id %s vs %s", s->r[i].id, want);
        }
    }
    CHECK(smppk_win_inflight(s->w) == 0, "[sim] window empty at the end");
    smppk_frame_free(&s->fr);
    smppk_win_free(s->w);
    free(s);
}

static void seq_wrap_test(void)
{
    smppk_win_t* w = smppk_win_new(4, 100);
    uint32_t a, k, cmd, last = 0;
    void* ck;
    int wrapped = 0;
    CHECK(w, "[wrap] new");
    for (k = 0; k < 100; k++) {
        a = smppk_win_open(w, 0, SMPPK_ENQUIRE_LINK, NULL);
        CHECK(a != 0 && a <= SMPPK_SEQ_MAX, "[wrap] range");
        if (last && a < last)
            wrapped = 1;
        last = a;
        smppk_win_close(w, a, &cmd, &ck);
    }
    CHECK(!wrapped && last == 100, "[wrap] counts up from 1");
    smppk_win_free(w);
}

int main(void)
{
    unsigned long i, n;
    fk_init("test_smppk_sim");
    seq_wrap_test();
    n = fk_iters(300);
    for (i = 0; i < n; i++)
        run_one(i);
    return fk_done("test_smppk_sim");
}
