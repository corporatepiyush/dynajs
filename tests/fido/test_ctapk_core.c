/* covers: c:src/core/ctapk/ctap-hid.c c:src/core/ctapk/ctap-msg.c c:src/core/ctapk/ctap-client.c c:src/core/ctapk/ctap-fd.c
   Every ceremony with every fault at every step (secrets wiped on each exit), hand-written vectors, seeded property loops
   and the 64-byte descriptor transport over a socket pair. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#include "../lib/dyn-ctap-run.h"
#include "../lib/dyn-fuzzkit.h"

static void vectors(void)
{
    static const uint8_t fido[] = { 0x06, 0xD0, 0xF1, 0x09, 0x01, 0xA1, 0x01, 0x09, 0x20, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75,
        0x08, 0x95, 0x40, 0x81, 0x02, 0x09, 0x21, 0x15, 0x00, 0x26, 0xFF, 0x00, 0x75, 0x08, 0x95, 0x40, 0x91, 0x02, 0xC0 };
    static const uint8_t keyboard[] = { 0x05, 0x01, 0x09, 0x06, 0xA1, 0x01, 0x05, 0x07, 0x19, 0xE0, 0x29, 0xE7, 0x81, 0x02, 0xC0 };
    uint8_t pkt[CTAP_PKT], msg[100];
    static ctap_rx_t rx;
    size_t i;
    FK_CHECK(ctap_rdesc_is_fido(fido, sizeof fido) == 1, "the descriptor from the specification is FIDO");
    FK_CHECK(ctap_rdesc_is_fido(keyboard, sizeof keyboard) == 0, "a keyboard is not");
    for (i = 0; i < 7; i++)
        FK_CHECK(ctap_rdesc_is_fido(fido, i) == 0, "a truncated descriptor is not FIDO");
    FK_CHECK(ctap_hid_npackets(0) == 1 && ctap_hid_npackets(57) == 1 && ctap_hid_npackets(58) == 2 && ctap_hid_npackets(116) == 2
            && ctap_hid_npackets(117) == 3 && ctap_hid_npackets(CTAP_MSG_MAX) == 129,
        "packet counts at the edges");
    for (i = 0; i < sizeof msg; i++)
        msg[i] = (uint8_t)i;
    ctap_hid_pack(pkt, 0xA1B2C3D4u, 0x10, msg, sizeof msg, 0);
    FK_CHECK(memcmp(pkt, "\xA1\xB2\xC3\xD4\x90\x00\x64", 7) == 0 && pkt[63] == 56, "initialization packet layout");
    ctap_hid_pack(pkt, 0xA1B2C3D4u, 0x10, msg, sizeof msg, 1);
    FK_CHECK(memcmp(pkt, "\xA1\xB2\xC3\xD4\x00", 5) == 0 && pkt[5] == 57 && pkt[47] == 99 && pkt[48] == 0, "continuation layout");
    ctap_rx_reset(&rx, 1);
    memset(pkt, 0, sizeof pkt);
    pkt[3] = 1;
    pkt[4] = 0x90;
    pkt[5] = 0x1D;
    pkt[6] = 0xBA;
    FK_CHECK(ctap_rx_feed(&rx, pkt) == -1, "7610 bytes are refused");
    pkt[6] = 0xB9;
    FK_CHECK(ctap_rx_feed(&rx, pkt) == 0, "7609 bytes start a message");
    FK_CHECK(strcmp(ctap_status_name(0x31), "PIN_INVALID") == 0 && strcmp(ctap_status_name(0x38), "UNKNOWN_STATUS") == 0
            && strcmp(ctap_err_name(CTAP_E_TIMEOUT), "TIMEOUT") == 0 && strcmp(ctap_err_name(-1), "PROTOCOL") == 0,
        "names");
}

static void descriptor_transport(void)
{
    int fd[2];
    uint8_t a[CTAP_PKT], b[CTAP_PKT], wire[80];
    size_t i;
    if (socketpair(AF_UNIX, SOCK_DGRAM, 0, fd)) {
        printf("SKIP: no datagram socket pair\n");
        return;
    }
    for (i = 0; i < CTAP_PKT; i++)
        a[i] = (uint8_t)(i + 1);
    FK_CHECK(ctap_fd_send(fd[0], a) == 0, "send");
    FK_CHECK(read(fd[1], wire, sizeof wire) == 65 && wire[0] == 0 && memcmp(wire + 1, a, CTAP_PKT) == 0, "report number 0 first");
    FK_CHECK(write(fd[1], a, CTAP_PKT) == CTAP_PKT && ctap_fd_recv(fd[0], b, 1000) == 1 && memcmp(a, b, CTAP_PKT) == 0, "receive");
    FK_CHECK(ctap_fd_recv(fd[0], b, 1) == 0, "nothing pending");
    FK_CHECK(write(fd[1], a, 63) == 63 && ctap_fd_recv(fd[0], b, 1000) == -CTAP_E_TRANSPORT, "a short report");
    FK_CHECK(write(fd[1], wire, 65) == 65 && ctap_fd_recv(fd[0], b, 1000) == -CTAP_E_TRANSPORT, "a long report");
    close(fd[0]);
    close(fd[1]);
    FK_CHECK(ctap_fd_send(fd[0], a) == -CTAP_E_TRANSPORT, "send on a closed descriptor");
    FK_CHECK(ctap_fd_recv(fd[0], b, 1) == -CTAP_E_TRANSPORT, "receive on a closed descriptor");
}

/* A garbage reply of the longest message is 129 packets; the scripted key must hold all of them. */
static void longest_reply(void)
{
    static uint8_t junk[CTAP_MSG_MAX];
    int fired = 0, kind;
    memset(junk, 0xA5, sizeof junk);
    junk[0] = 0;
    for (kind = 0; kind < 3; kind++)
        CR_CHECK(cr_ceremony(kind, CR_F_GARBAGE, 0, 0, junk, sizeof junk, 1, &fired) == CTAP_E_PROTOCOL && fired);
}

static void every_fault(void)
{
    static const uint8_t junk[][4] = { { 0 }, { 0, 0xA0 }, { 0, 0xFF }, { 0x7F } };
    static const size_t junk_n[] = { 1, 2, 2, 1 };
    int kind, fault, reached = 0;
    unsigned at;
    for (kind = 0; kind < 3; kind++) {
        int fired = 0;
        FK_CHECK(cr_ceremony(kind, CR_F_NONE, 0, 0, NULL, 0, 1, NULL) == CTAP_OK, "ceremony %d succeeds with no fault", kind);
        for (fault = CR_F_STATUS; fault < CR_F_N; fault++) {
            for (at = 0; at < 16; at++) {
                size_t j;
                for (j = 0; j < (fault == CR_F_GARBAGE ? 4u : 1u); j++) {
                    int rc = cr_ceremony(kind, fault, at, at * 37 + 1, junk[j], junk_n[j], 3, &fired);
                    reached += fired;
                    if (!fired)
                        FK_CHECK(rc == CTAP_OK, "kind %d fault %d at %u unreached but rc %d", kind, fault, at, rc);
                    else if (fault != CR_F_FLIP && !(fault == CR_F_GARBAGE && j == 1))
                        FK_CHECK(rc != CTAP_OK, "kind %d fault %d at %u was swallowed", kind, fault, at);
                }
            }
        }
    }
    FK_CHECK(reached > 150, "the fault reached: %d", reached);
}

int main(void)
{
    fk_rng_t r;
    unsigned long i, iters;
    uint8_t buf[512];
    fk_init("ctapk");
    vectors();
    descriptor_transport();
    every_fault();
    longest_reply();
    r = fk_stream("property");
    iters = fk_iters(6000);
    for (i = 0; i < iters; i++) {
        size_t n = 1 + fk_size(&r, sizeof buf - 1);
        fk_bytes(&r, buf, n);
        ct_run(buf, n);
    }
    return fk_done("ctapk");
}
