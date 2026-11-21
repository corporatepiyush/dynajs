function lib_init(   i) {
    WORD = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_"
    U8HIGH = "[\200-\377]"
    U8CONT = "[\200-\277]"
    U8FOUR = "[\360-\367]"
    UWS = "\302\240|\357\273\277|\342\200[\200-\212\250\251\257]|\342\201\237|\343\200\200|\341\232\200"
}

function iw(c) { return c != "" && index(WORD, c) > 0 }
function in_(c, set) { return c != "" && index(set, c) > 0 }
function pc(s, p) { return p > 1 ? substr(s, p - 1, 1) : "" }
function ch(s, p) { return substr(s, p, 1) }
function wb(s, p) { return !iw(pc(s, p)) }
function we(s, p) { return !iw(ch(s, p)) }
function trim(s) { sub(/^\s+/, "", s); sub(/\s+$/, "", s); return s }
function ere_esc(s) { gsub(/[.*+?^${}()|[\]\\]/, "\\\\&", s); return s }

function u16len(s,   t, n) {
    if (s !~ U8HIGH) return length(s)
    t = s
    gsub(U8CONT, "", t)
    n = length(t)
    return n + gsub(U8FOUR, "&", t)
}
function u16head(s, n,   i, u, c, L) {
    if (s !~ U8HIGH) return substr(s, 1, n)
    L = length(s)
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        if (c ~ U8CONT) continue
        u += (c ~ U8FOUR) ? 2 : 1
        if (u > n) return substr(s, 1, i - 1)
    }
    return s
}
function win(s, from, n) { return from < 1 ? "" : u16head(substr(s, from, n * 4), n) }
function blank(seg) {
    return sprintf("%*s", UNITS ? u16len(seg) : length(seg), "")
}

function norm_snip(s) {
    if (s ~ U8HIGH) gsub(UWS, " ", s)
    gsub(/\s+/, " ", s)
    sub(/^ /, "", s)
    sub(/ $/, "", s)
    return u16head(s, 200)
}

function scan(s, re, P, M,   A, S, n, i, off) {
    split("", P)
    split("", M)
    if (s == "") return 0
    n = split(s, A, re, S)
    off = 1
    for (i = 1; i < n; i++) {
        off += length(A[i])
        P[i] = off
        M[i] = S[i]
        off += length(S[i])
    }
    return n - 1
}

function lines_of(s, L, LS,   n, i, off) {
    split("", L)
    split("", LS)
    n = split(s, L, "\n")
    if (n == 0) { n = 1; L[1] = "" }
    off = 1
    for (i = 1; i <= n; i++) { LS[i] = off; off += length(L[i]) + 1 }
    return n
}
function line_at(LS, n, off,   lo, hi, m) {
    lo = 1
    hi = n
    while (lo < hi) {
        m = int((lo + hi + 1) / 2)
        if (LS[m] <= off) lo = m
        else hi = m - 1
    }
    return lo
}


function blanknl(x,   a, n, i, o) {
    if (!index(x, "\n")) return blank(x)
    n = split(x, a, "\n")
    o = blank(a[1])
    for (i = 2; i <= n; i++) o = o "\n" blank(a[i])
    return o
}
function mask(s, units,   A, S, K, n, i, k, t, c, L, out) {
    if (!index(s, "/") && !index(s, "\"") && !index(s, "'")) return s
    UNITS = units
    n = split(s, A, @/\/\*([^*]|\*+[^*\/])*(\*+\/|\**$)|\/\/[^\n]*|"([^"\\\n]|\\(\n+|.))*(\\$|")?|'([^'\\\n]|\\(\n+|.))*(\\$|')?/, S)
    for (i = 1; i < n; i++) {
        t = S[i]
        c = substr(t, 1, 1)
        if (c == "/") t = blanknl(t)
        else {
            L = length(t)
            if (L > 1 && substr(t, L) == c && closed(t, c)) t = c blanknl(substr(t, 2, L - 2)) c
            else t = c blanknl(substr(t, 2))
        }
        K[++k] = A[i]
        K[++k] = t
    }
    K[++k] = A[n]
    out = ""
    for (i = 1; i <= k; i++) out = out K[i]
    return out
}
function closed(t, c) {
    if (!index(t, "\\")) return 1
    if (c == "\"") return t ~ /^"([^"\\]|\\(.|\n))*"$/
    return t ~ /^'([^'\\]|\\(.|\n))*'$/
}

function split_fns(code,   O, C, T, n, m, i, j, k, depth, lastTop, off, cur, cname, open) {
    split("", FN_NAME)
    split("", FN_OPEN)
    split("", FN_CLOSE)
    split("", FN_PARAMS)
    split("", FN_HDR)
    NFN = 0
    lastTop = 1
    off = 1
    n = split(code, O, "{")
    for (i = 1; i <= n; i++) {
        if (i > 1) {
            if (depth == 0) {
                cur = fn_header(substr(code, lastTop, off - 1 - lastTop))
                if (cur) { cname = HDR_NAME; open = off - 1 }
            }
            depth++
        }
        m = split(O[i], C, "}")
        if (!m) { off++; continue }
        for (j = 1; j <= m; j++) {
            if (j > 1 && --depth <= 0) {
                depth = 0
                if (cur) {
                    NFN++
                    FN_NAME[NFN] = cname
                    FN_OPEN[NFN] = open
                    FN_CLOSE[NFN] = off - 1
                    cur = 0
                }
                lastTop = off
            }
            if (depth == 0 && index(C[j], ";")) {
                k = split(C[j], T, ";")
                lastTop = off + length(C[j]) - length(T[k])
            }
            off += length(C[j]) + 1
        }
    }
}
function fn_header(hdr,   rest, name, k) {
    if (!index(hdr, "(") || hdr !~ /\)[ \t\n\r\f\v]*$/ || !match(hdr, /[A-Za-z_][A-Za-z0-9_]*\s*\(([^()]|\([^()]*\))*\)\s*(__attribute__\s*\(\(([^()]|\([^()]*\))*\)\)\s*)*$/)) return 0
    rest = substr(hdr, RSTART)
    match(rest, /^[A-Za-z_][A-Za-z0-9_]*/)
    name = substr(rest, 1, RLENGTH)
    if (hdr ~ /=\s*$/ || name ~ /^(if|for|while|switch|return|sizeof)$/) return 0
    k = index(rest, "(")
    FN_PARAMS[NFN + 1] = substr(rest, k + 1, paren_end(rest, k) - k - 1)
    FN_HDR[NFN + 1] = trim(hdr)
    HDR_NAME = name
    return 1
}
function paren_end(s, i,   w, A, S, n, k, d, pos) {
    for (w = 64; ; w *= 4) {
        n = split(substr(s, i, w), A, /[()]/, S)
        d = 0
        pos = i
        for (k = 1; k < n; k++) {
            pos += length(A[k])
            if (S[k] == "(") d++
            else if (--d == 0) return pos
            pos++
        }
        if (i + w > length(s)) return 0
    }
}
function close_paren(s, i,   w, A, S, n, k, d, pos, c) {
    for (w = 64; ; w *= 4) {
        n = split(substr(s, i, w), A, /[();{}]/, S)
        d = 0
        pos = i
        for (k = 1; k < n; k++) {
            pos += length(A[k])
            c = S[k]
            if (c == "(") d++
            else if (c == ")") { if (--d == 0) return pos }
            else if (d <= 1) return 0
            pos++
        }
        if (i + w > length(s)) return 0
    }
}
function brace_end(s, i,   w, A, S, n, k, d, pos) {
    for (w = 64; ; w *= 4) {
        n = split(substr(s, i, w), A, /[{}]/, S)
        d = 0
        pos = i
        for (k = 1; k < n; k++) {
            pos += length(A[k])
            if (S[k] == "{") d++
            else if (--d == 0) return pos
            pos++
        }
        if (i + w > length(s)) return 0
    }
}
function index_from(s, t, from,   p, W, w) {
    for (w = 4096; ; w *= 4) {
        W = substr(s, from, w)
        p = index(W, t)
        if (p) return from + p - 1
        if (from + w > length(s)) return 0
    }
}
