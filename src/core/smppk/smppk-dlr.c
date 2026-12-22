#include "../dyn-smppk.h"

#include <string.h>

static const char* const keys[] = { "id:", "sub:", "dlvrd:", "submit date:", "done date:", "stat:", "err:", "text:" };
#define NKEYS 8

static int ci_eq(const char* a, const char* b, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        char x = a[i], y = b[i];
        if (x >= 'A' && x <= 'Z')
            x = (char)(x + 32);
        if (x != y)
            return 0;
    }
    return 1;
}

static int key_at(const char* s, size_t n, size_t i)
{
    int k;
    if (i > 0 && s[i - 1] != ' ')
        return -1;
    for (k = 0; k < NKEYS; k++) {
        size_t l = strlen(keys[k]);
        if (n - i >= l && ci_eq(s + i, keys[k], l))
            return k;
    }
    return -1;
}

int smppk_dlr_parse(const char* s, size_t n, smppk_dlr_t* d)
{
    size_t ks[NKEYS], vs[NKEYS], ve[NKEYS], i;
    int seen[NKEYS], order[NKEYS], no = 0, k, j;
    memset(d, 0, sizeof *d);
    memset(seen, 0, sizeof seen);
    for (i = 0; i < n;) {
        k = key_at(s, n, i);
        if (k < 0 || seen[k]) {
            i++;
            continue;
        }
        seen[k] = 1;
        ks[k] = i;
        vs[k] = i + strlen(keys[k]);
        order[no++] = k;
        i = vs[k];
        if (k == 7)
            break;
    }
    for (j = 0; j < no; j++)
        ve[order[j]] = j + 1 < no ? ks[order[j + 1]] : n;
    if (!seen[0] || !seen[5])
        return 0;
    for (k = 0; k < NKEYS; k++) {
        size_t a, b;
        const char** p;
        uint32_t* l;
        if (!seen[k])
            continue;
        a = vs[k];
        b = ve[k];
        if (k != 7) {
            while (b > a && s[b - 1] == 0x20)
                b--;
            while (a < b && s[a] == 0x20)
                a++;
        }
        switch (k) {
        case 0: p = &d->id; l = &d->id_n; break;
        case 1: p = &d->sub; l = &d->sub_n; break;
        case 2: p = &d->dlvrd; l = &d->dlvrd_n; break;
        case 3: p = &d->submit_date; l = &d->submit_date_n; break;
        case 4: p = &d->done_date; l = &d->done_date_n; break;
        case 5: p = &d->stat; l = &d->stat_n; break;
        case 6: p = &d->err; l = &d->err_n; break;
        default: p = &d->text; l = &d->text_n; break;
        }
        *p = s + a;
        *l = (uint32_t)(b - a);
    }
    return 1;
}

void smppk_dlr_format(dyn_sb_t* out, const char* id, const char* sub, const char* dlvrd, const char* submit_date, const char* done_date, const char* stat, const char* err, const char* text)
{
    dyn_sb_puts(out, "id:");
    dyn_sb_puts(out, id);
    dyn_sb_puts(out, " sub:");
    dyn_sb_puts(out, sub);
    dyn_sb_puts(out, " dlvrd:");
    dyn_sb_puts(out, dlvrd);
    dyn_sb_puts(out, " submit date:");
    dyn_sb_puts(out, submit_date);
    dyn_sb_puts(out, " done date:");
    dyn_sb_puts(out, done_date);
    dyn_sb_puts(out, " stat:");
    dyn_sb_puts(out, stat);
    dyn_sb_puts(out, " err:");
    dyn_sb_puts(out, err);
    dyn_sb_puts(out, " text:");
    dyn_sb_puts(out, text);
}

const char* smppk_state_name(unsigned state)
{
    static const char* const n[] = { "SCHEDULED", "ENROUTE", "DELIVRD", "EXPIRED", "DELETED", "UNDELIV", "ACCEPTD", "UNKNOWN", "REJECTD", "SKIPPED" };
    return state < sizeof n / sizeof n[0] ? n[state] : NULL;
}
