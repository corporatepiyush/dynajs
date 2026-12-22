#include "../dyn-ftpk.h"
#include "../dyn-netipk.h"

#include <stdio.h>
#include <string.h>

static int dec(const uint8_t* s, size_t n, size_t* i, unsigned max_digits, unsigned long* out)
{
    unsigned long v = 0;
    unsigned d = 0;
    while (*i < n && s[*i] >= '0' && s[*i] <= '9' && d < max_digits) {
        v = v * 10 + (unsigned long)(s[*i] - '0');
        (*i)++;
        d++;
    }
    if (!d || (*i < n && s[*i] >= '0' && s[*i] <= '9'))
        return -1;
    *out = v;
    return 0;
}

static int six(const uint8_t* s, size_t n, size_t* i, unsigned long v[6])
{
    int k;
    for (k = 0; k < 6; k++) {
        if (k && (*i >= n || s[(*i)++] != ','))
            return -1;
        if (dec(s, n, i, 3, &v[k]) || v[k] > 255)
            return -1;
    }
    return 0;
}

int ftpk_port_parse(const uint8_t* s, size_t n, ftpk_addr_t* a)
{
    unsigned long v[6];
    size_t i = 0;
    int k;
    memset(a, 0, sizeof *a);
    if (six(s, n, &i, v) || i != n)
        return FTPK_EBAD;
    a->fam = 4;
    for (k = 0; k < 4; k++)
        a->ip[k] = (uint8_t)v[k];
    a->port = (uint16_t)(v[4] << 8 | v[5]);
    return FTPK_OK;
}

int ftpk_pasv_parse(const uint8_t* s, size_t n, ftpk_addr_t* a)
{
    unsigned long v[6];
    size_t i, j;
    int k;
    memset(a, 0, sizeof *a);
    for (i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9')
            continue;
        j = i;
        if (!six(s, n, &j, v)) {
            a->fam = 4;
            for (k = 0; k < 4; k++)
                a->ip[k] = (uint8_t)v[k];
            a->port = (uint16_t)(v[4] << 8 | v[5]);
            return FTPK_OK;
        }
        while (i + 1 < n && s[i + 1] >= '0' && s[i + 1] <= '9')
            i++;
    }
    return FTPK_EBAD;
}

int ftpk_eprt_parse(const uint8_t* s, size_t n, ftpk_addr_t* a)
{
    uint8_t d;
    size_t i = 1, h0, h1;
    unsigned long proto, port;
    NetAddr na;
    memset(a, 0, sizeof *a);
    if (n < 7 || s[0] < 33 || s[0] > 126)
        return FTPK_EBAD;
    d = s[0];
    if (dec(s, n, &i, 1, &proto) || i >= n || s[i++] != d)
        return FTPK_EBAD;
    h0 = i;
    while (i < n && s[i] != d)
        i++;
    if (i >= n)
        return FTPK_EBAD;
    h1 = i++;
    if (dec(s, n, &i, 5, &port) || port == 0 || port > 65535 || i + 1 != n || s[i] != d)
        return FTPK_EBAD;
    if (proto != 1 && proto != 2)
        return FTPK_ERANGE;
    if (h1 == h0 || h1 - h0 > 45 || netipk_parse_addr((const char*)s + h0, h1 - h0, &na) != 0)
        return FTPK_EBAD;
    if ((proto == 1) != (na.is4 != 0))
        return FTPK_EBAD;
    a->fam = proto == 1 ? 4 : 6;
    memcpy(a->ip, na.b, na.is4 ? 4 : 16);
    a->port = (uint16_t)port;
    return FTPK_OK;
}

int ftpk_epsv_arg(const uint8_t* s, size_t n)
{
    if (n == 0)
        return 0;
    if (n == 3 && (s[0] | 32) == 'a' && (s[1] | 32) == 'l' && (s[2] | 32) == 'l')
        return 3;
    if (n == 1 && (s[0] == '1' || s[0] == '2'))
        return s[0] - '0';
    {
        size_t i;
        for (i = 0; i < n; i++)
            if (s[i] < '0' || s[i] > '9')
                return FTPK_EBAD;
    }
    return FTPK_ERANGE;
}

int ftpk_epsv_parse(const uint8_t* s, size_t n, uint16_t* port)
{
    size_t i, j;
    unsigned long p;
    for (i = 0; i + 4 < n; i++) {
        if (s[i] != '(')
            continue;
        if (s[i + 1] < 33 || s[i + 1] > 126 || s[i + 2] != s[i + 1] || s[i + 3] != s[i + 1])
            return FTPK_EBAD;
        j = i + 4;
        if (dec(s, n, &j, 5, &p) || p == 0 || p > 65535 || j + 1 >= n || s[j] != s[i + 1] || s[j + 1] != ')')
            return FTPK_EBAD;
        *port = (uint16_t)p;
        return FTPK_OK;
    }
    return FTPK_EBAD;
}

static size_t fit(int k, size_t cap)
{
    return k < 0 || (size_t)k >= cap ? 0 : (size_t)k;
}

size_t ftpk_pasv_format(char* out, size_t cap, const uint8_t ip4[4], uint16_t port)
{
    return fit(snprintf(out, cap, "227 Entering Passive Mode (%u,%u,%u,%u,%u,%u).\r\n", ip4[0], ip4[1], ip4[2], ip4[3], (unsigned)(port >> 8), (unsigned)(port & 255)), cap);
}

size_t ftpk_epsv_format(char* out, size_t cap, uint16_t port)
{
    return fit(snprintf(out, cap, "229 Entering Extended Passive Mode (|||%u|)\r\n", (unsigned)port), cap);
}

size_t ftpk_port_format(char* out, size_t cap, const ftpk_addr_t* a)
{
    if (a->fam != 4)
        return 0;
    return fit(snprintf(out, cap, "%u,%u,%u,%u,%u,%u", a->ip[0], a->ip[1], a->ip[2], a->ip[3], (unsigned)(a->port >> 8), (unsigned)(a->port & 255)), cap);
}

size_t ftpk_eprt_format(char* out, size_t cap, const ftpk_addr_t* a)
{
    NetAddr na;
    char h[64];
    memset(&na, 0, sizeof na);
    if (a->fam == 4) {
        na.is4 = 1;
        memcpy(na.b, a->ip, 4);
    } else if (a->fam == 6)
        memcpy(na.b, a->ip, 16);
    else
        return 0;
    h[netipk_format_addr(&na, h)] = 0;
    return fit(snprintf(out, cap, "|%c|%s|%u|", a->fam == 4 ? '1' : '2', h, (unsigned)a->port), cap);
}
