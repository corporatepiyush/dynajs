// covers: c:src/core/urlrec/urlrec-parse.c c:src/core/urlrec/urlrec-serialize.c -- libc allocation failure inside dyn_url_parse
// Every libc allocation of each parse fails in turn (tools/fault-interpose.c, loaded by the ctest recipe through DYLD_INSERT_LIBRARIES /
// LD_PRELOAD): the parse must report failure or finish, never crash, and after dyn_url_free of the result the number of live blocks must
// be what a successful parse leaves, i.e. no failure path leaks. Relative references against a base with a query exercise the path that
// builds the path in a string buffer and then copies the base's query: a failed copy used to return without freeing the buffer.
// Mutant: that dyn_sb_free(&out) removed (src/core/urlrec/urlrec-parse.c, "OOM path") leaves one live block - red.
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cutils.h"
#include "dyn-idna.h"
#include "dyn-urlrec.h"

typedef void (*configure_fn)(unsigned long long, unsigned long long, unsigned, int);
typedef void (*disarm_fn)(void);
typedef void (*stats_fn)(unsigned long long*, unsigned long long*, long long*);
static configure_fn fi_configure;
static disarm_fn fi_disarm;
static stats_fn fi_stats;
static int fails, checks;

#define CHECK(c, ...)                                   \
    do {                                                \
        checks++;                                       \
        if (!(c)) {                                     \
            fails++;                                    \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                        \
            printf("\n");                               \
        }                                               \
    } while (0)

static dyn_url_t* new_url(void)
{
    dyn_url_t* u = calloc(1, sizeof *u);
    if (!u)
        abort();
    return u;
}

static int parse_into(dyn_url_t* u, const char* s, const dyn_url_t* base)
{
    return dyn_url_parse(u, s, strlen(s), base);
}

static const struct {
    const char* rel;
    const char* base;
} CASES[] = {
    { "", "http://h/p?q" },
    { "", "http://h/a/b/c?q#f" },
    { "#frag", "http://h/p?q" },
    { "?z", "http://h/p?q" },
    { "x/../y", "http://h/a/b?q#f" },
    { "../c", "http://h/a/b/" },
    { "//o.example/x", "http://h/p?q" },
    { "/abs?k=v#g", "https://u:p@h:8443/p?q" },
    { "", "file:///a/b?q" },
    { "c|/x", "file:///d:/a" },
    { "http://u:p@H.Example:81/a%20b?x#y", NULL },
    { "https://[::1]:80/a/./b/../c", NULL },
    { "ws://münchen.de/ü?ä#ö", NULL },
    { "mailto:ab?subject=a b", NULL },
    { "file:///C|/dir/f.txt", NULL },
    { "file://c|/x/../y", NULL },
    { "file://C:/a/b?q#f", NULL },
    { "file://c|", NULL },
    { "/x/../y", "file:///c:/a/b" },
    { "/D:/z", "file:///c:/a/b" },
    { "..", "file:///c:/a" },
    { "c:", "file:///c:/a/b" },
    { "\\a\\..\\b?x", "http://h/p?q" },
    { "http:\\\\h\\a\\..\\b#f", NULL },
    { "http://h/" "0123456789012345678901234567890123456789012345678901234567890123456789/../y/z", NULL },
};

static void one(const char* rel, const char* base_s)
{
    dyn_url_t *base = NULL, *u;
    int rc, brc = 0, swallowed = 0;
    unsigned long long calls = 0, inj = 0, n;
    long long live = 0, want;
    fi_disarm();
    if (base_s) {
        base = new_url();
        brc = parse_into(base, base_s, NULL);
        CHECK(brc == 0, "base %s must parse", base_s);
    }
    u = new_url();
    rc = parse_into(u, rel, base);
    dyn_url_free(u);
    u = new_url();
    fi_configure(0, 0, 0, 0);
    rc = parse_into(u, rel, base);
    dyn_url_free(u);
    fi_stats(&calls, &inj, &want);
    fi_disarm();
    CHECK(rc == 0, "'%s' against '%s' parses without faults", rel, base_s ? base_s : "(none)");
    CHECK(calls > 0, "'%s': the parse makes libc allocations (%llu)", rel, calls);
    for (n = 1; n <= calls; n++) {
        u = new_url();
        fi_configure(n, 0, 0, 0);
        rc = parse_into(u, rel, base);
        dyn_url_free(u);
        fi_stats(NULL, &inj, &live);
        fi_disarm();
        CHECK(inj == 1, "'%s' n=%llu: the fault fired (%llu)", rel, n, inj);
        CHECK(live == want, "'%s' against '%s' n=%llu: live blocks %lld after free, a clean parse leaves %lld (leak on the failure path)", rel,
            base_s ? base_s : "(none)", n, live, want);
        CHECK(rc != 0, "'%s' against '%s' n=%llu: parse reported success although an allocation failed (silent truncation)", rel, base_s ? base_s : "(none)", n);
        if (rc == 0)
            swallowed++;
    }
    printf("case '%s' / '%s': %llu allocations, %d swallowed\n", rel, base_s ? base_s : "(none)", calls, swallowed);
    if (base)
        dyn_url_free(base);
}

int main(void)
{
    size_t i;
    fi_configure = (configure_fn)dlsym(RTLD_DEFAULT, "dyn_fault_configure");
    fi_disarm = (disarm_fn)dlsym(RTLD_DEFAULT, "dyn_fault_disarm");
    fi_stats = (stats_fn)dlsym(RTLD_DEFAULT, "dyn_fault_stats");
    if (!fi_configure || !fi_disarm || !fi_stats) {
        printf("SKIP ALL-SKIP: the fault interposer is not loaded (tools/fault-interpose.sh, DYLD_INSERT_LIBRARIES or LD_PRELOAD)\n");
        return 0;
    }
    for (i = 0; i < sizeof CASES / sizeof CASES[0]; i++)
        one(CASES[i].rel, CASES[i].base);
    printf("test_urlrec_alloc_fault: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}
