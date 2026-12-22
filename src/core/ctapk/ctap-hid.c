#include <string.h>

#include "../dyn-ctapk.h"

void ctap_wipe(void* p, size_t n)
{
    volatile uint8_t* v = (volatile uint8_t*)p;
    while (n--)
        *v++ = 0;
}

static uint32_t be32(const uint8_t* p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

size_t ctap_hid_npackets(size_t n)
{
    if (n <= CTAP_INIT_DATA)
        return 1;
    return 1 + (n - CTAP_INIT_DATA + CTAP_CONT_DATA - 1) / CTAP_CONT_DATA;
}

void ctap_hid_pack(uint8_t pkt[CTAP_PKT], uint32_t cid, uint8_t cmd, const uint8_t* msg, size_t n, size_t index)
{
    size_t off, len;
    memset(pkt, 0, CTAP_PKT);
    pkt[0] = (uint8_t)(cid >> 24);
    pkt[1] = (uint8_t)(cid >> 16);
    pkt[2] = (uint8_t)(cid >> 8);
    pkt[3] = (uint8_t)cid;
    if (index == 0) {
        pkt[4] = (uint8_t)(cmd | 0x80u);
        pkt[5] = (uint8_t)(n >> 8);
        pkt[6] = (uint8_t)n;
        len = n < CTAP_INIT_DATA ? n : CTAP_INIT_DATA;
        if (len)
            memcpy(pkt + 7, msg, len);
        return;
    }
    pkt[4] = (uint8_t)((index - 1) & 0x7Fu);
    off = CTAP_INIT_DATA + (index - 1) * CTAP_CONT_DATA;
    if (off >= n)
        return;
    len = n - off < CTAP_CONT_DATA ? n - off : CTAP_CONT_DATA;
    memcpy(pkt + 5, msg + off, len);
}

void ctap_rx_reset(ctap_rx_t* rx, uint32_t cid)
{
    rx->cid = cid;
    rx->active = 0;
    rx->cmd = 0;
    rx->seq = 0;
    rx->total = 0;
    rx->got = 0;
}

int ctap_rx_feed(ctap_rx_t* rx, const uint8_t pkt[CTAP_PKT])
{
    size_t len;
    if (be32(pkt) != rx->cid)
        return 0;
    if (pkt[4] & 0x80u) {
        uint8_t cmd = (uint8_t)(pkt[4] & 0x7Fu);
        size_t total = ((size_t)pkt[5] << 8) | (size_t)pkt[6];
        if (rx->active)
            return cmd == CTAPHID_KEEPALIVE ? 0 : -1;
        if (total > CTAP_MSG_MAX)
            return -1;
        rx->cmd = cmd;
        rx->total = total;
        rx->seq = 0;
        len = total < CTAP_INIT_DATA ? total : CTAP_INIT_DATA;
        memcpy(rx->buf, pkt + 7, len);
        rx->got = len;
    } else {
        if (!rx->active)
            return 0;
        if (pkt[4] != rx->seq) {
            rx->active = 0;
            return -1;
        }
        rx->seq++;
        len = rx->total - rx->got < CTAP_CONT_DATA ? rx->total - rx->got : CTAP_CONT_DATA;
        memcpy(rx->buf + rx->got, pkt + 5, len);
        rx->got += len;
    }
    rx->active = rx->got < rx->total;
    return !rx->active;
}

static int send_message(ctap_chan_t* ch, uint8_t cmd, const uint8_t* msg, size_t n)
{
    const ctap_io_t* io = ch->io;
    uint8_t pkt[CTAP_PKT];
    size_t i, np = ctap_hid_npackets(n);
    for (i = 0; i < np; i++) {
        int rc;
        ctap_hid_pack(pkt, ch->cid, cmd, msg, n, i);
        rc = io->send(io->u, pkt);
        if (rc < 0)
            return -rc;
    }
    return CTAP_OK;
}

static int pump(ctap_chan_t* ch, uint8_t cmd)
{
    const ctap_io_t* io = ch->io;
    uint8_t pkt[CTAP_PKT];
    int64_t stop = ch->deadline;
    int result = CTAP_OK;
    for (;;) {
        int64_t now = io->now_ms(io->u), left;
        int r;
        if (result == CTAP_OK && io->cancelled(io->u)) {
            if (cmd != CTAPHID_CBOR)
                return CTAP_E_CANCELLED;
            r = send_message(ch, CTAPHID_CANCEL, NULL, 0);
            if (r == CTAP_E_ABORT)
                return r;
            result = CTAP_E_CANCELLED;
            stop = now + CTAP_CANCEL_GRACE_MS;
        }
        if (now >= stop) {
            if (result != CTAP_OK)
                return result;
            if (cmd == CTAPHID_CBOR && send_message(ch, CTAPHID_CANCEL, NULL, 0) == CTAP_E_ABORT)
                return CTAP_E_ABORT;
            return CTAP_E_TIMEOUT;
        }
        left = stop - now;
        r = io->recv(io->u, pkt, left < CTAP_SLICE_MS ? (int)left : CTAP_SLICE_MS);
        if (r < 0)
            return result != CTAP_OK && -r != CTAP_E_ABORT ? result : -r;
        if (r == 0)
            continue;
        r = ctap_rx_feed(&ch->rx, pkt);
        if (r < 0)
            return result != CTAP_OK ? result : CTAP_E_PROTOCOL;
        if (r == 0 || ch->rx.cmd == CTAPHID_KEEPALIVE)
            continue;
        if (ch->rx.cmd == CTAPHID_ERROR) {
            ch->hid_error = ch->rx.total ? ch->rx.buf[0] : 0x7F;
            return result != CTAP_OK ? result : CTAP_E_HID;
        }
        if (ch->rx.cmd != cmd)
            return result != CTAP_OK ? result : CTAP_E_PROTOCOL;
        return result;
    }
}

int ctap_hid_transact(ctap_chan_t* ch, uint8_t cmd, const uint8_t* msg, size_t n)
{
    int rc;
    if (n > CTAP_MSG_MAX)
        return CTAP_E_LIMIT;
    ctap_rx_reset(&ch->rx, ch->cid);
    ch->hid_error = 0;
    if (ch->io->cancelled(ch->io->u))
        return CTAP_E_CANCELLED;
    rc = send_message(ch, cmd, msg, n);
    if (rc)
        return rc;
    return pump(ch, cmd);
}

int ctap_hid_open_channel(ctap_chan_t* ch, const uint8_t nonce[8])
{
    uint32_t cid;
    int rc;
    ch->cid = CTAP_BROADCAST;
    rc = ctap_hid_transact(ch, CTAPHID_INIT, nonce, 8);
    while (rc == CTAP_OK && (ch->rx.total < 17 || memcmp(ch->rx.buf, nonce, 8) != 0))
        rc = pump(ch, CTAPHID_INIT);
    if (rc)
        return rc;
    cid = be32(ch->rx.buf + 8);
    if (cid == 0 || cid == CTAP_BROADCAST)
        return CTAP_E_PROTOCOL;
    if (!(ch->rx.buf[16] & 0x04u))
        return CTAP_E_UNSUPPORTED;
    ch->cid = cid;
    return CTAP_OK;
}

int ctap_rdesc_is_fido(const uint8_t* d, size_t n)
{
    uint32_t page = 0, usage = 0;
    size_t i = 0, depth = 0, usize = 0;
    while (i < n) {
        uint8_t p = d[i];
        size_t sz, k;
        uint32_t v = 0;
        if (p == 0xFE) {
            if (n - i < 3 || n - i - 3 < d[i + 1])
                return 0;
            i += 3 + (size_t)d[i + 1];
            continue;
        }
        sz = (size_t)(p & 3u);
        if (sz == 3)
            sz = 4;
        if (n - i - 1 < sz)
            return 0;
        for (k = 0; k < sz; k++)
            v |= (uint32_t)d[i + 1 + k] << (8 * k);
        switch (p & 0xFCu) {
        case 0x04:
            page = v;
            break;
        case 0x08:
            if (!usize) {
                usage = v;
                usize = sz;
            }
            break;
        case 0xA0:
            if (depth == 0 && v == 1 && usize && (usize == 4 ? usage : (page << 16) | usage) == CTAP_FIDO_USAGE)
                return 1;
            depth++;
            usize = 0;
            break;
        case 0xC0:
            if (depth)
                depth--;
            usize = 0;
            break;
        case 0x80:
        case 0x90:
        case 0xB0:
            usize = 0;
            break;
        default:
            break;
        }
        i += 1 + sz;
    }
    return 0;
}
