#include "../dyn-smppk.h"

#include <stdlib.h>
#include <string.h>

#define NIL 0xFFFFFFFFu

typedef struct {
    uint32_t seq, idx;
} slot_t;

typedef struct {
    uint32_t seq, cmd, prev, next;
    uint64_t deadline;
    void* cookie;
} ent_t;

struct smppk_win {
    slot_t* t;
    ent_t* e;
    uint32_t mask, count, window, next, head, tail, free_head;
    uint64_t timeout;
};

static uint32_t hash(uint32_t seq, uint32_t mask)
{
    return (seq * 2654435761u >> 7) & mask;
}

smppk_win_t* smppk_win_new(uint32_t window, uint64_t timeout_ms)
{
    smppk_win_t* w;
    uint32_t cap = 16, i;
    if (window == 0 || window > 0x1000000u)
        return NULL;
    while (cap < window * 2u)
        cap <<= 1;
    w = (smppk_win_t*)calloc(1, sizeof *w);
    if (!w)
        return NULL;
    w->t = (slot_t*)calloc(cap, sizeof *w->t);
    w->e = (ent_t*)calloc(window, sizeof *w->e);
    if (!w->t || !w->e) {
        free(w->t);
        free(w->e);
        free(w);
        return NULL;
    }
    for (i = 0; i < window; i++)
        w->e[i].next = i + 1 < window ? i + 1 : NIL;
    w->free_head = 0;
    w->head = w->tail = NIL;
    w->mask = cap - 1;
    w->window = window;
    w->next = 1;
    w->timeout = timeout_ms;
    return w;
}

void smppk_win_free(smppk_win_t* w)
{
    if (!w)
        return;
    free(w->t);
    free(w->e);
    free(w);
}

static slot_t* find(const smppk_win_t* w, uint32_t seq)
{
    uint32_t i = hash(seq, w->mask);
    while (w->t[i].seq) {
        if (w->t[i].seq == seq)
            return &w->t[i];
        i = (i + 1) & w->mask;
    }
    return NULL;
}

static void erase_slot(smppk_win_t* w, slot_t* s)
{
    uint32_t i = (uint32_t)(s - w->t), j = i;
    for (;;) {
        uint32_t k;
        j = (j + 1) & w->mask;
        if (!w->t[j].seq)
            break;
        k = hash(w->t[j].seq, w->mask);
        if ((j > i && (k <= i || k > j)) || (j < i && (k <= i && k > j))) {
            w->t[i] = w->t[j];
            i = j;
        }
    }
    w->t[i].seq = 0;
}

static void release(smppk_win_t* w, uint32_t idx)
{
    ent_t* e = &w->e[idx];
    if (e->prev != NIL)
        w->e[e->prev].next = e->next;
    else
        w->head = e->next;
    if (e->next != NIL)
        w->e[e->next].prev = e->prev;
    else
        w->tail = e->prev;
    e->next = w->free_head;
    w->free_head = idx;
    w->count--;
}

uint32_t smppk_win_open(smppk_win_t* w, uint64_t now, uint32_t command_id, void* cookie)
{
    uint32_t seq, tries = 0, i, idx;
    ent_t* e;
    if (w->count >= w->window || w->free_head == NIL)
        return 0;
    do {
        seq = w->next;
        w->next = w->next >= SMPPK_SEQ_MAX ? 1 : w->next + 1;
        if (++tries > w->count + 2)
            return 0;
    } while (find(w, seq));
    idx = w->free_head;
    e = &w->e[idx];
    w->free_head = e->next;
    e->seq = seq;
    e->cmd = command_id;
    e->cookie = cookie;
    e->deadline = now + w->timeout;
    e->next = NIL;
    e->prev = w->tail;
    if (w->tail != NIL)
        w->e[w->tail].next = idx;
    else
        w->head = idx;
    w->tail = idx;
    i = hash(seq, w->mask);
    while (w->t[i].seq)
        i = (i + 1) & w->mask;
    w->t[i].seq = seq;
    w->t[i].idx = idx;
    w->count++;
    return seq;
}

int smppk_win_close(smppk_win_t* w, uint32_t seq, uint32_t* command_id, void** cookie)
{
    slot_t* s = seq ? find(w, seq) : NULL;
    uint32_t idx;
    if (!s)
        return 0;
    idx = s->idx;
    *command_id = w->e[idx].cmd;
    *cookie = w->e[idx].cookie;
    erase_slot(w, s);
    release(w, idx);
    return 1;
}

int smppk_win_expire(smppk_win_t* w, uint64_t now, uint32_t* seq, void** cookie)
{
    uint32_t idx = w->head;
    if (idx == NIL || w->e[idx].deadline > now)
        return 0;
    *seq = w->e[idx].seq;
    *cookie = w->e[idx].cookie;
    erase_slot(w, find(w, *seq));
    release(w, idx);
    return 1;
}

int smppk_win_drain(smppk_win_t* w, uint32_t* seq, void** cookie)
{
    return smppk_win_expire(w, UINT64_MAX, seq, cookie);
}

uint32_t smppk_win_inflight(const smppk_win_t* w)
{
    return w->count;
}

uint32_t smppk_win_size(const smppk_win_t* w)
{
    return w->window;
}

uint64_t smppk_win_deadline(const smppk_win_t* w)
{
    return w->head == NIL ? 0 : w->e[w->head].deadline;
}

uint64_t smppk_backoff(uint64_t base_ms, uint64_t max_ms, unsigned attempt, uint32_t jitter)
{
    uint64_t d = base_ms;
    unsigned i;
    for (i = 0; i < attempt && d < max_ms; i++)
        d = d > max_ms / 2 ? max_ms : d * 2;
    if (d > max_ms)
        d = max_ms;
    uint64_t h = d / 2, j = jitter % 1001u;
    return h + h / 1000u * j + h % 1000u * j / 1000u;
}
