#ifndef TEXTK_TRUNC_MODEL_H
#define TEXTK_TRUNC_MODEL_H

#include <stddef.h>

enum { TM_LONGEST = 0, TM_FIRST = 1, TM_SECOND = 2 };

static int tm_truncate(int strategy, int has_pair, size_t max_length, size_t* len1, size_t* len2)
{
    size_t total, to_remove, n1, n2, t;
    int swap = 0;
    if (max_length == 0) {
        *len1 = 0;
        *len2 = 0;
        return 0;
    }
    total = *len1 + (has_pair ? *len2 : 0);
    if (total <= max_length)
        return 0;
    to_remove = total - max_length;
    if (strategy == TM_LONGEST) {
        if (!has_pair) {
            *len1 = total - to_remove;
            return 0;
        }
        n1 = *len1;
        n2 = *len2;
        if (n1 > n2) {
            swap = 1;
            t = n1;
            n1 = n2;
            n2 = t;
        }
        if (n1 > max_length)
            n2 = n1;
        else
            n2 = n1 > max_length - n1 ? n1 : max_length - n1;
        if (n1 + n2 > max_length) {
            n1 = max_length / 2;
            n2 = n1 + max_length % 2;
        }
        if (swap) {
            t = n1;
            n1 = n2;
            n2 = t;
        }
        if (n1 < *len1)
            *len1 = n1;
        if (n2 < *len2)
            *len2 = n2;
        return 0;
    }
    if (strategy == TM_SECOND && !has_pair)
        return -1;
    {
        size_t* target = strategy == TM_FIRST ? len1 : len2;
        if (*target <= to_remove)
            return -1;
        *target -= to_remove;
    }
    return 0;
}

#endif
