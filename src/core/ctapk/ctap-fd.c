#include <errno.h>
#include <poll.h>
#include <string.h>
#include <unistd.h>

#include "../dyn-ctapk.h"

int ctap_fd_send(int fd, const uint8_t pkt[CTAP_PKT])
{
    uint8_t buf[CTAP_PKT + 1];
    int tries;
    buf[0] = 0;
    memcpy(buf + 1, pkt, CTAP_PKT);
    for (tries = 0; tries < 100; tries++) {
        struct pollfd p;
        ssize_t n = write(fd, buf, sizeof buf);
        if (n == (ssize_t)sizeof buf)
            return 0;
        if (n >= 0 || (errno != EINTR && errno != EAGAIN))
            break;
        p.fd = fd;
        p.events = POLLOUT;
        p.revents = 0;
        if (poll(&p, 1, 10) < 0 && errno != EINTR)
            break;
    }
    return -CTAP_E_TRANSPORT;
}

int ctap_fd_recv(int fd, uint8_t pkt[CTAP_PKT], int timeout_ms)
{
    struct pollfd p;
    uint8_t buf[CTAP_PKT + 1];
    ssize_t n;
    int r;
    p.fd = fd;
    p.events = POLLIN;
    p.revents = 0;
    r = poll(&p, 1, timeout_ms);
    if (r == 0 || (r < 0 && errno == EINTR))
        return 0;
    if (r < 0 || !(p.revents & POLLIN))
        return -CTAP_E_TRANSPORT;
    n = read(fd, buf, sizeof buf);
    if (n < 0 && (errno == EINTR || errno == EAGAIN))
        return 0;
    if (n != CTAP_PKT)
        return -CTAP_E_TRANSPORT;
    memcpy(pkt, buf, CTAP_PKT);
    return 1;
}

