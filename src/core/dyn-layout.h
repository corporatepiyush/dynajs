#ifndef DYN_LAYOUT_H
#define DYN_LAYOUT_H

#include <stddef.h>
#include <stdint.h>

#define LY_E_RANGE (-1)
#define LY_E_INVAL (-2)
#define LY_E_SIZE (-3)
#define LY_E_INTR (-4)

#define LY_SIZE_MAX ((1 << 30) - 1)
#define LY_NODES_MAX ((size_t)1 << 20)
#define LY_WEIGHT_MAX 1024
#define LY_NO_MAX (-1)

#define LY_FIXED 0
#define LY_PERCENT 1
#define LY_RATIO 2
#define LY_FILL 3

#define LY_ROW 0
#define LY_COLUMN 1

#define LY_START 0
#define LY_END 1
#define LY_CENTER 2
#define LY_BETWEEN 3
#define LY_AROUND 4
#define LY_EVENLY 5
#define LY_INHERIT 255

#define LY_B_TOP 1
#define LY_B_RIGHT 2
#define LY_B_BOTTOM 4
#define LY_B_LEFT 8

/* FIXED a cells; PERCENT a 0..100 of the parent's inner size; RATIO a/b, 0 <= a <= b, b >= 1; FILL weight a 0..LY_WEIGHT_MAX.
   Clamped to min 0..LY_SIZE_MAX and max (LY_NO_MAX or >= min). */
typedef struct {
    uint8_t kind;
    int32_t a, b, min, max;
} ly_size_t;

/* parent -1 for node 0, else an index below its own; main runs along the parent's dir, cross across it (default FILL).
   border is a mask of LY_B_*; pad is top, right, bottom, left; align_self LY_INHERIT or START/END/CENTER. */
typedef struct {
    int32_t parent;
    ly_size_t main, cross;
    uint8_t dir, justify, align, align_self, border;
    int32_t pad[4], gap;
} ly_node_t;

typedef struct {
    int32_t x, y, w, h;
} ly_rect_t;

/* Border box and the inner box (after border and padding) of a node. */
typedef struct {
    ly_rect_t box, inner;
} ly_box_t;

/* Bytes of scratch ly_solve needs for n nodes (0 for n above LY_NODES_MAX). */
size_t ly_scratch_size(size_t n);

/* Integer-exact: children keep order, stay in the parent's inner box, never overlap; the overflow is cut from the end.
   Fill shares the free space by weight (largest remainder, lower index first); a deficit shrinks in proportion to base - min. */
int ly_solve(const ly_node_t* nodes, size_t n, ly_rect_t area, ly_box_t* out, void* scratch, size_t scratch_len);

/* ly_solve that calls poll about every 16 Ki nodes placed; nonzero stops it: LY_E_INTR. */
int ly_solve_poll(const ly_node_t* nodes, size_t n, ly_rect_t area, ly_box_t* out, void* scratch, size_t scratch_len, int (*poll)(void* ud), void* ud);

#endif
