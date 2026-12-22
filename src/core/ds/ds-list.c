#include "ds-internal.h"
#include "ds-list.h"

void dyn_list_init(dyn_list_t* l, dyn_cell_free_fn release, void* ud)
{
    l->head = l->tail = NULL;
    l->length = 0;
    l->release = release;
    l->ud = ud;
}

void dyn_list_free(dyn_list_t* l)
{
    dyn_list_node_t *n, *next;
    for (n = l->head; n; n = next) {
        next = n->next;
        if (l->release)
            l->release(l->ud, &n->value);
        DYN_DS_FREE(n);
    }
    l->head = l->tail = NULL;
    l->length = 0;
}

int dyn_list_push_front(dyn_list_t* l, const dyn_cell_t* v)
{
    dyn_list_node_t* n = (dyn_list_node_t*)DYN_DS_MALLOC(sizeof(*n));
    if (!n)
        return -1;
    n->value = *v;
    n->prev = NULL;
    n->next = l->head;
    if (l->head)
        l->head->prev = n;
    else
        l->tail = n;
    l->head = n;
    l->length++;
    return 0;
}

int dyn_list_push_back(dyn_list_t* l, const dyn_cell_t* v)
{
    dyn_list_node_t* n = (dyn_list_node_t*)DYN_DS_MALLOC(sizeof(*n));
    if (!n)
        return -1;
    n->value = *v;
    n->next = NULL;
    n->prev = l->tail;
    if (l->tail)
        l->tail->next = n;
    else
        l->head = n;
    l->tail = n;
    l->length++;
    return 0;
}

int dyn_list_pop_front(dyn_list_t* l, dyn_cell_t* out)
{
    dyn_list_node_t* n = l->head;
    if (!n)
        return -1;
    l->head = n->next;
    if (l->head)
        l->head->prev = NULL;
    else
        l->tail = NULL;
    l->length--;
    *out = n->value;
    DYN_DS_FREE(n);
    return 0;
}

int dyn_list_pop_back(dyn_list_t* l, dyn_cell_t* out)
{
    dyn_list_node_t* n = l->tail;
    if (!n)
        return -1;
    l->tail = n->prev;
    if (l->tail)
        l->tail->next = NULL;
    else
        l->head = NULL;
    l->length--;
    *out = n->value;
    DYN_DS_FREE(n);
    return 0;
}

void dyn_list_reverse(dyn_list_t* l)
{
    dyn_list_node_t *n = l->head, *t;
    while (n) {
        t = n->next;
        n->next = n->prev;
        n->prev = t;
        n = t;
    }
    t = l->head;
    l->head = l->tail;
    l->tail = t;
}

size_t dyn_list_bytes(const dyn_list_t* l)
{
    return (size_t)l->length * sizeof(dyn_list_node_t);
}

int dyn_list_push_many(dyn_list_t* l, const dyn_cell_t* v, uint32_t n, int front)
{
    uint32_t i;
    if ((uint64_t)l->length + n > DYN_DS_MAX_ITEMS)
        return -2;
    for (i = 0; i < n; i++)
        if ((front ? dyn_list_push_front(l, &v[i]) : dyn_list_push_back(l, &v[i])) < 0) {
            dyn_cell_t o;
            while (i--)
                (void)(front ? dyn_list_pop_front(l, &o) : dyn_list_pop_back(l, &o));
            return -1;
        }
    return 0;
}

uint32_t dyn_list_take(dyn_list_t* l, uint32_t want, int front, dyn_cell_t* out)
{
    uint32_t n = want < l->length ? want : l->length, i;
    for (i = 0; i < n; i++)
        (void)(front ? dyn_list_pop_front(l, &out[i]) : dyn_list_pop_back(l, &out[i]));
    return n;
}

uint32_t dyn_list_copy(const dyn_list_t* l, int reverse, dyn_cell_t* out, dyn_cell_dup_fn dup, void* ud)
{
    const dyn_list_node_t* p;
    uint32_t i = 0;
    for (p = reverse ? l->tail : l->head; p; p = reverse ? p->prev : p->next, i++) {
        if (dup)
            dup(ud, &p->value, &out[i]);
        else
            out[i] = p->value;
    }
    return i;
}

void dyn_list_each(const dyn_list_t* l, dyn_cell_visit_fn fn, void* ud)
{
    const dyn_list_node_t* p;
    for (p = l->head; p; p = p->next)
        fn(ud, &p->value);
}

int dyn_list_equal(const dyn_list_t* a, const dyn_list_t* b, dyn_cell_eq_fn eq, void* ud)
{
    const dyn_list_node_t *x, *y;
    int r;
    if (a->length != b->length)
        return 0;
    for (x = a->head, y = b->head; x && y; x = x->next, y = y->next)
        if ((r = eq(ud, &x->value, &y->value)) != 1)
            return r;
    return 1;
}

int dyn_list_clone(dyn_list_t* dst, const dyn_list_t* src, dyn_cell_dup_fn dup, void* ud)
{
    const dyn_list_node_t* p;
    if (dst->length)
        return -1;
    for (p = src->head; p; p = p->next) {
        dyn_cell_t c;
        if (dup)
            dup(ud, &p->value, &c);
        else
            c = p->value;
        if (dyn_list_push_back(dst, &c) < 0) {
            if (dst->release)
                dst->release(dst->ud, &c);
            dyn_list_free(dst);
            return -1;
        }
    }
    return 0;
}

int64_t dyn_list_drain_typed(dyn_list_t* l, const dyn_tview_t* t, dyn_cell_num_fn num, void* ud, uint32_t* bad)
{
    uint32_t n = t->n < l->length ? (uint32_t)t->n : l->length, i;
    const dyn_list_node_t* p;
    double x;
    for (i = 0, p = l->head; i < n; i++, p = p->next)
        if (!num(ud, &p->value, &x)) {
            *bad = i;
            return -1;
        }
    for (i = 0; i < n; i++) {
        dyn_cell_t c;
        dyn_list_pop_front(l, &c);
        num(ud, &c, &x);
        dyn_tview_put(t, i, x);
        if (l->release)
            l->release(l->ud, &c);
    }
    return n;
}
