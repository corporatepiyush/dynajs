#include "httpk.h"

enum {
    S_SIZE = 0,
    S_BWS,
    S_EXT,
    S_SIZE_LF,
    S_DATA,
    S_DATA_CR,
    S_DATA_LF,
    S_TR_BOL,
    S_TR,
    S_TR_LF,
    S_END_LF,
    S_DONE,
    S_X_SEMI,
    S_X_NAME0,
    S_X_NAME,
    S_X_NAME_WS,
    S_X_VAL0,
    S_X_TOKEN,
    S_X_QUOTED,
    S_X_ESC,
    S_X_QEND,
    S_X_VAL_WS,
    S_TR_NAME
};

void httpk_dechunk_init(httpk_dechunk_t* d)
{
    memset(d, 0, sizeof *d);
    d->state = S_SIZE;
}

static int httpk_hex(unsigned char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

static int httpk_bad(httpk_dechunk_t* d, const char* why)
{
    d->why = why;
    return HTTPK_DC_BAD;
}

static int httpk_size_end(httpk_dechunk_t* d)
{
    d->line = 0;
    d->digits = 0;
    d->state = d->left ? S_DATA : S_TR_BOL;
    return 0;
}

static int httpk_is_ws(unsigned char c) { return c == ' ' || c == '\t'; }

/* RFC 9110 5.5 field-content and 5.6.4 quoted-pair bytes: HTAB, SP, VCHAR, obs-text */
static int httpk_text(unsigned char c) { return c == '\t' || (c >= 0x20 && c != 0x7f); }

/* RFC 9112 7.1.1: the state after byte c of a chunk-ext, or -1 when the grammar refuses it */
static int httpk_ext_step(int state, unsigned char c)
{
    switch (state) {
    case S_X_SEMI:
        return httpk_is_ws(c) ? S_X_SEMI : c == ';' ? S_X_NAME0 : -1;
    case S_X_NAME0:
        return httpk_is_ws(c) ? S_X_NAME0 : httpk_tchar[c] ? S_X_NAME : -1;
    case S_X_NAME:
    case S_X_NAME_WS:
        if (state == S_X_NAME && httpk_tchar[c])
            return S_X_NAME;
        return httpk_is_ws(c) ? S_X_NAME_WS : c == '=' ? S_X_VAL0 : c == ';' ? S_X_NAME0 : -1;
    case S_X_VAL0:
        return httpk_is_ws(c) ? S_X_VAL0 : c == '"' ? S_X_QUOTED : httpk_tchar[c] ? S_X_TOKEN : -1;
    case S_X_TOKEN:
    case S_X_QEND:
    case S_X_VAL_WS:
        if (state == S_X_TOKEN && httpk_tchar[c])
            return S_X_TOKEN;
        return httpk_is_ws(c) ? S_X_VAL_WS : c == ';' ? S_X_NAME0 : -1;
    case S_X_QUOTED:
        return c == '"' ? S_X_QEND : c == '\\' ? S_X_ESC : httpk_text(c) ? S_X_QUOTED : -1;
    default:
        return httpk_text(c) ? S_X_QUOTED : -1;
    }
}

/* the states where a CR ends the chunk-size line: after a complete name or value, never after whitespace */
static int httpk_ext_may_end(int state)
{
    return state == S_X_NAME || state == S_X_TOKEN || state == S_X_QEND;
}

static int httpk_ext_count(httpk_dechunk_t* d)
{
    if (++d->line > HTTPK_CHUNK_EXT_MAX)
        return -1;
    return d->strict && ++d->ext > HTTPK_CHUNK_EXT_TOTAL + d->total / 16 ? -1 : 0;
}

int httpk_dechunk(httpk_dechunk_t* d, uint8_t* buf, size_t n,
    size_t* consumed, size_t* out_n)
{
    size_t r = 0, w = 0;
    while (r < n && d->state != S_DONE) {
        unsigned char c = buf[r];
        int h;
        switch (d->state) {
        case S_SIZE:
            h = httpk_hex(c);
            if (h >= 0) {
                if ((d->left >> 48) || d->digits == UINT8_MAX)
                    return httpk_bad(d, "chunk size overflows");
                if (d->strict && d->digits == HTTPK_CHUNK_DIGITS_MAX)
                    return httpk_bad(d, "chunk size has too many digits");
                d->left = (d->left << 4) | (uint64_t)h;
                d->digits++;
                r++;
                break;
            }
            if (!d->digits)
                return httpk_bad(d, "chunk size is not hexadecimal");
            if (c == ' ' || c == '\t')
                d->state = d->strict ? S_X_SEMI : S_BWS;
            else if (c == ';')
                d->state = d->strict ? S_X_NAME0 : S_EXT;
            else if (c == '\r')
                d->state = S_SIZE_LF;
            else
                return httpk_bad(d, "junk after chunk size");
            if (!d->strict)
                d->line++;
            else if (c != '\r' && httpk_ext_count(d))
                return httpk_bad(d, "chunk extension too long");
            r++;
            break;
        case S_BWS:
            if (c == ';')
                d->state = S_EXT;
            else if (c == '\r')
                d->state = S_SIZE_LF;
            else if (c != ' ' && c != '\t')
                return httpk_bad(d, "junk after chunk size");
            if (httpk_ext_count(d))
                return httpk_bad(d, "chunk extension too long");
            r++;
            break;
        case S_EXT:
            if (c == '\r')
                d->state = S_SIZE_LF;
            else if ((c < 0x20 && c != '\t') || c == 0x7f)
                return httpk_bad(d, "control byte in chunk extension");
            if (httpk_ext_count(d))
                return httpk_bad(d, "chunk extension too long");
            r++;
            break;
        case S_X_SEMI:
        case S_X_NAME0:
        case S_X_NAME:
        case S_X_NAME_WS:
        case S_X_VAL0:
        case S_X_TOKEN:
        case S_X_QUOTED:
        case S_X_ESC:
        case S_X_QEND:
        case S_X_VAL_WS:
            if (c == '\r' && httpk_ext_may_end(d->state)) {
                d->state = S_SIZE_LF;
            } else {
                h = httpk_ext_step(d->state, c);
                if (h < 0)
                    return httpk_bad(d, "malformed chunk extension");
                d->state = (uint8_t)h;
                if (httpk_ext_count(d))
                    return httpk_bad(d, "chunk extension too long");
            }
            r++;
            break;
        case S_SIZE_LF:
            if (c != '\n')
                return httpk_bad(d, "chunk size line not ended by CRLF");
            r++;
            httpk_size_end(d);
            break;
        case S_DATA: {
            size_t take = n - r;
            if ((uint64_t)take > d->left)
                take = (size_t)d->left;
            if (w != r)
                memmove(buf + w, buf + r, take);
            w += take;
            r += take;
            d->left -= take;
            d->total += take;
            if (!d->left)
                d->state = S_DATA_CR;
            break;
        }
        case S_DATA_CR:
            if (c != '\r')
                return httpk_bad(d, "chunk data not followed by CRLF");
            d->state = S_DATA_LF;
            r++;
            break;
        case S_DATA_LF:
            if (c != '\n')
                return httpk_bad(d, "chunk data not followed by CRLF");
            d->state = S_SIZE;
            r++;
            break;
        case S_TR_BOL:
            if (c == '\r') {
                d->state = S_END_LF;
                r++;
                break;
            }
            if (c == '\n' || c == 0 || (d->strict && !httpk_tchar[c]))
                return httpk_bad(d, "malformed trailer line");
            d->state = d->strict ? S_TR_NAME : S_TR;
            if (++d->line > HTTPK_TRAILER_MAX)
                return httpk_bad(d, "trailer section too large");
            d->trailer++;
            r++;
            break;
        case S_TR_NAME:
            if (c == ':')
                d->state = S_TR;
            else if (!httpk_tchar[c])
                return httpk_bad(d, "malformed trailer line");
            if (++d->line > HTTPK_TRAILER_MAX)
                return httpk_bad(d, "trailer section too large");
            d->trailer++;
            r++;
            break;
        case S_TR:
            if (c == '\r')
                d->state = S_TR_LF;
            else if (c == '\n' || c == 0 || (d->strict && !httpk_text(c)))
                return httpk_bad(d, "malformed trailer line");
            if (++d->line > HTTPK_TRAILER_MAX)
                return httpk_bad(d, "trailer section too large");
            d->trailer++;
            r++;
            break;
        case S_TR_LF:
            if (c != '\n')
                return httpk_bad(d, "malformed trailer line");
            d->state = S_TR_BOL;
            d->trailer++;
            r++;
            break;
        case S_END_LF:
            if (c != '\n')
                return httpk_bad(d, "chunked body not ended by CRLF");
            d->state = S_DONE;
            r++;
            break;
        default:
            return httpk_bad(d, "dechunker misuse");
        }
    }
    *consumed = r;
    *out_n = w;
    return d->state == S_DONE ? HTTPK_DC_DONE : HTTPK_DC_MORE;
}

int httpk_chunk_size(const char* line, size_t n, uint64_t* size)
{
    httpk_dechunk_t d;
    uint8_t tmp[2] = { '\r', '\n' };
    size_t i, used, outn;
    httpk_dechunk_init(&d);
    for (i = 0; i < n; i++) {
        uint8_t c = (uint8_t)line[i];
        if (c == '\r' || c == '\n')
            return -1;
        if (httpk_dechunk(&d, &c, 1, &used, &outn) != HTTPK_DC_MORE)
            return -1;
    }
    if (d.state == S_SIZE && !d.digits)
        return -1;
    *size = d.left;
    if (httpk_dechunk(&d, tmp, 2, &used, &outn) == HTTPK_DC_BAD || used != 2)
        return -1;
    return 0;
}
