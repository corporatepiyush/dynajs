#include "../dyn-importmap.h"
#include <ctype.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    char* key;
    size_t key_len;
    char* addr;
    size_t addr_len;
    int is_prefix;
    int is_null;
} ImapEntry;

typedef struct {
    char* prefix;
    size_t prefix_len;
    int is_prefix;
    ImapEntry* entries;
    size_t nentries;
    size_t cap;
} ImapScope;

struct dyn_importmap {
    ImapEntry* imports;
    size_t nimports;
    size_t icap;
    ImapScope* scopes;
    size_t nscopes;
    size_t scap;
    char* base_dir;
};

static void set_err(char* buf, size_t cap, const char* msg)
{
    if (!buf || cap == 0) return;
    snprintf(buf, cap, "%s", msg ? msg : "import map error");
}

static char* xstrdup_n(const char* s, size_t n)
{
    if (n > SIZE_MAX - 1u) return NULL;
    char* p = (char*)malloc(n + 1u);
    if (!p) return NULL;
    if (n) memcpy(p, s, n);
    p[n] = '\0';
    return p;
}

static char* xstrdup(const char* s)
{
    return xstrdup_n(s, strlen(s));
}

static int has_scheme(const char* s)
{
    if (!s || !isalpha((unsigned char)s[0])) return 0;
    const char* p = s + 1;
    while (*p && (isalnum((unsigned char)*p) || *p == '+' || *p == '-' || *p == '.')) p++;
    return (*p == ':');
}

static int is_url_like(const char* s)
{
    if (!s || !s[0]) return 0;
    if (s[0] == '/') return 1;
    if (s[0] == '.' && (s[1] == '/' || (s[1] == '.' && s[2] == '/'))) return 1;
    if (strncmp(s, "file://", 7) == 0) return 1;
    if (strncmp(s, "http://", 7) == 0) return 1;
    if (strncmp(s, "https://", 8) == 0) return 1;
    return 0;
}

static char* normalize_posix_path(const char* raw)
{
    size_t len = strlen(raw);
    int abs_path = (len > 0 && raw[0] == '/');
    int trailing_slash = (len > 0 && raw[len - 1u] == '/');
    const char* scheme_end = NULL;
    if (strncmp(raw, "file://", 7) == 0) {
        scheme_end = raw + 7;
        abs_path = (*scheme_end == '/');
    } else if (strncmp(raw, "http://", 7) == 0 || strncmp(raw, "https://", 8) == 0) {
        const char* p = strstr(raw, "://");
        const char* sl = p ? strchr(p + 3, '/') : NULL;
        if (!sl) return xstrdup(raw);
        scheme_end = sl;
        abs_path = 1;
    }

    size_t prefix_len = scheme_end ? (size_t)(scheme_end - raw) : 0u;
    const char* path = scheme_end ? scheme_end : raw;
    size_t plen = strlen(path);

    size_t max_segs = plen / 2u + 4u;
    if (max_segs > SIZE_MAX / sizeof(char*)) return NULL;
    const char** segs = (const char**)malloc(max_segs * sizeof(char*));
    size_t* slens = (size_t*)malloc(max_segs * sizeof(size_t));
    if (!segs || !slens) {
        free(segs);
        free(slens);
        return NULL;
    }

    size_t nsegs = 0;
    size_t i = 0;
    while (i < plen) {
        while (i < plen && path[i] == '/') i++;
        if (i >= plen) break;
        size_t start = i;
        while (i < plen && path[i] != '/') i++;
        size_t slen = i - start;
        if (slen == 1u && path[start] == '.') {
            if (i == plen) trailing_slash = 1;
            continue;
        }
        if (slen == 2u && path[start] == '.' && path[start + 1u] == '.') {
            if (i == plen) trailing_slash = 1;
            if (nsegs > 0 && !(slens[nsegs - 1u] == 2u && segs[nsegs - 1u][0] == '.' && segs[nsegs - 1u][1] == '.')) {
                nsegs--;
            } else if (!abs_path) {
                segs[nsegs] = path + start;
                slens[nsegs] = slen;
                nsegs++;
            }
            continue;
        }
        segs[nsegs] = path + start;
        slens[nsegs] = slen;
        nsegs++;
    }

    size_t out_cap = prefix_len + plen + 8u;
    char* out = (char*)malloc(out_cap);
    if (!out) {
        free(segs);
        free(slens);
        return NULL;
    }
    size_t pos = 0;
    if (prefix_len) {
        memcpy(out, raw, prefix_len);
        pos += prefix_len;
    }
    if (abs_path) out[pos++] = '/';
    for (size_t k = 0; k < nsegs; k++) {
        if (k > 0) out[pos++] = '/';
        memcpy(out + pos, segs[k], slens[k]);
        pos += slens[k];
    }
    if (trailing_slash && (pos == prefix_len || out[pos - 1u] != '/'))
        out[pos++] = '/';
    out[pos] = '\0';
    free(segs);
    free(slens);
    return out;
}

static char* dir_of_path(const char* path)
{
    if (!path || !path[0]) return xstrdup("");
    const char* sl = strrchr(path, '/');
    if (!sl) return xstrdup("");
    return xstrdup_n(path, (size_t)(sl - path + 1));
}

static char* resolve_against_dir(const char* base_dir, const char* rel)
{
    if (!rel) return NULL;
    if (strncmp(rel, "file://", 7) == 0 || strncmp(rel, "http://", 7) == 0 || strncmp(rel, "https://", 8) == 0)
        return normalize_posix_path(rel);
    if (rel[0] == '/')
        return normalize_posix_path(rel);
    size_t blen = base_dir ? strlen(base_dir) : 0u;
    size_t rlen = strlen(rel);
    if (blen == 0u)
        return normalize_posix_path(rel);
    int need_slash = (base_dir[blen - 1u] != '/');
    if (blen > SIZE_MAX - rlen - 3u) return NULL;
    char* joined = (char*)malloc(blen + rlen + 3u);
    if (!joined) return NULL;
    memcpy(joined, base_dir, blen);
    size_t pos = blen;
    if (need_slash) joined[pos++] = '/';
    memcpy(joined + pos, rel, rlen + 1u);
    char* norm = normalize_posix_path(joined);
    free(joined);
    return norm;
}

typedef struct {
    const char* s;
    size_t len;
    size_t pos;
    char* err;
    size_t err_cap;
} JParse;

static void jskip(JParse* jp)
{
    while (jp->pos < jp->len) {
        char c = jp->s[jp->pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') jp->pos++;
        else break;
    }
}

static int hex_val(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static int jappend_utf8(char** buf, size_t* len, size_t* cap, uint32_t cp)
{
    if (*len + 5u > *cap) {
        size_t nc = (*cap < 32u) ? 64u : (*cap * 2u);
        if (nc < *len + 5u) nc = *len + 5u;
        char* p = (char*)realloc(*buf, nc);
        if (!p) return -1;
        *buf = p;
        *cap = nc;
    }
    char* d = *buf + *len;
    if (cp <= 0x7Fu) {
        d[0] = (char)cp;
        *len += 1u;
    } else if (cp <= 0x7FFu) {
        d[0] = (char)(0xC0u | (cp >> 6));
        d[1] = (char)(0x80u | (cp & 0x3Fu));
        *len += 2u;
    } else if (cp <= 0xFFFFu) {
        d[0] = (char)(0xE0u | (cp >> 12));
        d[1] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        d[2] = (char)(0x80u | (cp & 0x3Fu));
        *len += 3u;
    } else {
        d[0] = (char)(0xF0u | (cp >> 18));
        d[1] = (char)(0x80u | ((cp >> 12) & 0x3Fu));
        d[2] = (char)(0x80u | ((cp >> 6) & 0x3Fu));
        d[3] = (char)(0x80u | (cp & 0x3Fu));
        *len += 4u;
    }
    (*buf)[*len] = '\0';
    return 0;
}

static char* jparse_string(JParse* jp)
{
    jskip(jp);
    if (jp->pos >= jp->len || jp->s[jp->pos] != '"') {
        set_err(jp->err, jp->err_cap, "import map: expected string");
        return NULL;
    }
    jp->pos++;
    size_t cap = 64u, len = 0;
    char* out = (char*)malloc(cap);
    if (!out) return NULL;
    out[0] = '\0';
    while (jp->pos < jp->len) {
        unsigned char c = (unsigned char)jp->s[jp->pos++];
        if (c == '"') return out;
        if (c < 0x20u) {
            set_err(jp->err, jp->err_cap, "import map: unescaped control character in string");
            free(out);
            return NULL;
        }
        if (c == '\\') {
            if (jp->pos >= jp->len) {
                set_err(jp->err, jp->err_cap, "import map: unterminated escape");
                free(out);
                return NULL;
            }
            char esc = jp->s[jp->pos++];
            uint32_t cp = 0;
            if (esc == '"' || esc == '\\' || esc == '/') cp = (uint32_t)(unsigned char)esc;
            else if (esc == 'b') cp = '\b';
            else if (esc == 'f') cp = '\f';
            else if (esc == 'n') cp = '\n';
            else if (esc == 'r') cp = '\r';
            else if (esc == 't') cp = '\t';
            else if (esc == 'u') {
                if (jp->pos + 4u > jp->len) {
                    set_err(jp->err, jp->err_cap, "import map: truncated unicode escape");
                    free(out);
                    return NULL;
                }
                uint32_t v = 0;
                for (int k = 0; k < 4; k++) {
                    int h = hex_val(jp->s[jp->pos++]);
                    if (h < 0) {
                        set_err(jp->err, jp->err_cap, "import map: bad unicode escape");
                        free(out);
                        return NULL;
                    }
                    v = (v << 4) | (uint32_t)h;
                }
                if (v >= 0xD800u && v <= 0xDBFFu && jp->pos + 6u <= jp->len
                    && jp->s[jp->pos] == '\\' && jp->s[jp->pos + 1u] == 'u') {
                    uint32_t lo = 0;
                    int ok = 1;
                    for (int k = 0; k < 4; k++) {
                        int h = hex_val(jp->s[jp->pos + 2u + (size_t)k]);
                        if (h < 0) { ok = 0; break; }
                        lo = (lo << 4) | (uint32_t)h;
                    }
                    if (ok && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        jp->pos += 6u;
                        v = 0x10000u + (((v - 0xD800u) << 10) | (lo - 0xDC00u));
                    }
                }
                cp = v;
            } else {
                set_err(jp->err, jp->err_cap, "import map: invalid escape");
                free(out);
                return NULL;
            }
            if (jappend_utf8(&out, &len, &cap, cp) != 0) {
                free(out);
                return NULL;
            }
        } else {
            if (len + 2u > cap) {
                if (cap > SIZE_MAX / 2u) { free(out); return NULL; }
                size_t nc = cap * 2u;
                char* p = (char*)realloc(out, nc);
                if (!p) { free(out); return NULL; }
                out = p;
                cap = nc;
            }
            out[len++] = (char)c;
            out[len] = '\0';
        }
    }
    set_err(jp->err, jp->err_cap, "import map: unterminated string");
    free(out);
    return NULL;
}

static int jskip_value(JParse* jp, int depth);

static int jskip_object(JParse* jp, int depth)
{
    if (depth > 32) return -1;
    jp->pos++;
    jskip(jp);
    if (jp->pos < jp->len && jp->s[jp->pos] == '}') { jp->pos++; return 0; }
    for (;;) {
        char* k = jparse_string(jp);
        if (!k) return -1;
        free(k);
        jskip(jp);
        if (jp->pos >= jp->len || jp->s[jp->pos] != ':') return -1;
        jp->pos++;
        if (jskip_value(jp, depth + 1) != 0) return -1;
        jskip(jp);
        if (jp->pos >= jp->len) return -1;
        if (jp->s[jp->pos] == '}') { jp->pos++; return 0; }
        if (jp->s[jp->pos] != ',') return -1;
        jp->pos++;
    }
}

static int jskip_array(JParse* jp, int depth)
{
    if (depth > 32) return -1;
    jp->pos++;
    jskip(jp);
    if (jp->pos < jp->len && jp->s[jp->pos] == ']') { jp->pos++; return 0; }
    for (;;) {
        if (jskip_value(jp, depth + 1) != 0) return -1;
        jskip(jp);
        if (jp->pos >= jp->len) return -1;
        if (jp->s[jp->pos] == ']') { jp->pos++; return 0; }
        if (jp->s[jp->pos] != ',') return -1;
        jp->pos++;
    }
}

static int jskip_value(JParse* jp, int depth)
{
    jskip(jp);
    if (jp->pos >= jp->len) return -1;
    char c = jp->s[jp->pos];
    if (c == '"') { char* s = jparse_string(jp); if (!s) return -1; free(s); return 0; }
    if (c == '{') return jskip_object(jp, depth + 1);
    if (c == '[') return jskip_array(jp, depth + 1);
    if (c == 't' && jp->pos + 4u <= jp->len && memcmp(jp->s + jp->pos, "true", 4) == 0) { jp->pos += 4u; return 0; }
    if (c == 'f' && jp->pos + 5u <= jp->len && memcmp(jp->s + jp->pos, "false", 5) == 0) { jp->pos += 5u; return 0; }
    if (c == 'n' && jp->pos + 4u <= jp->len && memcmp(jp->s + jp->pos, "null", 4) == 0) { jp->pos += 4u; return 0; }
    if (c == '-' || isdigit((unsigned char)c)) {
        if (jp->s[jp->pos] == '-') jp->pos++;
        if (jp->pos >= jp->len || !isdigit((unsigned char)jp->s[jp->pos])) return -1;
        while (jp->pos < jp->len && isdigit((unsigned char)jp->s[jp->pos])) jp->pos++;
        if (jp->pos < jp->len && jp->s[jp->pos] == '.') {
            jp->pos++;
            if (jp->pos >= jp->len || !isdigit((unsigned char)jp->s[jp->pos])) return -1;
            while (jp->pos < jp->len && isdigit((unsigned char)jp->s[jp->pos])) jp->pos++;
        }
        if (jp->pos < jp->len && (jp->s[jp->pos] == 'e' || jp->s[jp->pos] == 'E')) {
            jp->pos++;
            if (jp->pos < jp->len && (jp->s[jp->pos] == '+' || jp->s[jp->pos] == '-')) jp->pos++;
            if (jp->pos >= jp->len || !isdigit((unsigned char)jp->s[jp->pos])) return -1;
            while (jp->pos < jp->len && isdigit((unsigned char)jp->s[jp->pos])) jp->pos++;
        }
        return 0;
    }
    return -1;
}

static int cmp_entry_desc(const void* a, const void* b)
{
    const ImapEntry* ea = (const ImapEntry*)a;
    const ImapEntry* eb = (const ImapEntry*)b;
    if (ea->key_len != eb->key_len) return (eb->key_len > ea->key_len) ? 1 : -1;
    return strcmp(eb->key, ea->key);
}

static int cmp_scope_desc(const void* a, const void* b)
{
    const ImapScope* sa = (const ImapScope*)a;
    const ImapScope* sb = (const ImapScope*)b;
    if (sa->prefix_len != sb->prefix_len) return (sb->prefix_len > sa->prefix_len) ? 1 : -1;
    return strcmp(sb->prefix, sa->prefix);
}

static int add_or_replace_entry(ImapEntry** arr, size_t* n, size_t* cap,
                                char* norm_key, char* norm_addr, int is_null)
{
    size_t klen = strlen(norm_key);
    for (size_t i = 0; i < *n; i++) {
        if ((*arr)[i].key_len == klen && memcmp((*arr)[i].key, norm_key, klen) == 0) {
            free((*arr)[i].addr);
            free(norm_key);
            (*arr)[i].addr = norm_addr;
            (*arr)[i].addr_len = norm_addr ? strlen(norm_addr) : 0u;
            (*arr)[i].is_null = is_null;
            return 0;
        }
    }
    if (*n >= *cap) {
        size_t nc = (*cap == 0u) ? 8u : (*cap * 2u);
        if (nc > SIZE_MAX / sizeof(ImapEntry)) {
            free(norm_key);
            free(norm_addr);
            return -1;
        }
        ImapEntry* p = (ImapEntry*)realloc(*arr, nc * sizeof(ImapEntry));
        if (!p) {
            free(norm_key);
            free(norm_addr);
            return -1;
        }
        *arr = p;
        *cap = nc;
    }
    ImapEntry* e = &(*arr)[(*n)++];
    e->key = norm_key;
    e->key_len = klen;
    e->addr = norm_addr;
    e->addr_len = norm_addr ? strlen(norm_addr) : 0u;
    e->is_prefix = (klen > 0u && norm_key[klen - 1u] == '/');
    e->is_null = is_null;
    return 0;
}

static int parse_specifier_map(JParse* jp, const char* base_dir,
                               ImapEntry** out_entries, size_t* out_n, size_t* out_cap)
{
    jskip(jp);
    if (jp->pos >= jp->len || jp->s[jp->pos] != '{') {
        set_err(jp->err, jp->err_cap, "import map: specifier map must be an object");
        return -1;
    }
    jp->pos++;
    jskip(jp);
    if (jp->pos < jp->len && jp->s[jp->pos] == '}') {
        jp->pos++;
        return 0;
    }
    for (;;) {
        char* raw_key = jparse_string(jp);
        if (!raw_key) return -1;
        jskip(jp);
        if (jp->pos >= jp->len || jp->s[jp->pos] != ':') {
            free(raw_key);
            set_err(jp->err, jp->err_cap, "import map: expected ':'");
            return -1;
        }
        jp->pos++;
        jskip(jp);

        if (raw_key[0] == '\0') {
            free(raw_key);
            if (jskip_value(jp, 0) != 0) return -1;
        } else {
            char* norm_key = is_url_like(raw_key)
                ? resolve_against_dir(base_dir, raw_key)
                : xstrdup(raw_key);
            free(raw_key);
            if (!norm_key) return -1;

            if (jp->pos < jp->len && jp->s[jp->pos] == '"') {
                char* raw_val = jparse_string(jp);
                if (!raw_val) { free(norm_key); return -1; }
                size_t klen = strlen(norm_key);
                int key_slash = (klen > 0u && norm_key[klen - 1u] == '/');
                if (!is_url_like(raw_val) && !has_scheme(raw_val)) {
                    free(raw_val);
                    if (add_or_replace_entry(out_entries, out_n, out_cap, norm_key, NULL, 1) != 0)
                        return -1;
                } else {
                    char* addr = resolve_against_dir(base_dir, raw_val);
                    free(raw_val);
                    if (!addr) { free(norm_key); return -1; }
                    size_t alen = strlen(addr);
                    if (key_slash && (alen == 0u || addr[alen - 1u] != '/')) {
                        free(addr);
                        if (add_or_replace_entry(out_entries, out_n, out_cap, norm_key, NULL, 1) != 0)
                            return -1;
                    } else {
                        if (add_or_replace_entry(out_entries, out_n, out_cap, norm_key, addr, 0) != 0)
                            return -1;
                    }
                }
            } else {
                if (jskip_value(jp, 0) != 0) { free(norm_key); return -1; }
                if (add_or_replace_entry(out_entries, out_n, out_cap, norm_key, NULL, 1) != 0)
                    return -1;
            }
        }

        jskip(jp);
        if (jp->pos >= jp->len) return -1;
        if (jp->s[jp->pos] == '}') { jp->pos++; break; }
        if (jp->s[jp->pos] != ',') {
            set_err(jp->err, jp->err_cap, "import map: expected ',' or '}'");
            return -1;
        }
        jp->pos++;
    }
    if (*out_n > 1u)
        qsort(*out_entries, *out_n, sizeof(ImapEntry), cmp_entry_desc);
    return 0;
}

static void free_entries(ImapEntry* entries, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(entries[i].key);
        free(entries[i].addr);
    }
    free(entries);
}

void dyn_importmap_free(dyn_importmap_t* map)
{
    if (!map) return;
    free_entries(map->imports, map->nimports);
    for (size_t i = 0; i < map->nscopes; i++) {
        free(map->scopes[i].prefix);
        free_entries(map->scopes[i].entries, map->scopes[i].nentries);
    }
    free(map->scopes);
    free(map->base_dir);
    free(map);
}

dyn_importmap_t* dyn_importmap_parse(const char* json, size_t json_len,
                                     const char* base_dir,
                                     char* err_buf, size_t err_cap)
{
    if (!json) {
        set_err(err_buf, err_cap, "import map: NULL JSON input");
        return NULL;
    }
    dyn_importmap_t* map = (dyn_importmap_t*)calloc(1, sizeof(*map));
    if (!map) return NULL;
    map->base_dir = normalize_posix_path(base_dir ? base_dir : "");
    if (!map->base_dir) { dyn_importmap_free(map); return NULL; }

    JParse jp = { json, json_len, 0, err_buf, err_cap };
    jskip(&jp);
    if (jp.pos >= jp.len || jp.s[jp.pos] != '{') {
        set_err(err_buf, err_cap, "import map: top-level value must be a JSON object");
        dyn_importmap_free(map);
        return NULL;
    }
    jp.pos++;
    jskip(&jp);
    if (jp.pos < jp.len && jp.s[jp.pos] == '}') {
        jp.pos++;
        return map;
    }

    for (;;) {
        char* key = jparse_string(&jp);
        if (!key) { dyn_importmap_free(map); return NULL; }
        jskip(&jp);
        if (jp.pos >= jp.len || jp.s[jp.pos] != ':') {
            free(key);
            set_err(err_buf, err_cap, "import map: expected ':'");
            dyn_importmap_free(map);
            return NULL;
        }
        jp.pos++;

        if (strcmp(key, "imports") == 0) {
            free(key);
            if (parse_specifier_map(&jp, map->base_dir, &map->imports, &map->nimports, &map->icap) != 0) {
                dyn_importmap_free(map);
                return NULL;
            }
        } else if (strcmp(key, "scopes") == 0) {
            free(key);
            jskip(&jp);
            if (jp.pos >= jp.len || jp.s[jp.pos] != '{') {
                set_err(err_buf, err_cap, "import map: \"scopes\" must be a JSON object");
                dyn_importmap_free(map);
                return NULL;
            }
            jp.pos++;
            jskip(&jp);
            if (jp.pos < jp.len && jp.s[jp.pos] == '}') {
                jp.pos++;
            } else {
                for (;;) {
                    char* raw_scope = jparse_string(&jp);
                    if (!raw_scope) { dyn_importmap_free(map); return NULL; }
                    jskip(&jp);
                    if (jp.pos >= jp.len || jp.s[jp.pos] != ':') {
                        free(raw_scope);
                        set_err(err_buf, err_cap, "import map: expected ':' after scope key");
                        dyn_importmap_free(map);
                        return NULL;
                    }
                    jp.pos++;
                    char* norm_scope = resolve_against_dir(map->base_dir, raw_scope);
                    free(raw_scope);
                    if (!norm_scope) { dyn_importmap_free(map); return NULL; }

                    ImapEntry* s_entries = NULL;
                    size_t s_n = 0, s_cap = 0;
                    if (parse_specifier_map(&jp, map->base_dir, &s_entries, &s_n, &s_cap) != 0) {
                        free(norm_scope);
                        free_entries(s_entries, s_n);
                        dyn_importmap_free(map);
                        return NULL;
                    }
                    if (map->nscopes >= map->scap) {
                        size_t nc = (map->scap == 0u) ? 4u : (map->scap * 2u);
                        if (nc > SIZE_MAX / sizeof(ImapScope)) {
                            free(norm_scope);
                            free_entries(s_entries, s_n);
                            dyn_importmap_free(map);
                            return NULL;
                        }
                        ImapScope* p = (ImapScope*)realloc(map->scopes, nc * sizeof(ImapScope));
                        if (!p) {
                            free(norm_scope);
                            free_entries(s_entries, s_n);
                            dyn_importmap_free(map);
                            return NULL;
                        }
                        map->scopes = p;
                        map->scap = nc;
                    }
                    size_t plen = strlen(norm_scope);
                    ImapScope* sc = &map->scopes[map->nscopes++];
                    sc->prefix = norm_scope;
                    sc->prefix_len = plen;
                    sc->is_prefix = (plen > 0u && norm_scope[plen - 1u] == '/');
                    sc->entries = s_entries;
                    sc->nentries = s_n;
                    sc->cap = s_cap;

                    jskip(&jp);
                    if (jp.pos >= jp.len) { dyn_importmap_free(map); return NULL; }
                    if (jp.s[jp.pos] == '}') { jp.pos++; break; }
                    if (jp.s[jp.pos] != ',') {
                        set_err(err_buf, err_cap, "import map: expected ',' or '}' in scopes");
                        dyn_importmap_free(map);
                        return NULL;
                    }
                    jp.pos++;
                }
            }
        } else {
            free(key);
            if (jskip_value(&jp, 0) != 0) {
                set_err(err_buf, err_cap, "import map: invalid JSON value");
                dyn_importmap_free(map);
                return NULL;
            }
        }

        jskip(&jp);
        if (jp.pos >= jp.len) {
            set_err(err_buf, err_cap, "import map: unexpected end of JSON");
            dyn_importmap_free(map);
            return NULL;
        }
        if (jp.s[jp.pos] == '}') { jp.pos++; break; }
        if (jp.s[jp.pos] != ',') {
            set_err(err_buf, err_cap, "import map: expected ',' or '}'");
            dyn_importmap_free(map);
            return NULL;
        }
        jp.pos++;
    }

    jskip(&jp);
    if (jp.pos != jp.len) {
        set_err(err_buf, err_cap, "import map: trailing characters after JSON object");
        dyn_importmap_free(map);
        return NULL;
    }
    if (map->nscopes > 1u)
        qsort(map->scopes, map->nscopes, sizeof(ImapScope), cmp_scope_desc);
    return map;
}

int dyn_importmap_merge(dyn_importmap_t* dst, const dyn_importmap_t* src)
{
    if (!dst || !src) return IMAP_ERR_INVAL;
    for (size_t i = 0; i < src->nimports; i++) {
        const ImapEntry* e = &src->imports[i];
        int exists = 0;
        for (size_t j = 0; j < dst->nimports; j++) {
            if (dst->imports[j].key_len == e->key_len && memcmp(dst->imports[j].key, e->key, e->key_len) == 0) {
                exists = 1;
                break;
            }
        }
        if (exists) continue;
        char* k = xstrdup_n(e->key, e->key_len);
        char* a = e->addr ? xstrdup_n(e->addr, e->addr_len) : NULL;
        if (!k || (e->addr && !a)) { free(k); free(a); return IMAP_ERR_NOMEM; }
        if (add_or_replace_entry(&dst->imports, &dst->nimports, &dst->icap, k, a, e->is_null) != 0)
            return IMAP_ERR_NOMEM;
    }
    if (dst->nimports > 1u)
        qsort(dst->imports, dst->nimports, sizeof(ImapEntry), cmp_entry_desc);

    for (size_t i = 0; i < src->nscopes; i++) {
        const ImapScope* ss = &src->scopes[i];
        ImapScope* ds = NULL;
        for (size_t j = 0; j < dst->nscopes; j++) {
            if (dst->scopes[j].prefix_len == ss->prefix_len
                && memcmp(dst->scopes[j].prefix, ss->prefix, ss->prefix_len) == 0) {
                ds = &dst->scopes[j];
                break;
            }
        }
        if (!ds) {
            if (dst->nscopes >= dst->scap) {
                size_t nc = (dst->scap == 0u) ? 4u : (dst->scap * 2u);
                if (nc > SIZE_MAX / sizeof(ImapScope)) return IMAP_ERR_NOMEM;
                ImapScope* p = (ImapScope*)realloc(dst->scopes, nc * sizeof(ImapScope));
                if (!p) return IMAP_ERR_NOMEM;
                dst->scopes = p;
                dst->scap = nc;
            }
            ds = &dst->scopes[dst->nscopes++];
            memset(ds, 0, sizeof(*ds));
            ds->prefix = xstrdup_n(ss->prefix, ss->prefix_len);
            if (!ds->prefix) return IMAP_ERR_NOMEM;
            ds->prefix_len = ss->prefix_len;
            ds->is_prefix = ss->is_prefix;
        }
        for (size_t k = 0; k < ss->nentries; k++) {
            const ImapEntry* e = &ss->entries[k];
            int exists = 0;
            for (size_t m = 0; m < ds->nentries; m++) {
                if (ds->entries[m].key_len == e->key_len && memcmp(ds->entries[m].key, e->key, e->key_len) == 0) {
                    exists = 1;
                    break;
                }
            }
            if (exists) continue;
            char* kc = xstrdup_n(e->key, e->key_len);
            char* ac = e->addr ? xstrdup_n(e->addr, e->addr_len) : NULL;
            if (!kc || (e->addr && !ac)) { free(kc); free(ac); return IMAP_ERR_NOMEM; }
            if (add_or_replace_entry(&ds->entries, &ds->nentries, &ds->cap, kc, ac, e->is_null) != 0)
                return IMAP_ERR_NOMEM;
        }
        if (ds->nentries > 1u)
            qsort(ds->entries, ds->nentries, sizeof(ImapEntry), cmp_entry_desc);
    }
    if (dst->nscopes > 1u)
        qsort(dst->scopes, dst->nscopes, sizeof(ImapScope), cmp_scope_desc);
    return IMAP_OK;
}

static int resolve_imports_match(const char* norm_spec, size_t nlen, int is_as_url,
                                 const ImapEntry* entries, size_t nentries,
                                 char** out_resolved, char* err_buf, size_t err_cap)
{
    for (size_t i = 0; i < nentries; i++) {
        const ImapEntry* e = &entries[i];
        if (e->key_len == nlen && memcmp(e->key, norm_spec, nlen) == 0) {
            if (e->is_null || !e->addr) {
                set_err(err_buf, err_cap, "import map: specifier resolution was blocked by a null entry");
                return IMAP_ERR_BLOCKED;
            }
            *out_resolved = xstrdup_n(e->addr, e->addr_len);
            return *out_resolved ? IMAP_OK : IMAP_ERR_NOMEM;
        }
        if (e->is_prefix && nlen > e->key_len && memcmp(norm_spec, e->key, e->key_len) == 0) {
            if (e->is_null || !e->addr) {
                set_err(err_buf, err_cap, "import map: specifier prefix resolution was blocked by a null entry");
                return IMAP_ERR_BLOCKED;
            }
            const char* after = norm_spec + e->key_len;
            char* resolved = resolve_against_dir(e->addr, after);
            if (!resolved) return IMAP_ERR_NOMEM;
            if (strncmp(resolved, e->addr, e->addr_len) != 0) {
                free(resolved);
                set_err(err_buf, err_cap, "import map: resolved address backtracked above its prefix");
                return IMAP_ERR_BACKTRACK;
            }
            *out_resolved = resolved;
            return IMAP_OK;
        }
    }
    (void)is_as_url;
    return 1;
}

int dyn_importmap_resolve(const dyn_importmap_t* map,
                          const char* base_script,
                          const char* specifier,
                          char** out_resolved,
                          char* err_buf, size_t err_cap)
{
    if (!specifier || !out_resolved) return IMAP_ERR_INVAL;
    *out_resolved = NULL;

    if (strncmp(specifier, "dyna:", 5) == 0) {
        *out_resolved = xstrdup(specifier);
        return *out_resolved ? IMAP_OK : IMAP_ERR_NOMEM;
    }

    char* base_norm = base_script ? normalize_posix_path(base_script) : xstrdup("");
    if (!base_norm) return IMAP_ERR_NOMEM;
    char* base_dir = dir_of_path(base_norm);
    if (!base_dir) { free(base_norm); return IMAP_ERR_NOMEM; }

    char* as_url = is_url_like(specifier) ? resolve_against_dir(base_dir, specifier) : NULL;
    const char* norm_spec = as_url ? as_url : specifier;
    size_t nlen = strlen(norm_spec);
    size_t blen = strlen(base_norm);

    if (map) {
        for (size_t i = 0; i < map->nscopes; i++) {
            const ImapScope* sc = &map->scopes[i];
            int match = (sc->prefix_len == blen && memcmp(sc->prefix, base_norm, blen) == 0)
                || (sc->is_prefix && blen >= sc->prefix_len && memcmp(base_norm, sc->prefix, sc->prefix_len) == 0);
            if (!match) continue;
            int rc = resolve_imports_match(norm_spec, nlen, as_url != NULL,
                                           sc->entries, sc->nentries,
                                           out_resolved, err_buf, err_cap);
            if (rc <= 0) {
                free(as_url);
                free(base_dir);
                free(base_norm);
                return rc;
            }
        }
        int rc = resolve_imports_match(norm_spec, nlen, as_url != NULL,
                                       map->imports, map->nimports,
                                       out_resolved, err_buf, err_cap);
        if (rc <= 0) {
            free(as_url);
            free(base_dir);
            free(base_norm);
            return rc;
        }
    }

    free(base_dir);
    free(base_norm);
    if (as_url) {
        *out_resolved = as_url;
        return IMAP_OK;
    }
    snprintf(err_buf, err_cap, "unmapped bare specifier '%s'", specifier);
    return IMAP_ERR_UNMAPPED;
}
