#include "tf-int.h"

static int tf_same(const dyn_sb_t* a, const dyn_sb_t* b)
{
    return a->n == b->n && (!a->n || !memcmp(a->p, b->p, a->n));
}

static void tf_take(dyn_sb_t* dst, dyn_sb_t* src)
{
    free(dst->p);
    *dst = *src;
    dyn_sb_init(src);
}

static void tf_swap(dyn_sb_t* a, dyn_sb_t* b)
{
    dyn_sb_t t = *a;
    *a = *b;
    *b = t;
}

static dyn_sb_t* tf_reuse(dyn_sb_t* s)
{
    if (!s->p || s->oom || s->n > (1u << 16)) {
        dyn_sb_free(s);
        dyn_sb_init(s);
    }
    s->n = 0;
    return s;
}

static void tf_put(dyn_sb_t* out, const dyn_sb_t* s)
{
    dyn_sb_put(out, s->p, s->n);
}

static void tf_osc_progress(dyn_sb_t* out, int state, int pct)
{
    char b[32];
    ptrdiff_t n = ansi_progress(b, sizeof b, state, pct);
    if (n > 0 && (size_t)n <= sizeof b)
        dyn_sb_put(out, b, (size_t)n);
}

static void tf_draw(dyn_sb_t* out, const dyn_sb_t* line, const char* tail)
{
    dyn_sb_putc(out, '\r');
    tf_put(out, line);
    dyn_sb_puts(out, "\033[K");
    dyn_sb_puts(out, tail);
}

static uint64_t tf_since(uint64_t now, uint64_t then)
{
    return now > then ? now - then : 0;
}

int tf_progress_init(tf_progress_t* p, const char* label, size_t n, uint64_t now)
{
    if (!(p->total > 0) || p->total > 1e15 || p->cells > TF_BAR_MAX || p->mode > TF_MODE_A11Y)
        return TF_E_INVAL;
    p->value = 0;
    p->t0 = p->last_emit = now;
    p->done = p->started = p->lost = 0;
    p->last_pct = -1;
    dyn_sb_init(&p->label);
    dyn_sb_init(&p->last);
    dyn_sb_init(&p->scratch);
    return n ? tf_line_clean(&p->label, label, n) : 0;
}

void tf_progress_free(tf_progress_t* p)
{
    dyn_sb_free(&p->label);
    dyn_sb_free(&p->last);
    dyn_sb_free(&p->scratch);
}

void tf_progress_lost(tf_progress_t* p)
{
    p->lost = 1;
    p->done = 0;
    p->last_pct = -1;
}

static int tf_pct(const tf_progress_t* p)
{
    return p->value >= p->total ? 100 : (int)(p->value * 100.0 / p->total);
}

static void tf_bar_line(const tf_progress_t* p, uint64_t now, dyn_sb_t* line)
{
    char num[128], eta[32];
    int pct = tf_pct(p);
    if (p->mode == TF_MODE_A11Y) {
        if (p->label.n) {
            tf_put(line, &p->label);
            dyn_sb_puts(line, ": ");
        }
        (void)snprintf(num, sizeof num, "%d%% (%g/%g)", pct, p->value, p->total);
        dyn_sb_puts(line, num);
    } else {
        uint32_t filled = p->value >= p->total ? p->cells : (uint32_t)(p->value / p->total * p->cells);
        double left = -1;
        if (p->label.n) {
            tf_put(line, &p->label);
            dyn_sb_putc(line, ' ');
        }
        dyn_sb_putc(line, '[');
        tf_repeat(line, p->unicode ? "█" : "#", filled);
        tf_repeat(line, p->unicode ? "░" : "-", p->cells - filled);
        if (p->value > 0)
            left = (double)tf_since(now, p->t0) / 1000.0 * (p->total - p->value) / p->value;
        if (left >= 0 && left < 1e12)
            (void)snprintf(eta, sizeof eta, "%llds", (long long)left);
        else
            (void)snprintf(eta, sizeof eta, "?");
        (void)snprintf(num, sizeof num, "] %d%% %g/%g ETA %s", pct, p->value, p->total, eta);
        dyn_sb_puts(line, num);
    }
}

int tf_progress_update(tf_progress_t* p, double value, uint64_t now, dyn_sb_t* out)
{
    dyn_sb_t* line = tf_reuse(&p->scratch);
    int final, rc;
    if (p->done || !(value >= 0) || value > p->total)
        return TF_E_INVAL;
    p->value = value;
    final = value >= p->total;
    if (p->mode == TF_MODE_NATIVE) {
        int pct = tf_pct(p);
        if (pct != p->last_pct)
            tf_osc_progress(out, 1, pct);
        p->last_pct = pct;
        if (final)
            tf_osc_progress(out, 0, 0);
    } else if (p->mode == TF_MODE_TEXT) {
        tf_bar_line(p, now, line);
        if (!line->oom && (!p->started || p->lost || !tf_same(line, &p->last))) {
            tf_draw(out, line, final ? "\n" : "");
            tf_swap(&p->last, line);
        } else if (final)
            dyn_sb_putc(out, '\n');
    } else if (!p->started || p->lost || final || tf_since(now, p->last_emit) >= p->interval) {
        tf_bar_line(p, now, line);
        if (!line->oom && (!p->started || p->lost || !tf_same(line, &p->last))) {
            tf_put(out, line);
            dyn_sb_putc(out, '\n');
            p->last_emit = now;
            tf_swap(&p->last, line);
        }
    }
    rc = line->oom ? TF_E_NOMEM : tf_ok(out);
    if (!rc) {
        p->started = 1;
        p->lost = 0;
        p->done = (uint8_t)final;
    }
    return rc;
}

int tf_progress_done(tf_progress_t* p, uint64_t now, dyn_sb_t* out)
{
    dyn_sb_t line;
    int rc;
    if (p->done)
        return 0;
    dyn_sb_init(&line);
    if (p->started) {
        if (p->mode == TF_MODE_NATIVE)
            tf_osc_progress(out, 0, 0);
        else if (p->mode == TF_MODE_TEXT) {
            if (p->lost) {
                tf_bar_line(p, now, &line);
                if (!line.oom)
                    tf_draw(out, &line, "\n");
            } else
                dyn_sb_putc(out, '\n');
        } else {
            tf_bar_line(p, now, &line);
            if (!line.oom && (p->lost || !tf_same(&line, &p->last))) {
                tf_put(out, &line);
                dyn_sb_putc(out, '\n');
            }
        }
    }
    rc = line.oom ? TF_E_NOMEM : tf_ok(out);
    dyn_sb_free(&line);
    if (!rc) {
        p->done = 1;
        p->lost = 0;
    }
    return rc;
}

int tf_spin_init(tf_spin_t* s, const char* text, size_t n)
{
    s->state = TF_SPIN_NEW;
    s->frame = 0;
    s->t0 = s->last_emit = s->prev_emit = 0;
    s->prev = TF_SPIN_NEW;
    dyn_sb_init(&s->text);
    return n ? tf_line_clean(&s->text, text, n) : 0;
}

void tf_spin_free(tf_spin_t* s)
{
    dyn_sb_free(&s->text);
}

static void tf_spin_mark(tf_spin_t* s)
{
    s->prev = s->state;
    s->prev_emit = s->last_emit;
}

void tf_spin_lost(tf_spin_t* s)
{
    s->state = s->prev;
    s->last_emit = s->prev_emit;
}

static void tf_spin_line(const tf_spin_t* s, dyn_sb_t* out)
{
    static const char frames[] = "|/-\\";
    dyn_sb_putc(out, '\r');
    dyn_sb_putc(out, frames[s->frame & 3]);
    dyn_sb_putc(out, ' ');
    tf_put(out, &s->text);
    dyn_sb_puts(out, "\033[K");
}

static void tf_spin_words(const tf_spin_t* s, dyn_sb_t* out)
{
    if (s->text.n)
        tf_put(out, &s->text);
    else
        dyn_sb_puts(out, "working");
}

int tf_spin_start(tf_spin_t* s, uint64_t now, dyn_sb_t* out)
{
    if (s->state != TF_SPIN_NEW)
        return TF_E_INVAL;
    tf_spin_mark(s);
    s->t0 = s->last_emit = now;
    s->frame = 0;
    if (s->mode == TF_MODE_NATIVE)
        tf_osc_progress(out, 3, 0);
    else if (s->mode == TF_MODE_A11Y) {
        tf_spin_words(s, out);
        dyn_sb_putc(out, '\n');
    } else
        tf_spin_line(s, out);
    s->state = TF_SPIN_ON;
    return tf_ok(out);
}

int tf_spin_tick(tf_spin_t* s, uint64_t now, dyn_sb_t* out)
{
    if (s->state != TF_SPIN_ON)
        return TF_E_INVAL;
    tf_spin_mark(s);
    if (s->mode == TF_MODE_TEXT) {
        s->frame = (s->frame + 1) & 3;
        tf_spin_line(s, out);
    } else if (s->mode == TF_MODE_A11Y && tf_since(now, s->last_emit) >= s->interval) {
        char sec[64];
        tf_spin_words(s, out);
        (void)snprintf(sec, sizeof sec, ": still working (%llus)\n", (unsigned long long)(tf_since(now, s->t0) / 1000));
        dyn_sb_puts(out, sec);
        s->last_emit = now;
    }
    return tf_ok(out);
}

int tf_spin_stop(tf_spin_t* s, const char* text, size_t n, dyn_sb_t* out)
{
    dyn_sb_t t;
    int rc = 0;
    if (s->state != TF_SPIN_ON)
        return TF_E_INVAL;
    tf_spin_mark(s);
    dyn_sb_init(&t);
    if (text)
        rc = tf_line_clean(&t, text, n);
    if (!rc) {
        if (s->mode == TF_MODE_TEXT) {
            if (text)
                tf_draw(out, &t, "\n");
            else
                dyn_sb_puts(out, "\r\033[K");
        } else {
            if (s->mode == TF_MODE_NATIVE)
                tf_osc_progress(out, 0, 0);
            if (text) {
                tf_put(out, &t);
                dyn_sb_putc(out, '\n');
            }
        }
        s->state = TF_SPIN_OFF;
        rc = tf_ok(out);
    }
    dyn_sb_free(&t);
    return rc;
}

void tf_status_free(tf_status_t* s)
{
    dyn_sb_free(&s->pending);
    dyn_sb_free(&s->last);
    dyn_sb_free(&s->scratch);
}

static int tf_status_clean(const tf_status_t* s, const char* text, size_t n, dyn_sb_t* t)
{
    int rc = tf_line_clean(t, text, n);
    if (!rc && s->width && t->n)
        t->n = tf_cut(t->p, t->n, s->width, NULL);
    return rc;
}

int tf_status_set(tf_status_t* s, const char* text, size_t n, uint64_t now, dyn_sb_t* out)
{
    dyn_sb_t* t;
    int rc;
    if (s->done)
        return TF_E_INVAL;
    t = tf_reuse(&s->scratch);
    rc = tf_status_clean(s, text, n, t);
    if (rc)
        return rc;
    if (s->mode != TF_MODE_A11Y) {
        if (!s->written || s->lost || !tf_same(t, &s->last)) {
            tf_draw(out, t, "");
            tf_swap(&s->last, t);
            s->written = 1;
            s->lost = 0;
        }
    } else if (!s->written || s->lost || (tf_since(now, s->last_emit) >= s->interval && !tf_same(t, &s->last))) {
        tf_put(out, t);
        dyn_sb_putc(out, '\n');
        s->last_emit = now;
        s->written = 1;
        s->lost = 0;
        dyn_sb_free(&s->pending);
        tf_swap(&s->last, t);
    } else
        tf_swap(&s->pending, t);
    return tf_ok(out);
}

int tf_status_done(tf_status_t* s, const char* text, size_t n, dyn_sb_t* out)
{
    dyn_sb_t t;
    dyn_sb_t* fin;
    int rc = 0, draw;
    if (s->done)
        return 0;
    dyn_sb_init(&t);
    if (text)
        rc = tf_status_clean(s, text, n, &t);
    if (rc) {
        dyn_sb_free(&t);
        return rc;
    }
    fin = text ? &t : s->pending.p ? &s->pending
                                   : NULL;
    draw = s->lost || (fin && (!s->written || !tf_same(fin, &s->last)));
    if (fin) {
        tf_take(&s->last, fin);
        dyn_sb_free(&s->pending);
    }
    if (draw) {
        s->written = 1;
        if (s->mode != TF_MODE_A11Y)
            tf_draw(out, &s->last, "\n");
        else {
            tf_put(out, &s->last);
            dyn_sb_putc(out, '\n');
        }
    } else if (s->written && s->mode != TF_MODE_A11Y)
        dyn_sb_putc(out, '\n');
    s->done = 1;
    s->lost = 0;
    dyn_sb_free(&t);
    return tf_ok(out);
}

void tf_status_lost(tf_status_t* s)
{
    s->lost = 1;
    s->done = 0;
}
