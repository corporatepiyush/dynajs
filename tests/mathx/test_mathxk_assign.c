#include "core/mathxk/mathxk-assign.h"
#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>

static int stop_calls = 0;
static int stop_after = 0;

static int stop_now(void* p) { (void)p; return 1; }
static int stop_on_n(void* p) { (void)p; return ++stop_calls >= stop_after; }

static void brute_rect_min(const double* c, size_t rows, size_t cols, int maximize,
    size_t r, uint64_t used_mask, double cur, double* best)
{
    if (r == rows) {
        if (maximize ? (cur > *best) : (cur < *best))
            *best = cur;
        return;
    }
    for (size_t col = 0; col < cols; col++) {
        if (used_mask & (1ULL << col))
            continue;
        brute_rect_min(c, rows, cols, maximize, r + 1u, used_mask | (1ULL << col),
            cur + c[r * cols + col], best);
    }
}

int main(void)
{
    uint32_t ri[8], ci[8];
    size_t n = 0;
    double total = 0.0;

    assert(dyn_mx_linear_sum_assignment(NULL, 1, 1, 0, ri, ci, NULL, &total, NULL, NULL) == DYN_MX_EINVAL);
    assert(dyn_mx_linear_sum_assignment(NULL, 1, 1, 0, ri, ci, &n, NULL, NULL, NULL) == DYN_MX_EINVAL);
    assert(dyn_mx_linear_sum_assignment(NULL, 0, 0, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 0 && total == 0.0);
    assert(dyn_mx_linear_sum_assignment(NULL, 0, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 0 && total == 0.0);
    assert(dyn_mx_linear_sum_assignment(NULL, 3, 0, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 0 && total == 0.0);

    const double one[] = { 42.0 };
    assert(dyn_mx_linear_sum_assignment(one, 1, 1, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 1 && ri[0] == 0 && ci[0] == 0 && fabs(total - 42.0) < 1e-12);

    const double row1[] = { 9, 2, 7, 4 };
    assert(dyn_mx_linear_sum_assignment(row1, 1, 4, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 1 && ri[0] == 0 && ci[0] == 1 && fabs(total - 2.0) < 1e-12);
    assert(dyn_mx_linear_sum_assignment(row1, 4, 1, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 1 && ri[0] == 0 && ci[0] == 0 && fabs(total - 9.0) < 1e-12);

    const double c3[] = { 4, 1, 3, 2, 0, 5, 3, 2, 2 };
    assert(dyn_mx_linear_sum_assignment(c3, 3, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && ri[0] == 0 && ci[0] == 1 && ri[1] == 1 && ci[1] == 0 && ri[2] == 2 && ci[2] == 2);
    assert(fabs(total - 5.0) < 1e-12);
    assert(dyn_mx_linear_sum_assignment(c3, 3, 3, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && fabs(total - 11.0) < 1e-12);

    const double tall[] = { 10, 1, 2, 10, 10, 10 };
    assert(dyn_mx_linear_sum_assignment(tall, 3, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && ri[0] == 0 && ci[0] == 1 && ri[1] == 1 && ci[1] == 0 && fabs(total - 3.0) < 1e-12);

    const double eq[] = { 5, 5, 5, 5, 5, 5, 5, 5, 5 };
    assert(dyn_mx_linear_sum_assignment(eq, 3, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && fabs(total - 15.0) < 1e-12);

    const double inf_ok[] = { HUGE_VAL, 2, 3, HUGE_VAL };
    assert(dyn_mx_linear_sum_assignment(inf_ok, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && ci[0] == 1 && ci[1] == 0 && fabs(total - 5.0) < 1e-12);

    const double inf_bad[] = { HUGE_VAL, HUGE_VAL, 1, 2 };
    assert(dyn_mx_linear_sum_assignment(inf_bad, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINFEAS);

    const double inf_rect_bad[] = { HUGE_VAL, HUGE_VAL, HUGE_VAL, 1, 2, 3 };
    assert(dyn_mx_linear_sum_assignment(inf_rect_bad, 2, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINFEAS);

    const double max_inf_ok[] = { -HUGE_VAL, 7, 8, -HUGE_VAL };
    assert(dyn_mx_linear_sum_assignment(max_inf_ok, 2, 2, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && fabs(total - 15.0) < 1e-12);

    const double nan_c[] = { 1, (double)NAN, 2, 3 };
    assert(dyn_mx_linear_sum_assignment(nan_c, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINVAL);
    const double neg_inf[] = { -HUGE_VAL, 1, 2, 3 };
    assert(dyn_mx_linear_sum_assignment(neg_inf, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINVAL);
    const double pos_inf[] = { HUGE_VAL, 1, 2, 3 };
    assert(dyn_mx_linear_sum_assignment(pos_inf, 2, 2, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINVAL);

    /* Huge 1e308 / -1e308 witnesses from harsh review (HIGH #1 & #2) */
    const double w1[] = {
        1e308, 1.1e308, HUGE_VAL,
        1e308, HUGE_VAL, HUGE_VAL,
        HUGE_VAL, HUGE_VAL, -1e308
    };
    assert(dyn_mx_linear_sum_assignment(w1, 3, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && ci[0] == 1 && ci[1] == 0 && ci[2] == 2);
    assert(fabs(total - 1.1e308) < 1e295);

    const double w2[] = { 1e308, 1.1e308, 1e308, 1.5e308 };
    assert(dyn_mx_linear_sum_assignment(w2, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && ci[0] == 1 && ci[1] == 0);

    const double w3[] = {
        -1e308, 1e308, 1e308,
        -1e308, 1e308, 1e308,
        -1e308, HUGE_VAL, HUGE_VAL
    };
    assert(dyn_mx_linear_sum_assignment(w3, 3, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && ci[2] == 0 && fabs(total - 1e308) < 1e295);

    const double cancel4[] = {
        1e308, HUGE_VAL, HUGE_VAL, HUGE_VAL,
        HUGE_VAL, 1e308, HUGE_VAL, HUGE_VAL,
        HUGE_VAL, HUGE_VAL, -1e308, HUGE_VAL,
        HUGE_VAL, HUGE_VAL, HUGE_VAL, -1e308
    };
    assert(dyn_mx_linear_sum_assignment(cancel4, 4, 4, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 4 && fabs(total) < 1e295);

    /* ERANGE checks */
    assert(dyn_mx_linear_sum_assignment(one, 10000u, 10000u, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_ERANGE);
    assert(dyn_mx_linear_sum_assignment(one, (size_t)UINT32_MAX, 1u, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_ERANGE);

    /* Immediate and mid-solve stop checks */
    assert(dyn_mx_linear_sum_assignment(c3, 3, 3, 0, ri, ci, &n, &total, stop_now, NULL) == DYN_MX_EINTR);
    stop_calls = 0; stop_after = 3;
    assert(dyn_mx_linear_sum_assignment(c3, 3, 3, 0, ri, ci, &n, &total, stop_on_n, NULL) == DYN_MX_EINTR);

    /* Hall's-theorem infeasibility (no all-Inf row/col), tall infeasible, max infeasible, NULL ptrs */
    const double hall[] = { 1, HUGE_VAL, HUGE_VAL, 2, HUGE_VAL, HUGE_VAL, 3, 4, 5 };
    assert(dyn_mx_linear_sum_assignment(hall, 3, 3, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINFEAS);
    const double tall_inf[] = { HUGE_VAL, 1, HUGE_VAL, 2, HUGE_VAL, 3 };
    assert(dyn_mx_linear_sum_assignment(tall_inf, 3, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINFEAS);
    const double max_inf_bad[] = { -HUGE_VAL, -HUGE_VAL, 1, 2 };
    assert(dyn_mx_linear_sum_assignment(max_inf_bad, 2, 2, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINFEAS);
    assert(dyn_mx_linear_sum_assignment(NULL, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_EINVAL);
    assert(dyn_mx_linear_sum_assignment(c3, 2, 2, 0, NULL, ci, &n, &total, NULL, NULL) == DYN_MX_EINVAL);
    assert(dyn_mx_linear_sum_assignment(c3, 2, 2, 0, ri, NULL, &n, &total, NULL, NULL) == DYN_MX_EINVAL);

    /* Huge 1e308 / -1e308 with maximize=1, transposed, and mixed 1e150/1e-200 */
    const double wmax[] = { -1e308, -1.1e308, -HUGE_VAL, -1e308, -HUGE_VAL, -HUGE_VAL, -HUGE_VAL, -HUGE_VAL, 1e308 };
    assert(dyn_mx_linear_sum_assignment(wmax, 3, 3, 1, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 3 && ci[0] == 1 && ci[1] == 0 && ci[2] == 2 && fabs(total - (-1.1e308)) < 1e295);
    const double wtall[] = { 1e308, 1e308, 1.1e308, 1.5e308, HUGE_VAL, HUGE_VAL };
    assert(dyn_mx_linear_sum_assignment(wtall, 3, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && ri[0] == 0 && ri[1] == 1 && ci[0] == 1 && ci[1] == 0);
    const double wmix[] = { 1e150, 1e-200, 1e-200, 1e150 };
    assert(dyn_mx_linear_sum_assignment(wmix, 2, 2, 0, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
    assert(n == 2 && ci[0] == 1 && ci[1] == 0);

    /* Mid-augment stop on wide nc >= 4096 */
    double* wide4k = (double*)calloc(4096u * 2u, sizeof(double));
    assert(wide4k);
    stop_calls = 0; stop_after = 3;
    assert(dyn_mx_linear_sum_assignment(wide4k, 2u, 4096u, 0, ri, ci, &n, &total, stop_on_n, NULL) == DYN_MX_EINTR);
    free(wide4k);

    /* Brute-force verify random 4x6, 6x4 (transposed!), and 5x5 for min and max across 5 seeds */
    double buf[25];
    for (uint32_t seed = 1u; seed <= 5u; seed++) {
        uint32_t s = seed * 2654435761u;
        for (int i = 0; i < 25; i++) {
            s = s * 1664525u + 1013904223u;
            buf[i] = (double)(s % 1000u) - 500.0;
        }
        for (int mx = 0; mx <= 1; mx++) {
            double best = mx ? -HUGE_VAL : HUGE_VAL;
            brute_rect_min(buf, 5, 5, mx, 0, 0, 0.0, &best);
            assert(dyn_mx_linear_sum_assignment(buf, 5, 5, mx, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
            assert(n == 5 && fabs(total - best) < 1e-12);

            best = mx ? -HUGE_VAL : HUGE_VAL;
            brute_rect_min(buf, 4, 6, mx, 0, 0, 0.0, &best);
            assert(dyn_mx_linear_sum_assignment(buf, 4, 6, mx, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
            assert(n == 4 && fabs(total - best) < 1e-12);

            double tbuf[24];
            for (size_t r = 0; r < 6; r++)
                for (size_t c = 0; c < 4; c++)
                    tbuf[r * 4 + c] = buf[c * 6 + r];
            assert(dyn_mx_linear_sum_assignment(tbuf, 6, 4, mx, ri, ci, &n, &total, NULL, NULL) == DYN_MX_OK);
            assert(n == 4 && fabs(total - best) < 1e-12);
            for (size_t i = 1; i < n; i++) assert(ri[i - 1] < ri[i]);
        }
    }

    puts("test_mathxk_assign: OK");
    return 0;
}
