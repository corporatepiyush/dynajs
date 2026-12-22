// covers: c:src/dyna-cli.c -- the .qbc directory and each entry must belong to the effective user
// A test cannot chown without root, so geteuid is replaced inside an included copy of the CLI: the same files that are
// used as the current user must be refused as another one.
// Mutants (red): drop the st_uid comparison in bytecode_cache_dir, or the one in bytecode_cache_load.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

static uid_t euid_shift;

static uid_t test_geteuid(void)
{
    return geteuid() + euid_shift;
}

int dynajs_cli_main(int argc, char** argv);

#define geteuid test_geteuid
#define main dynajs_cli_main
#include "dyna-cli.c"
#undef main

static int failures;

static void check(int ok, const char* what)
{
    if (!ok) {
        fprintf(stderr, "FAIL: %s\n", what);
        failures++;
    }
}

static int loads(JSContext* ctx, const char* path, const uint8_t* sha)
{
    JSValue obj = JS_UNDEFINED;
    int ret = bytecode_cache_load(ctx, path, sha, &obj);
    JS_FreeValue(ctx, obj);
    return ret;
}

int main(void)
{
    static const char src[] = "1 + 1";
    char cwd[PATH_MAX], base[PATH_MAX], dir[PATH_MAX], path[PATH_MAX], sub[PATH_MAX];
    uint8_t sha[QBC_DIGEST];
    JSRuntime* rt;
    JSContext* ctx;
    JSValue fn;
    uint8_t* blob;
    size_t len = 0;

    if (!getcwd(cwd, sizeof(cwd)))
        return 1;
    snprintf(base, sizeof(base), "%s/.obj/qbc-trust-XXXXXX", cwd);
    if (!mkdtemp(base) || setenv("XDG_CACHE_HOME", base, 1))
        return 1;

    euid_shift = 1;
    check(bytecode_cache_dir(dir, sizeof(dir)) < 0, "a cache directory of another user is refused");
    euid_shift = 0;
    check(bytecode_cache_dir(dir, sizeof(dir)) == 0, "the user's own directory is used");

    rt = JS_NewRuntime();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!ctx)
        return 1;
    fn = JS_Eval(ctx, src, sizeof(src) - 1, "a.js", JS_EVAL_FLAG_COMPILE_ONLY);
    blob = JS_IsException(fn) ? NULL : JS_WriteObject(ctx, &len, fn, JS_WRITE_OBJ_BYTECODE);
    JS_FreeValue(ctx, fn);
    if (!blob)
        return 1;
    dyn_sha256((const uint8_t*)src, sizeof(src) - 1, sha);
    snprintf(path, sizeof(path), "%s/%064x.qbc", dir, 1);
    bytecode_cache_store(path, sha, blob, len);
    js_free(ctx, blob);

    check(loads(ctx, path, sha) == 1, "the user's own entry loads");
    euid_shift = 1;
    check(loads(ctx, path, sha) == 0, "an entry of another user is not read");
    euid_shift = 0;

    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    unlink(path);
    rmdir(dir);
    snprintf(sub, sizeof(sub), "%s/dynajs", base);
    rmdir(sub);
    rmdir(base);
    if (!failures)
        puts("test_cli_qbc_trust: ok");
    return failures != 0;
}
