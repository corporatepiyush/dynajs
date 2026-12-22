// Huffman heap (src/core/dyn-compress.c): pop order is (freq, index) ascending and every node comes out once, 4 nodes.
// formal: unwind=6
// formal: timeout=300
#include "formal.h"
#include <core/dyn-compress.c>

#define N 4


int main(void)
{
    size_t f[2 * N];
    int heap[2 * N], hn = 0, seen[N], k, i, prev = -1, t;

    for (i = 0; i < N; i++) {
        f[i] = nondet_size_t();
        seen[i] = 0;
    }
    for (i = 0; i < N; i++)
        dyn_huff_heap_push(heap, f, &hn, i);
    assert(hn == N);
    for (k = 0; k < N; k++) {
        t = dyn_huff_heap_pop(heap, f, &hn);
        assert(t >= 0 && t < N && !seen[t]);
        seen[t] = 1;
        if (k)
            assert(f[prev] < f[t] || (f[prev] == f[t] && prev < t));
        prev = t;
    }
    assert(hn == 0);
    return 0;
}
