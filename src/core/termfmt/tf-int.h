#ifndef TF_INT_H
#define TF_INT_H

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../dyn-termfmt.h"
#include "../dyn-unicode-width.h"

typedef struct {
    uint32_t off, len, w;
} tf_seg_t;

typedef struct {
    tf_seg_t* v;
    size_t n, cap, work;
    const tf_poll_t* poll;
} tf_segs_t;

typedef struct {
    const char *tl, *tm, *tr, *ml, *mm, *mr, *bl, *bm, *br, *h, *v;
} tf_glyphs_t;

extern const tf_glyphs_t tf_boxes[5];

int tf_clean(dyn_sb_t* out, const char* s, size_t n);
uint32_t tf_width(const char* s, size_t n);
uint32_t tf_widest(const char* s, size_t n);
int tf_split(tf_segs_t* v, const char* s, size_t n, uint32_t w, int wrap);
size_t tf_cut(const char* s, size_t n, uint32_t cols, uint32_t* used);
void tf_spaces(dyn_sb_t* out, size_t n);
void tf_repeat(dyn_sb_t* out, const char* g, size_t n);
int tf_ascii(const char* s, size_t n);

#define TF_POLL_UNITS ((size_t)1 << 18)

static inline int tf_tick(const tf_poll_t* p, size_t* work, size_t units)
{
    *work += units;
    if (*work < TF_POLL_UNITS)
        return 0;
    *work = 0;
    return p && p->fn && p->fn(p->ud) ? TF_E_INTR : 0;
}

static inline int tf_ok(const dyn_sb_t* b)
{
    if (b->oom)
        return TF_E_NOMEM;
    return b->n > TF_OUT_MAX ? TF_E_BIG : 0;
}

#endif
