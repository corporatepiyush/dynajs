#include "ansi-internal.h"

static const char* const DEFAULT_SCHEMES[] = { "http", "https", "mailto", "ftp", "ftps", "sftp", "ssh", "file", "tel", NULL };

static int scheme_ok(const uint8_t* uri, size_t n, const char* const* allow)
{
    size_t k = 0, i;
    char low[32];
    if (!allow)
        allow = DEFAULT_SCHEMES;
    while (k < n && uri[k] != ':')
        k++;
    if (k == 0 || k >= n || k >= sizeof low)
        return 0;
    for (i = 0; i < k; i++) {
        uint8_t c = uri[i];
        if (c >= 'A' && c <= 'Z')
            c = (uint8_t)(c + 32);
        if (!((c >= 'a' && c <= 'z') || (i && ((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.'))))
            return 0;
        low[i] = (char)c;
    }
    low[k] = 0;
    for (; *allow; allow++)
        if (!__builtin_strcmp(*allow, low))
            return 1;
    return 0;
}

static int id_ok(const uint8_t* s, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        uint8_t c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

ptrdiff_t ansi_link_open(char* out, size_t cap, const char* uri, size_t n, const char* id, size_t idn, const char* const* schemes)
{
    aw_t w;
    size_t i;
    const uint8_t* u = (const uint8_t*)uri;
    if (!n || n > ANSI_URI_MAX || idn > ANSI_ID_MAX)
        return ANSI_E_INVAL;
    for (i = 0; i < n; i++)
        if (u[i] < 0x21 || u[i] > 0x7e)
            return ANSI_E_INVAL;
    if (idn && !id_ok((const uint8_t*)id, idn))
        return ANSI_E_INVAL;
    if (!scheme_ok(u, n, schemes))
        return ANSI_E_SCHEME;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]8;");
    if (idn) {
        aw_str(&w, "id=");
        aw_mem(&w, id, idn);
    }
    aw_c(&w, ';');
    aw_mem(&w, uri, n);
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_link_close(char* out, size_t cap)
{
    aw_t w;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]8;;\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_notify9(char* out, size_t cap, const char* body, size_t n)
{
    aw_t w;
    const uint8_t* b = (const uint8_t*)body;
    size_t d = 0;
    if (!n || n > ANSI_TEXT_MAX || !ansi_text_ok(b, n))
        return ANSI_E_INVAL;
    while (d < n && b[d] >= '0' && b[d] <= '9')
        d++;
    if (d && (d == n || b[d] == ';'))
        return ANSI_E_INVAL;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]9;");
    aw_mem(&w, body, n);
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_notify777(char* out, size_t cap, const char* title, size_t tn, const char* body, size_t bn)
{
    aw_t w;
    size_t i;
    if (!tn || tn > ANSI_TEXT_MAX || bn > ANSI_TEXT_MAX || !ansi_text_ok((const uint8_t*)title, tn) || !ansi_text_ok((const uint8_t*)body, bn))
        return ANSI_E_INVAL;
    for (i = 0; i < tn; i++)
        if (title[i] == ';')
            return ANSI_E_INVAL;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]777;notify;");
    aw_mem(&w, title, tn);
    aw_c(&w, ';');
    aw_mem(&w, body, bn);
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_progress(char* out, size_t cap, int state, int pct)
{
    aw_t w;
    if (state < 0 || state > 4 || pct < 0 || pct > 100)
        return ANSI_E_RANGE;
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]9;4;");
    aw_u(&w, (unsigned)state);
    aw_c(&w, ';');
    aw_u(&w, (unsigned)(state == 0 || state == 3 ? 0 : pct));
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_mark(char* out, size_t cap, int kind, int exit_code, const char* opts, size_t on)
{
    aw_t w;
    size_t i;
    if (kind != ANSI_MARK_PROMPT && kind != ANSI_MARK_INPUT && kind != ANSI_MARK_OUTPUT && kind != ANSI_MARK_DONE)
        return ANSI_E_RANGE;
    if (exit_code < -1 || exit_code > 255 || (exit_code >= 0 && kind != ANSI_MARK_DONE))
        return ANSI_E_RANGE;
    if (on > 256)
        return ANSI_E_INVAL;
    for (i = 0; i < on; i++) {
        uint8_t c = (uint8_t)opts[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '.' || c == '=' || c == ';' || c == '-'))
            return ANSI_E_INVAL;
    }
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]133;");
    aw_c(&w, (char)kind);
    if (exit_code >= 0) {
        aw_c(&w, ';');
        aw_u(&w, (unsigned)exit_code);
    }
    if (on) {
        aw_c(&w, ';');
        aw_mem(&w, opts, on);
    }
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_cwd(char* out, size_t cap, const char* host, size_t hn, const char* path, size_t pn)
{
    aw_t w;
    size_t i;
    static const char hex[] = "0123456789ABCDEF";
    if (!pn || path[0] != '/' || pn > ANSI_URI_MAX || hn > 253)
        return ANSI_E_INVAL;
    for (i = 0; i < hn; i++) {
        uint8_t c = (uint8_t)host[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == ':' || c == '[' || c == ']'))
            return ANSI_E_INVAL;
    }
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]7;file://");
    aw_mem(&w, host, hn);
    for (i = 0; i < pn; i++) {
        uint8_t c = (uint8_t)path[i];
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '.' || c == '_' || c == '-' || c == '~' || c == '/')
            aw_c(&w, (char)c);
        else {
            aw_c(&w, '%');
            aw_c(&w, hex[c >> 4]);
            aw_c(&w, hex[c & 15]);
        }
    }
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}

ptrdiff_t ansi_clip_write(char* out, size_t cap, const char* sel, size_t sn, const uint8_t* data, size_t n)
{
    static const char b64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    aw_t w;
    size_t i;
    if (n > ANSI_CLIP_MAX || sn > 8)
        return ANSI_E_INVAL;
    for (i = 0; i < sn; i++) {
        char c = sel[i];
        if (!(c == 'c' || c == 'p' || c == 'q' || c == 's' || (c >= '0' && c <= '7')))
            return ANSI_E_INVAL;
    }
    aw_init(&w, out, cap);
    aw_str(&w, "\x1b]52;");
    if (sn)
        aw_mem(&w, sel, sn);
    else
        aw_c(&w, 'c');
    aw_c(&w, ';');
    for (i = 0; i + 3 <= n; i += 3) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8) | data[i + 2];
        aw_c(&w, b64[v >> 18]);
        aw_c(&w, b64[(v >> 12) & 63]);
        aw_c(&w, b64[(v >> 6) & 63]);
        aw_c(&w, b64[v & 63]);
    }
    if (n - i == 1) {
        uint32_t v = (uint32_t)data[i] << 16;
        aw_c(&w, b64[v >> 18]);
        aw_c(&w, b64[(v >> 12) & 63]);
        aw_c(&w, '=');
        aw_c(&w, '=');
    } else if (n - i == 2) {
        uint32_t v = ((uint32_t)data[i] << 16) | ((uint32_t)data[i + 1] << 8);
        aw_c(&w, b64[v >> 18]);
        aw_c(&w, b64[(v >> 12) & 63]);
        aw_c(&w, b64[(v >> 6) & 63]);
        aw_c(&w, '=');
    }
    aw_str(&w, "\x1b\\");
    return aw_done(&w);
}
