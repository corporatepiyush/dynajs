// covers: c:src/dyna-nat.c -- no OpenSSL atexit cleanup: pool workers may still be inside OpenSSL when the process exits.
// OpenSSL runs OPENSSL_atexit handlers only from OPENSSL_cleanup, and runs that from atexit unless the FIRST init asked
// for NO_ATEXIT. A forked control makes an implicit first init and must see the handler; the parent registers the native
// modules as the CLI does, then uses TLS and an ML-DSA keygen, and its exit must run no cleanup.
// Mutant: drop the OPENSSL_INIT_NO_ATEXIT init in js_nat_init_all and the parent's handler runs.
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <unistd.h>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/ssl.h>

#include "dyna-nat.h"
#include "dynajs.h"

static void control_cleanup_ran(void)
{
    _exit(7);
}

static void cleanup_ran(void)
{
    static const char msg[] = "FAIL: OpenSSL registered an atexit cleanup\n";
    (void)!write(2, msg, sizeof(msg) - 1);
    _exit(1);
}

static int use_openssl(void)
{
    SSL_CTX* s = SSL_CTX_new(TLS_client_method());
    EVP_PKEY* k = EVP_PKEY_Q_keygen(NULL, NULL, "ML-DSA-65");
    int ok = s != NULL && k != NULL;
    EVP_PKEY_free(k);
    SSL_CTX_free(s);
    return ok;
}

int main(void)
{
    JSRuntime* rt;
    JSContext* ctx;
    int status = 0;
    pid_t pid = fork();

    if (pid < 0)
        return 1;
    if (pid == 0) {
        if (!use_openssl() || !OPENSSL_atexit(control_cleanup_ran))
            _exit(2);
        exit(0);
    }
    if (waitpid(pid, &status, 0) != pid || !WIFEXITED(status) || WEXITSTATUS(status) != 7) {
        fprintf(stderr, "FAIL: control: an implicit init did not run the atexit cleanup (status %d)\n", status);
        return 1;
    }
    rt = JS_NewRuntime();
    ctx = rt ? JS_NewContext(rt) : NULL;
    if (!ctx || js_nat_init_all(ctx) < 0) {
        fprintf(stderr, "FAIL: cannot set up the native modules\n");
        return 1;
    }
    if (!OPENSSL_atexit(cleanup_ran) || !use_openssl()) {
        fprintf(stderr, "FAIL: OpenSSL use failed\n");
        return 1;
    }
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    puts("test_crypto_ossl_atexit_api: ok");
    return 0;
}
