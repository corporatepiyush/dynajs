/* dyna:jobqueue store: the input is an operation sequence, run on a :memory: database and on a naive model. */
#include "core/dyn-jobqk.h"

#ifdef CONFIG_SQLITE

#include <sqlite3.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line, const char* why)
{
    fprintf(stderr, "fuzz_jobqk: oracle failed at line %d: %s\n", line, why);
    abort();
}

#define FZ(c, why)                  \
    do {                            \
        if (!(c))                   \
            fz_die(__LINE__, why);  \
    } while (0)

#define FZ_MAX 1024
#define FZ_REP 4

typedef struct {
    int used, state, keyn, binary, max;
    int64_t id, priority, at, seq, attempts, last_token;
    size_t len;
    char payload[8];
    /* rep is 1 + the repeat that fired the job (keyn -1), 0 for an added one */
    int rep;
    int64_t due;
} fz_job_t;

typedef struct {
    int used, max;
    int64_t every, due, priority, order;
} fz_rep_t;

static const char* const fz_names[FZ_REP] = { "r0", "r1", "r2", "r3" };

typedef struct {
    const uint8_t* p;
    size_t n, i;
} fz_in_t;

static const struct {
    const char* p;
    size_t n;
} fz_keys[4] = { { "a", 1 }, { "a\0b", 3 }, { "b", 1 }, { "key-0001", 8 } };

static unsigned fz_byte(fz_in_t* in)
{
    return in->i < in->n ? in->p[in->i++] : 0;
}

static int fz_before(const fz_job_t* a, const fz_job_t* b)
{
    return a->priority != b->priority ? a->priority > b->priority : a->id < b->id;
}

static void fz_model_lease(fz_job_t* m, int64_t now, int strict)
{
    int i;
    for (i = 0; i < FZ_MAX; i++) {
        fz_job_t* j = &m[i];
        if (!j->used || j->at > now)
            continue;
        if (j->state == JQ_ACTIVE && j->attempts >= j->max) {
            j->state = JQ_DEADLETTER;
            j->at = now;
            j->seq++;
        } else if (j->state == JQ_ACTIVE) {
            j->state = JQ_READY;
            if (strict)
                j->seq++;
        } else if (j->state == JQ_DELAYED) {
            j->state = JQ_READY;
        }
    }
}

static fz_job_t* fz_pick(fz_job_t* m, unsigned b)
{
    int i;
    for (i = 0; i < FZ_MAX; i++) {
        fz_job_t* j = &m[(b + (unsigned)i) % FZ_MAX];
        if (j->used)
            return j;
    }
    return NULL;
}

static void fz_run(jq_store_t* s, jq_op_t* op)
{
    FZ(jq_run(s, op) == 0, op->err);
}

static void fz_fire_key(char* out, size_t cap, int rep, int64_t due)
{
    snprintf(out, cap, "repeat:%s:%lld", fz_names[rep], (long long)due);
}

static int64_t fz_id_of(jq_store_t* s, const char* key)
{
    sqlite3_stmt* st = NULL;
    int64_t id = 0;
    FZ(sqlite3_prepare_v2(jq_db(s), "SELECT id FROM dyn_jobs_v1 WHERE queue='q' AND key=?1", -1, &st, NULL) == SQLITE_OK,
        "id query");
    sqlite3_bind_text(st, 1, key, -1, SQLITE_STATIC);
    if (sqlite3_step(st) == SQLITE_ROW)
        id = sqlite3_column_int64(st, 0);
    sqlite3_finalize(st);
    return id;
}

/* one job per due repeat, oldest first, then the cursor jumps past now on its own grid */
static void fz_model_tick(jq_store_t* s, fz_job_t* m, fz_rep_t* reps, int64_t now, int64_t* max_id)
{
    for (;;) {
        fz_rep_t* r = NULL;
        char key[64];
        int i, n, slot = -1, held = 0;
        for (i = 0; i < FZ_REP; i++)
            if (reps[i].used && reps[i].due <= now
                && (!r || reps[i].due < r->due || (reps[i].due == r->due && reps[i].order < r->order)))
                r = &reps[i];
        if (!r)
            return;
        n = (int)(r - reps);
        for (i = 0; i < FZ_MAX; i++) {
            if (m[i].used && m[i].rep == n + 1 && m[i].due == r->due)
                held = 1;
            if (!m[i].used && slot < 0)
                slot = i;
        }
        if (!held) {
            fz_job_t* j;
            FZ(slot >= 0, "model full");
            j = &m[slot];
            memset(j, 0, sizeof *j);
            fz_fire_key(key, sizeof key, n, r->due);
            j->id = fz_id_of(s, key);
            FZ(j->id > *max_id, "a due repeat made no job, or reused an id");
            *max_id = j->id;
            j->used = 1;
            j->state = JQ_READY;
            j->priority = r->priority;
            j->at = now;
            j->max = r->max;
            j->keyn = -1;
            j->rep = n + 1;
            j->due = r->due;
            j->len = 2;
            memcpy(j->payload, fz_names[n], 2);
        }
        r->due += r->every * ((now - r->due) / r->every + 1);
    }
}

static int64_t fz_next_in(const fz_job_t* m, const fz_rep_t* reps, int64_t now)
{
    int64_t best = -1;
    int i;
    for (i = 0; i < FZ_MAX; i++)
        if (m[i].used && (m[i].state == JQ_DELAYED || m[i].state == JQ_ACTIVE) && (best < 0 || m[i].at < best))
            best = m[i].at;
    for (i = 0; i < FZ_REP; i++)
        if (reps[i].used && (best < 0 || reps[i].due < best))
            best = reps[i].due;
    return best < 0 ? -1 : best > now ? best - now : 0;
}

/* "<digits><unit>"+ with the unit taken as the whole letter run; -1 when not of that shape or out of range */
static int64_t fz_every_ref(const char* s, size_t n)
{
    long double total = 0;
    size_t i = 0;
    while (i < n) {
        long double v = 0;
        size_t digits = i, unit;
        for (; i < n && s[i] >= '0' && s[i] <= '9'; i++)
            v = v * 10 + (s[i] - '0');
        unit = i;
        for (; i < n && s[i] >= 'a' && s[i] <= 'z'; i++) {
        }
        if (unit == digits)
            return -1;
        if (i - unit == 2 && !memcmp(s + unit, "ms", 2))
            total += v;
        else if (i - unit == 1 && s[unit] == 's')
            total += v * 1000;
        else if (i - unit == 1 && s[unit] == 'm')
            total += v * 60000;
        else if (i - unit == 1 && s[unit] == 'h')
            total += v * 3600000;
        else if (i - unit == 1 && s[unit] == 'd')
            total += v * 86400000;
        else
            return -1;
    }
    return total >= 100 && total <= 315360000000.0L ? (int64_t)total : -1;
}

static void fz_check_every(fz_in_t* in, unsigned a)
{
    static const char alphabet[] = "0123456789000msmhdx ";
    char expr[64] = "@every ", err[160];
    size_t n = 1 + a % 40, i;
    int64_t got = 0, want;
    int rc;
    for (i = 0; i < n; i++)
        expr[7 + i] = alphabet[fz_byte(in) % (sizeof alphabet - 1)];
    want = fz_every_ref(expr + 7, n);
    rc = jq_schedule_check(expr, 7 + n, &got, err, sizeof err);
    FZ(want < 0 ? rc == -1 : rc == 0 && got == want, "@every duration");
}

static void fz_check_key(const fz_job_t* j, const char* key, size_t key_len)
{
    char want[64];
    if (j->rep) {
        fz_fire_key(want, sizeof want, j->rep - 1, j->due);
        FZ(key && key_len == strlen(want) && !memcmp(key, want, key_len), "repeat key");
    } else {
        FZ(j->keyn < 0 ? !key : key_len == fz_keys[j->keyn].n && !memcmp(key, fz_keys[j->keyn].p, key_len), "key changed");
    }
}

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    fz_in_t in = { data, size, 0 };
    static fz_job_t m[FZ_MAX];
    fz_rep_t reps[FZ_REP];
    int64_t now = 1000, max_id = 0, order = 0;
    int steps, strict = size > 0 && (data[0] & 1) != 0;
    jq_store_t* s = jq_new_ex(":memory:", "q", 0, 0, strict);
    if (!s)
        return 0;
    memset(m, 0, sizeof m);
    memset(reps, 0, sizeof reps);
    for (steps = 0; steps < 200 && in.i < in.n; steps++) {
        unsigned kind = fz_byte(&in) % 22, a = fz_byte(&in), b = fz_byte(&in);
        fz_job_t *j = NULL, *e = NULL;
        jq_op_t op;
        int i;
        memset(&op, 0, sizeof op);
        op.now = now;
        if (kind == 0) {
            char pay[8] = { 0 };
            int keyn = a % 8 < 4 ? (int)(a % 8) : -1, slot = -1;
            size_t len = b % 8;
            for (i = 0; i < (int)len; i++)
                pay[i] = (char)('a' + (b + (unsigned)i) % 26);
            for (i = 0; i < FZ_MAX; i++) {
                if (m[i].used && keyn >= 0 && m[i].keyn == keyn)
                    e = &m[i];
                if (!m[i].used && slot < 0)
                    slot = i;
            }
            if (!e && slot < 0)
                continue;
            op.kind = JQ_ADD;
            op.delay_ms = (a >> 3) % 4 * 50;
            op.priority = (int)((b >> 3) % 5) - 2;
            op.max_attempts = 1 + (b >> 6);
            op.binary = (a >> 5) & 1;
            op.data = pay;
            op.data_len = len;
            if (keyn >= 0) {
                op.key = fz_keys[keyn].p;
                op.key_len = fz_keys[keyn].n;
            }
            fz_run(s, &op);
            if (e) {
                FZ(!op.added && op.result == e->id, "a held key must return its job");
            } else {
                FZ(op.added && op.result > max_id, "ids are never reused");
                max_id = op.result;
                j = &m[slot];
                memset(j, 0, sizeof *j);
                j->used = 1;
                j->id = op.result;
                j->state = op.delay_ms ? JQ_DELAYED : JQ_READY;
                j->priority = op.priority;
                j->at = now + op.delay_ms;
                j->max = (int)op.max_attempts;
                j->keyn = keyn;
                j->binary = op.binary;
                j->len = len;
                memcpy(j->payload, pay, sizeof pay);
            }
        } else if (kind == 1) {
            size_t k;
            op.kind = JQ_LEASE;
            op.limit = 1 + a % 5;
            op.lease_ms = 1 + b % 3 * 60;
            op.want_next = 1;
            fz_run(s, &op);
            fz_model_tick(s, m, reps, now, &max_id);
            fz_model_lease(m, now, strict);
            FZ(op.next_in == fz_next_in(m, reps, now), "next_in");
            for (k = 0; k < (size_t)op.limit; k++) {
                jq_row_t* r;
                j = NULL;
                for (i = 0; i < FZ_MAX; i++)
                    if (m[i].used && m[i].state == JQ_READY && (!j || fz_before(&m[i], j)))
                        j = &m[i];
                if (!j)
                    break;
                FZ(k < op.nrows, "lease returned too few jobs");
                r = &op.rows[k];
                j->state = JQ_ACTIVE;
                j->at = now + op.lease_ms;
                j->attempts++;
                j->last_token = ++j->seq;
                FZ(r->id == j->id && r->token == j->seq && r->attempts == j->attempts, "lease order or counters");
                FZ(r->priority == j->priority && r->at == j->at && r->max_attempts == j->max, "lease fields");
                FZ(r->binary == j->binary && r->payload_len == j->len && !memcmp(r->payload, j->payload, j->len),
                    "payload changed");
                fz_check_key(j, r->key, r->key_len);
            }
            FZ(k == op.nrows, "lease returned too many jobs");
        } else if (kind >= 2 && kind <= 4) {
            int64_t token;
            int live;
            j = fz_pick(m, a);
            if (!j)
                continue;
            token = b & 1 ? j->last_token : b & 2 ? j->seq : (int64_t)(b >> 2) - 1;
            live = token > 0 && token == j->seq;
            op.id = j->id;
            op.token = token;
            if (kind == 2) {
                int ok = strict ? (live && j->state == JQ_ACTIVE && j->at > now) : (live && j->state != JQ_DEADLETTER);
                op.kind = JQ_COMPLETE;
                fz_run(s, &op);
                FZ(op.result == ok, "complete");
                if (op.result)
                    j->used = 0;
            } else if (kind == 3) {
                int ok = strict ? (live && j->state == JQ_ACTIVE && j->at > now) : (live && j->state == JQ_ACTIVE);
                op.kind = JQ_EXTEND;
                op.lease_ms = 1 + a % 200;
                fz_run(s, &op);
                FZ(op.result == ok, "extend");
                if (op.result)
                    j->at = now + op.lease_ms;
            } else {
                int64_t want = JQ_FAIL_STALE, delay;
                int ok = strict ? (live && j->state == JQ_ACTIVE && j->at > now)
                                : (live && (j->state == JQ_ACTIVE || j->state == JQ_READY));
                op.kind = JQ_FAIL;
                op.no_retry = (b >> 3) % 4 == 0;
                op.has_delay = (b >> 5) & 1;
                op.delay_ms = op.has_delay ? (b >> 6) * 40 : 0;
                op.backoff_ms = 30;
                op.backoff_max_ms = 100;
                fz_run(s, &op);
                if (ok) {
                    int again = !op.no_retry && j->attempts < j->max;
                    delay = !again ? 0 : op.has_delay ? op.delay_ms : jq_backoff_ms(j->attempts, 30, 100, 0, 0);
                    j->state = !again ? JQ_DEADLETTER : delay ? JQ_DELAYED : JQ_READY;
                    j->at = now + delay;
                    j->seq++;
                    want = again ? JQ_FAIL_RETRY : JQ_FAIL_DEAD;
                }
                FZ(op.result == want, "fail");
            }
        } else if (kind == 5) {
            j = fz_pick(m, a);
            if (!j)
                continue;
            op.kind = JQ_RETRY;
            op.id = j->id;
            fz_run(s, &op);
            FZ(op.result == (j->state == JQ_DEADLETTER), "retry");
            if (op.result) {
                j->state = JQ_READY;
                j->attempts = 0;
                j->at = now;
                j->seq++;
            }
        } else if (kind == 6) {
            size_t k;
            int64_t last;
            op.kind = JQ_DEAD;
            op.limit = 1 + a % 4;
            op.after = b % 3 ? (int64_t)(b % 32) : 0;
            fz_run(s, &op);
            last = op.after;
            for (k = 0; k < (size_t)op.limit; k++) {
                j = NULL;
                for (i = 0; i < FZ_MAX; i++)
                    if (m[i].used && m[i].state == JQ_DEADLETTER && m[i].id > last && (!j || m[i].id < j->id))
                        j = &m[i];
                if (!j)
                    break;
                last = j->id;
                FZ(k < op.nrows && op.rows[k].id == j->id && op.rows[k].at == j->at, "dead list");
                FZ(op.rows[k].attempts == j->attempts, "dead attempts");
            }
            FZ(k == op.nrows, "dead list too long");
        } else if (kind == 7) {
            int64_t n = 0;
            op.kind = JQ_PURGE;
            op.older_ms = a % 3 * 50;
            fz_run(s, &op);
            for (i = 0; i < FZ_MAX; i++)
                if (m[i].used && m[i].state == JQ_DEADLETTER && m[i].at <= now - op.older_ms) {
                    m[i].used = 0;
                    n++;
                }
            FZ(op.result == n, "purge count");
        } else if (kind == 8) {
            int64_t want[JQ_NSTATES] = { 0 };
            op.kind = JQ_COUNTS;
            fz_run(s, &op);
            for (i = 0; i < FZ_MAX; i++)
                if (m[i].used)
                    want[m[i].state == JQ_DELAYED && m[i].at <= now ? JQ_READY : m[i].state]++;
            FZ(!memcmp(want, op.counts, sizeof want), "counts");
        } else if (kind == 16) {
            fz_check_every(&in, a);
        } else if (kind == 11) {
            j = fz_pick(m, a);
            op.kind = JQ_GET;
            op.id = j && b % 8 ? j->id : max_id + 1 + b;
            fz_run(s, &op);
            if (!j || !(b % 8)) {
                FZ(!op.nrows, "get of an unknown id");
            } else {
                const jq_row_t* r;
                FZ(op.nrows == 1, "get");
                r = &op.rows[0];
                FZ(r->state == (j->state == JQ_DELAYED && j->at <= now ? JQ_READY : j->state), "get state");
                FZ(r->attempts == j->attempts && r->priority == j->priority && r->at == j->at, "get fields");
                FZ(r->payload_len == j->len && !memcmp(r->payload, j->payload, j->len), "get payload");
                fz_check_key(j, r->key, r->key_len);
            }
        } else if (kind == 12) {
            j = fz_pick(m, a);
            op.kind = JQ_REMOVE;
            op.id = j && b % 8 ? j->id : max_id + 1 + b;
            fz_run(s, &op);
            FZ(op.result == (j && b % 8), "remove");
            if (op.result)
                j->used = 0;
        } else if (kind == 13) {
            int64_t token;
            j = fz_pick(m, a);
            if (!j)
                continue;
            token = b & 1 ? j->last_token : b & 2 ? j->seq : (int64_t)(b >> 2) - 1;
            op.kind = JQ_RELEASE;
            op.id = j->id;
            op.token = token;
            fz_run(s, &op);
            FZ(op.result == (token > 0 && token == j->seq && j->state == JQ_ACTIVE && (!strict || j->at > now)), "release");
            if (op.result) {
                j->state = JQ_READY;
                j->attempts--;
                j->at = now;
                j->seq++;
            }
        } else if (kind == 14) {
            int n = a % FZ_REP;
            char expr[24];
            fz_rep_t* r = &reps[n];
            int64_t every = 100 + (b % 3) * 70;
            int same = r->used && r->every == every;
            snprintf(expr, sizeof expr, "@every %lldms", (long long)every);
            op.kind = JQ_REPEAT;
            op.name = fz_names[n];
            op.name_len = 2;
            op.expr = expr;
            op.expr_len = strlen(expr);
            op.tz = "UTC";
            op.tz_len = 3;
            op.priority = (int)(b >> 4) % 5 - 2;
            op.max_attempts = 1 + (b >> 6);
            op.data = fz_names[n];
            op.data_len = 2;
            fz_run(s, &op);
            if (!r->used)
                r->order = ++order;
            if (!same)
                r->due = now + every;
            r->used = 1;
            r->every = every;
            r->priority = op.priority;
            r->max = (int)op.max_attempts;
            FZ(op.result == r->due, "repeat: an unchanged schedule keeps its next fire");
        } else if (kind == 15) {
            int n = a % FZ_REP;
            op.kind = JQ_UNREPEAT;
            op.name = fz_names[n];
            op.name_len = 2;
            fz_run(s, &op);
            FZ(op.result == reps[n].used, "unrepeat");
            reps[n].used = 0;
        } else if (kind == 17) {
            jq_item_t items[3];
            char pays[3][4];
            int k, cnt = 1 + (a % 3), free_slots = 0;
            for (i = 0; i < FZ_MAX; i++)
                if (!m[i].used)
                    free_slots++;
            if (free_slots < cnt)
                continue;
            memset(items, 0, sizeof items);
            for (k = 0; k < cnt; k++) {
                int kn = ((a + (unsigned)k) % 6) < 4 ? (int)((a + (unsigned)k) % 6) : -1;
                pays[k][0] = (char)('a' + (b + (unsigned)k) % 26);
                pays[k][1] = (char)('0' + k);
                items[k].delay_ms = ((a >> k) & 1) ? 40 : 0;
                items[k].priority = (int)((b + (unsigned)k) % 5) - 2;
                items[k].max_attempts = 2;
                items[k].data = pays[k];
                items[k].data_len = 2;
                if (kn >= 0) {
                    items[k].key = fz_keys[kn].p;
                    items[k].key_len = fz_keys[kn].n;
                }
            }
            op.kind = JQ_ADD_MANY;
            op.items = items;
            op.nitems = (size_t)cnt;
            op.max_attempts = 2;
            fz_run(s, &op);
            for (k = 0; k < cnt; k++) {
                int kn = ((a + (unsigned)k) % 6) < 4 ? (int)((a + (unsigned)k) % 6) : -1;
                int slot = -1;
                e = NULL;
                for (i = 0; i < FZ_MAX; i++) {
                    if (m[i].used && kn >= 0 && m[i].keyn == kn)
                        e = &m[i];
                    if (!m[i].used && slot < 0)
                        slot = i;
                }
                if (e) {
                    FZ(!op.item_res[k].added && op.item_res[k].id == e->id, "addMany held key");
                } else {
                    FZ(op.item_res[k].added && op.item_res[k].id > max_id && slot >= 0, "addMany new id");
                    max_id = op.item_res[k].id;
                    j = &m[slot];
                    memset(j, 0, sizeof *j);
                    j->used = 1;
                    j->id = op.item_res[k].id;
                    j->state = items[k].delay_ms ? JQ_DELAYED : JQ_READY;
                    j->priority = items[k].priority;
                    j->at = now + items[k].delay_ms;
                    j->max = 2;
                    j->keyn = kn;
                    j->len = 2;
                    memcpy(j->payload, pays[k], 2);
                }
            }
        } else if (kind == 18) {
            jq_item_t items[2];
            fz_job_t* picked[2];
            int k;
            memset(items, 0, sizeof items);
            for (k = 0; k < 2; k++) {
                picked[k] = fz_pick(m, a + (unsigned)k * 7u);
                if (picked[k]) {
                    items[k].id = picked[k]->id;
                    items[k].token = (b & (1u << k)) ? picked[k]->seq : picked[k]->last_token;
                } else {
                    items[k].id = max_id + 10 + k;
                    items[k].token = 1;
                }
            }
            op.kind = JQ_COMPLETE_MANY;
            op.items = items;
            op.nitems = 2;
            fz_run(s, &op);
            for (k = 0; k < 2; k++) {
                fz_job_t* p = picked[k];
                int live = p && p->used && items[k].token > 0 && items[k].token == p->seq;
                int ok = strict ? (live && p->state == JQ_ACTIVE && p->at > now) : (live && p->state != JQ_DEADLETTER);
                FZ(op.item_res[k].result == ok, "completeMany");
                if (ok)
                    p->used = 0;
            }
        } else if (kind == 19) {
            int64_t limit = 1 + (a % 4), after = b % 3 ? (int64_t)(b % 16) : 0, moved = 0, last = after;
            op.kind = JQ_RETRY_DEAD;
            op.limit = limit;
            op.after = after;
            fz_run(s, &op);
            while (moved < limit) {
                j = NULL;
                for (i = 0; i < FZ_MAX; i++)
                    if (m[i].used && m[i].state == JQ_DEADLETTER && m[i].id > last && (!j || m[i].id < j->id))
                        j = &m[i];
                if (!j)
                    break;
                last = j->id;
                j->state = JQ_READY;
                j->attempts = 0;
                j->at = now;
                j->seq++;
                moved++;
            }
            FZ(op.result == moved, "retryDead");
        } else if (kind == 20) {
            size_t want_reps = 0;
            op.kind = JQ_LIST_REPEATS;
            fz_run(s, &op);
            for (i = 0; i < FZ_REP; i++)
                if (reps[i].used)
                    want_reps++;
            FZ(op.nrepeats == want_reps, "listRepeats count");
        } else if (kind == 21) {
            jq_item_t items[2];
            fz_job_t* picked[2];
            int k;
            memset(items, 0, sizeof items);
            for (k = 0; k < 2; k++) {
                picked[k] = fz_pick(m, a + (unsigned)k * 13u);
                items[k].id = picked[k] && (b & (1u << k)) ? picked[k]->id : max_id + 1 + k;
            }
            op.kind = JQ_GET_MANY;
            op.items = items;
            op.nitems = 2;
            fz_run(s, &op);
            FZ(op.nrows == 2, "getMany nrows");
            for (k = 0; k < 2; k++) {
                if (!picked[k] || !(b & (1u << k))) {
                    FZ(op.rows[k].id == 0, "getMany missing");
                } else {
                    FZ(op.rows[k].id == picked[k]->id
                            && op.rows[k].state
                                == (picked[k]->state == JQ_DELAYED && picked[k]->at <= now ? JQ_READY : picked[k]->state),
                        "getMany match");
                }
            }
        } else {
            now += (int64_t)a * (b & 1 ? 3 : 1);
        }
        jq_op_clear(&op);
    }
    jq_free(s);
    return 0;
}

#else

int LLVMFuzzerTestOneInput(const unsigned char* data, unsigned long size);

int LLVMFuzzerTestOneInput(const unsigned char* data, unsigned long size)
{
    (void)data;
    (void)size;
    return 0;
}

#endif
