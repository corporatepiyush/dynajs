// covers: c:src/core/meshk/mk-noise.c -- every 33-byte chaining-key block hkdf2 builds on the stack is wiped before it returns
// mk-noise.c is built with wg_hmac and mk_wipe renamed to the wt_ functions below.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "../../src/core/dyn-meshk.h"
#include "../../src/core/dyn-wgcrypto.h"

void wt_hmac(uint8_t out[WG_KEY], const uint8_t* key, size_t kn, const uint8_t* in, size_t n);
void wt_wipe(void* p, size_t n);

static uintptr_t pending;
static long built, wiped, missed;

void wt_hmac(uint8_t out[WG_KEY], const uint8_t* key, size_t kn, const uint8_t* in, size_t n)
{
    if (pending && n != 33) {
        missed++;
        pending = 0;
    }
    if (n == 33) {
        pending = (uintptr_t)in;
        built++;
    }
    wg_hmac(out, key, kn, in, n);
}

void wt_wipe(void* p, size_t n)
{
    uintptr_t a = (uintptr_t)p;
    if (pending && a <= pending && pending + 33 <= a + n) {
        wiped++;
        pending = 0;
    }
    mk_wipe(p, n);
}

int main(void)
{
    static mk_identity_t client, server;
    static uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN];
    mk_hs_t hi, hr;
    mk_session_t si, sr;
    int rc;
    if (mk_identity_new(&client) || mk_identity_new(&server)) {
        printf("SKIP: no post-quantum backend ALL-SKIP\n");
        return 0;
    }
    rc = mk_noise_init_write1(&hi, &client, &server.pub, NULL, 0, m1);
    rc = rc ? rc : mk_noise_resp_read1(&hr, &server, NULL, 0, m1, MK_HS1_LEN);
    rc = rc ? rc : mk_noise_resp_write2(&hr, m2, &sr);
    rc = rc ? rc : mk_noise_init_read2(&hi, m2, MK_HS2_LEN, &si);
    if (pending)
        missed++;
    printf("%s: handshake rc=%d, %ld key blocks built, %ld wiped, %ld left\n",
        rc || !built || wiped != built || missed ? "FAIL" : "ok", rc, built, wiped, missed);
    mk_identity_wipe(&client);
    mk_identity_wipe(&server);
    return rc || !built || wiped != built || missed;
}
