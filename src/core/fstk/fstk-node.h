#ifndef DYN_FSTK_NODE_H
#define DYN_FSTK_NODE_H

#include "../dyn-fstk.h"

#include <string.h>

#define FSTK_HDR 40u
#define FSTK_MAGIC "DYNAFST1"
#define FSTK_CHAIN 0x80u
#define FSTK_FINAL 0x40u
#define FSTK_HAS_FOUT 0x20u
#define FSTK_COUNT_EXT 31u

typedef struct {
    const uint8_t* labels;
    const uint8_t* deltas;
    const uint8_t* outs;
    uint64_t fout;
    uint32_t start;
    uint16_t narcs;
    uint8_t tw;
    uint8_t ow;
    uint8_t final;
    uint8_t chain;
    uint8_t chain_label;
} fstk_node_t;

static inline uint64_t fstk_rd(const uint8_t* p, unsigned w)
{
    uint64_t v = 0;
    unsigned i;
    for (i = 0; i < w; i++)
        v |= (uint64_t)p[i] << (8 * i);
    return v;
}

static inline void fstk_wr(uint8_t* p, uint64_t v, unsigned w)
{
    unsigned i;
    for (i = 0; i < w; i++)
        p[i] = (uint8_t)(v >> (8 * i));
}

/* addr is the node's last byte and below the body length; 0 when the whole node lies inside the body. */
static inline int fstk_decode(const uint8_t* body, uint32_t addr, fstk_node_t* n)
{
    unsigned h = body[addr], count, fow;
    size_t pos = addr, size;

    if (h & FSTK_CHAIN) {
        n->labels = n->deltas = n->outs = NULL;
        n->fout = 0;
        n->start = addr;
        n->narcs = 1;
        n->tw = n->ow = n->final = 0;
        n->chain = 1;
        n->chain_label = (uint8_t)(h & 0x7Fu);
        return 0;
    }
    count = h & FSTK_COUNT_EXT;
    if (count == FSTK_COUNT_EXT) {
        if (pos == 0)
            return -1;
        count += body[--pos];
        if (count > 256)
            return -1;
    }
    n->final = (h & FSTK_FINAL) != 0;
    if ((h & FSTK_HAS_FOUT) && !n->final)
        return -1;
    n->tw = n->ow = 0;
    if (count || (h & FSTK_HAS_FOUT)) {
        unsigned w;
        if (pos == 0)
            return -1;
        w = body[--pos];
        n->tw = (uint8_t)(w >> 4);
        n->ow = (uint8_t)(w & 15u);
        if (n->tw > 4 || n->ow > 8 || (count && !n->tw) || ((h & FSTK_HAS_FOUT) && !n->ow))
            return -1;
    }
    fow = (h & FSTK_HAS_FOUT) ? n->ow : 0;
    size = fow + (size_t)count * (1u + n->tw + n->ow);
    if (size > pos)
        return -1;
    pos -= fow;
    n->fout = fstk_rd(body + pos, fow);
    pos -= count;
    n->labels = body + pos;
    pos -= (size_t)count * n->tw;
    n->deltas = body + pos;
    pos -= (size_t)count * n->ow;
    n->outs = body + pos;
    n->start = (uint32_t)pos;
    n->narcs = (uint16_t)count;
    n->chain = 0;
    n->chain_label = 0;
    return 0;
}

static inline unsigned fstk_label(const fstk_node_t* n, unsigned i)
{
    return n->chain ? n->chain_label : n->labels[i];
}

static inline uint64_t fstk_out(const fstk_node_t* n, unsigned i)
{
    return n->chain ? 0 : fstk_rd(n->outs + (size_t)i * n->ow, n->ow);
}

/* Targets lie strictly below the source node, so no image can hold a cycle. */
static inline int fstk_target(const fstk_node_t* n, unsigned i, uint32_t* target)
{
    uint64_t d = n->chain ? 1 : fstk_rd(n->deltas + (size_t)i * n->tw, n->tw);
    if (d - 1 >= n->start)
        return -1;
    *target = (uint32_t)(n->start - d);
    return 0;
}

static inline int fstk_find(const fstk_node_t* n, unsigned c)
{
    const uint8_t* p;
    if (n->chain)
        return n->chain_label == c ? 0 : -1;
    p = memchr(n->labels, (int)c, n->narcs);
    return p ? (int)(p - n->labels) : -1;
}

#endif
