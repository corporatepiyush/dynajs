#include "core/dyn-meshk.h"

#include <stdio.h>
#include <stdlib.h>

int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size);

static void fz_die(int line)
{
    fprintf(stderr, "fuzz_mesh_noise: oracle failed at line %d\n", line);
    abort();
}

enum { PT_LEN = 24 };

static mk_identity_t cl, srv;
static mk_hs_t waiting;
static uint8_t m1[MK_HS1_LEN], m2[MK_HS2_LEN], box[MK_BOX_OVERHEAD + PT_LEN], pt[PT_LEN] = { 1, 2, 3 };

/* one genuine message of each kind, made once per process; -1 when the build has no ML-KEM */
static int setup(void)
{
    mk_hs_t hr;
    mk_session_t s;
    if (mk_identity_new(&cl) || mk_identity_new(&srv))
        return -1;
    if (mk_noise_init_write1(&waiting, &cl, &srv.pub, NULL, 0, m1) || mk_noise_resp_read1(&hr, &srv, NULL, 0, m1, MK_HS1_LEN)
        || mk_noise_resp_write2(&hr, m2, &s) || mk_box_seal(&cl, &srv.pub, pt, PT_LEN, box))
        fz_die(__LINE__);
    mk_session_wipe(&s);
    return 1;
}

static int accepts(unsigned kind, const uint8_t* msg, size_t n)
{
    mk_session_t s;
    mk_hs_t h;
    uint8_t* out;
    int ok;
    if (kind == 0) {
        static uint8_t reply[MK_HS2_LEN];
        ok = !mk_noise_resp_read1(&h, &srv, NULL, 0, msg, n);
        if (ok && mk_noise_resp_write2(&h, reply, &s))
            fz_die(__LINE__);
        if (ok && s.confirmed)
            fz_die(__LINE__);
        return ok;
    }
    if (kind == 1) {
        h = waiting;
        return !mk_noise_init_read2(&h, msg, n, &s);
    }
    out = malloc(n > MK_BOX_OVERHEAD ? n - MK_BOX_OVERHEAD : 1);
    if (!out)
        return 0;
    ok = !mk_box_open(&srv, &cl.pub, msg, n, out);
    if (ok && (n != sizeof box || memcmp(out, pt, PT_LEN)))
        fz_die(__LINE__);
    free(out);
    return ok;
}

/* input: kind, new length (first byte 255: within 8 of genuine), then (offset, xor) edits; kinds 3..5 are raw */
int LLVMFuzzerTestOneInput(const uint8_t* data, size_t size)
{
    static int ready;
    const uint8_t* genuine;
    size_t len, n, i;
    unsigned kind;
    uint8_t* msg;
    int same;
    if (!ready)
        ready = setup();
    if (ready < 0 || size < 3)
        return 0;
    kind = data[0] % 6;
    genuine = kind % 3 == 0 ? m1 : kind % 3 == 1 ? m2 : box;
    len = kind % 3 == 0 ? sizeof m1 : kind % 3 == 1 ? sizeof m2 : sizeof box;
    if (kind >= 3)
        n = size - 1;
    else if (data[1] == 255)
        n = len - 8 + data[2] % 17;
    else
        n = (data[1] | data[2]) ? (size_t)((data[1] << 8) | data[2]) % (len + 9) : len;
    msg = calloc(n ? n : 1, 1);
    if (!msg)
        return 0;
    if (kind >= 3) {
        if (n)
            memcpy(msg, data + 1, n);
    } else {
        if (n)
            memcpy(msg, genuine, n < len ? n : len);
        for (i = 3; n && i + 2 < size; i += 3)
            msg[(size_t)((data[i] << 8) | data[i + 1]) % n] ^= data[i + 2];
    }
    same = n == len && !memcmp(msg, genuine, len);
    if (accepts(kind % 3, msg, n) != same)
        fz_die(__LINE__);
    free(msg);
    return 0;
}
