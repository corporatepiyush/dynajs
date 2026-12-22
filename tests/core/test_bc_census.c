/*
 * Bytecode reader census: every .js/.mjs file under the corpus roots that our compiler accepts must survive
 * write -> read -> write with identical bytes, as a script, as a top-level-await script and as a module
 * (every import resolves to an empty stub module, so files with imports are compiled too).
 * Reason: a false reject is silent (the .qbc cache just recompiles), so only a whole-corpus roundtrip sees it.
 * Usage: test_bc_census              roots tests, test262/harness, test262/test (an absent test262 is a counted SKIP)
 *        test_bc_census PATH...      census of the given files or directories (no minimum count)
 * CENSUS_JOBS=N sets the worker processes (default: online CPUs, at most 16).
 */
#include "dynajs.h"

#include <dirent.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_JOBS 16
#define PATH_ROOM 1024
#define TESTS_FLOOR 2000

typedef struct {
    atomic_long next, files, skipped_files, variants, rejected, unstable, unwritable, unreadable;
    char current[MAX_JOBS][PATH_ROOM];
} Shared;

static char** paths;
static size_t path_count, path_room;

static void add_path(const char* p)
{
    if (path_count == path_room) {
        path_room = path_room ? path_room * 2 : 4096;
        paths = realloc(paths, path_room * sizeof(*paths));
        if (!paths)
            exit(2);
    }
    paths[path_count] = strdup(p);
    if (!paths[path_count++])
        exit(2);
}

static int has_js_suffix(const char* p)
{
    size_t n = strlen(p);
    return (n > 3 && !strcmp(p + n - 3, ".js")) || (n > 4 && !strcmp(p + n - 4, ".mjs"));
}

static void walk(const char* p, int top)
{
    struct stat st;
    DIR* d;
    struct dirent* e;
    char child[PATH_ROOM];

    if (lstat(p, &st))
        return;
    if (S_ISREG(st.st_mode)) {
        if (top || has_js_suffix(p))
            add_path(p);
        return;
    }
    if (!S_ISDIR(st.st_mode))
        return;
    d = opendir(p);
    if (!d)
        return;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.')
            continue;
        if ((size_t)snprintf(child, sizeof(child), "%s/%s", p, e->d_name) >= sizeof(child))
            continue;
        walk(child, 0);
    }
    closedir(d);
}

static int cmp_path(const void* a, const void* b)
{
    return strcmp(*(char* const*)a, *(char* const*)b);
}

static char* slurp(const char* path, size_t* len)
{
    FILE* f = fopen(path, "rb");
    char* s = NULL;
    long n;

    if (!f)
        return NULL;
    if (!fseek(f, 0, SEEK_END) && (n = ftell(f)) >= 0 && !fseek(f, 0, SEEK_SET)) {
        s = malloc((size_t)n + 1);
        if (s && fread(s, 1, (size_t)n, f) != (size_t)n) {
            free(s);
            s = NULL;
        }
        if (s) {
            s[n] = 0;
            *len = (size_t)n;
        }
    }
    fclose(f);
    return s;
}

static JSModuleDef* stub_module(JSContext* ctx, const char* name, void* opaque)
{
    JSValue v = JS_Eval(ctx, "", 0, name, JS_EVAL_TYPE_MODULE | JS_EVAL_FLAG_COMPILE_ONLY);
    JSModuleDef* m;

    (void)opaque;
    if (JS_IsException(v))
        return NULL;
    m = JS_VALUE_GET_PTR(v);
    JS_FreeValue(ctx, v);
    return m;
}

static const struct {
    const char* name;
    int flags;
} MODES[] = {
    { "script", JS_EVAL_TYPE_GLOBAL },
    { "async script", JS_EVAL_TYPE_GLOBAL | JS_EVAL_FLAG_ASYNC },
    { "module", JS_EVAL_TYPE_MODULE },
};

static int roundtrip(Shared* sh, const char* path, const char* src, size_t len, int mode)
{
    JSRuntime* rt = JS_NewRuntime();
    JSContext* ctx = rt ? JS_NewContext(rt) : NULL;
    JSValue obj, back;
    uint8_t *bc = NULL, *again = NULL;
    size_t bc_len = 0, again_len = 0;
    int compiled = 0;

    if (!ctx) {
        fprintf(stderr, "census: no runtime\n");
        exit(2);
    }
    JS_SetModuleLoaderFunc(rt, NULL, stub_module, NULL);
    obj = JS_Eval(ctx, src, len, path, MODES[mode].flags | JS_EVAL_FLAG_COMPILE_ONLY);
    if (JS_IsException(obj)) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        goto out;
    }
    compiled = 1;
    atomic_fetch_add(&sh->variants, 1);
    bc = JS_WriteObject(ctx, &bc_len, obj, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, obj);
    if (!bc) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        atomic_fetch_add(&sh->unwritable, 1);
        printf("FAIL: cannot write %s (%s)\n", path, MODES[mode].name);
        goto out;
    }
    back = JS_ReadObject(ctx, bc, bc_len, JS_READ_OBJ_BYTECODE);
    if (JS_IsException(back)) {
        JSValue e = JS_GetException(ctx);
        const char* m = JS_ToCString(ctx, e);
        if (!m)
            JS_FreeValue(ctx, JS_GetException(ctx));
        atomic_fetch_add(&sh->rejected, 1);
        printf("FAIL: FALSE REJECT %s (%s): %s\n", path, MODES[mode].name, m ? m : "?");
        if (m)
            JS_FreeCString(ctx, m);
        JS_FreeValue(ctx, e);
        goto out;
    }
    again = JS_WriteObject(ctx, &again_len, back, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, back);
    if (!again) {
        JS_FreeValue(ctx, JS_GetException(ctx));
        atomic_fetch_add(&sh->unwritable, 1);
        printf("FAIL: cannot rewrite %s (%s)\n", path, MODES[mode].name);
    } else if (again_len != bc_len || memcmp(again, bc, bc_len)) {
        atomic_fetch_add(&sh->unstable, 1);
        printf("FAIL: rewrite differs %s (%s): %zu -> %zu bytes\n", path, MODES[mode].name, bc_len, again_len);
    }
out:
    js_free(ctx, bc);
    js_free(ctx, again);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return compiled;
}

static void worker(Shared* sh, int slot)
{
    for (;;) {
        long i = atomic_fetch_add(&sh->next, 1);
        char* src;
        size_t len = 0;
        int mode, compiled = 0;

        if (i >= (long)path_count)
            break;
        snprintf(sh->current[slot], PATH_ROOM, "%s", paths[i]);
        src = slurp(paths[i], &len);
        if (!src) {
            atomic_fetch_add(&sh->unreadable, 1);
            printf("FAIL: cannot read %s\n", paths[i]);
            continue;
        }
        for (mode = 0; mode < (int)(sizeof(MODES) / sizeof(MODES[0])); mode++)
            compiled += roundtrip(sh, paths[i], src, len, mode);
        free(src);
        atomic_fetch_add(compiled ? &sh->files : &sh->skipped_files, 1);
        fflush(stdout);
    }
}

static int census(const char* label, long floor_files)
{
    Shared* sh;
    pid_t pids[MAX_JOBS];
    const char* env = getenv("CENSUS_JOBS");
    long jobs = env ? atol(env) : sysconf(_SC_NPROCESSORS_ONLN);
    int i, bad = 0;

    if (jobs < 1)
        jobs = 1;
    if (jobs > MAX_JOBS)
        jobs = MAX_JOBS;
    qsort(paths, path_count, sizeof(*paths), cmp_path);
    sh = mmap(NULL, sizeof(*sh), PROT_READ | PROT_WRITE, MAP_SHARED | MAP_ANON, -1, 0);
    if (sh == MAP_FAILED)
        return 1;
    fflush(stdout);
    for (i = 0; i < jobs; i++) {
        pids[i] = fork();
        if (pids[i] < 0)
            exit(2);
        if (!pids[i]) {
            worker(sh, i);
            fflush(stdout);
            _exit(0);
        }
    }
    for (i = 0; i < jobs; i++) {
        int status = 0;
        if (waitpid(pids[i], &status, 0) != pids[i] || !WIFEXITED(status) || WEXITSTATUS(status)) {
            printf("FAIL: census worker died (status 0x%x) on %s\n", status, sh->current[i]);
            bad = 1;
        }
    }
    printf("census %s: %zu files, %ld compiled and roundtripped, %ld uncompilable, %ld compiled variants, "
           "%ld falsely rejected, %ld unstable rewrites, %ld unwritable, %ld unreadable\n",
        label, path_count, atomic_load(&sh->files), atomic_load(&sh->skipped_files), atomic_load(&sh->variants),
        atomic_load(&sh->rejected), atomic_load(&sh->unstable), atomic_load(&sh->unwritable), atomic_load(&sh->unreadable));
    if (atomic_load(&sh->rejected) || atomic_load(&sh->unstable) || atomic_load(&sh->unwritable) || atomic_load(&sh->unreadable))
        bad = 1;
    if (atomic_load(&sh->files) < floor_files) {
        printf("FAIL: census %s roundtripped fewer than %ld files\n", label, floor_files);
        bad = 1;
    }
    munmap(sh, sizeof(*sh));
    while (path_count)
        free(paths[--path_count]);
    return bad;
}

int main(int argc, char** argv)
{
    int i, bad = 0;
    struct stat st;

    if (argc > 1) {
        for (i = 1; i < argc; i++)
            walk(argv[i], 1);
        bad = census("arguments", 0);
        free(paths);
        return bad;
    }
    walk("tests", 0);
    bad |= census("tests", TESTS_FLOOR);
    if (stat("test262/harness", &st) || stat("test262/test", &st)) {
        printf("SKIP: census of test262: test262/harness or test262/test is absent\n");
    } else {
        walk("test262/harness", 0);
        walk("test262/test", 0);
        bad |= census("test262", 20000);
    }
    free(paths);
    printf("test_bc_census: %s\n", bad ? "FAIL" : "PASS");
    return bad;
}
