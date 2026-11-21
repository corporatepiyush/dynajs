function rules_init() {
    GL["^src/.*\\.[ch]$"] = @/^src\/.*\.[ch]$/
    GL["^src/fuzz/"] = @/^src\/fuzz\//
    GL["^src/modules/libc/libc-event-loop\\.c$"] = @/^src\/modules\/libc\/libc-event-loop\.c$/
    GL["^src/(modules/[^/]+|types)/[^/]+\\.d\\.ts$"] = @/^src\/(modules\/[^\/]+|types)\/[^\/]+\.d\.ts$/
    GL["^tests/.*\\.(js|mjs)$"] = @/^tests\/.*\.(js|mjs)$/
    GL["^tests/agent/"] = @/^tests\/agent\//
    GL["^tests/.*\\.(js|mjs|sh)$"] = @/^tests\/.*\.(js|mjs|sh)$/
    GL["^tests/lib/services\\.js$|^tests/agent/"] = @/^tests\/lib\/services\.js$|^tests\/agent\//
    GL["^\\.agent-work/.*\\.(sh|bash)$"] = @/^\.agent-work\/.*\.(sh|bash)$/
    GL["/(export|orig|[^/]*\\.bak|base|cutbase[^/]*|keep[^/]*|rec-[^/]*|dry[^/]*|b2)/"] = @/\/(export|orig|[^\/]*\.bak|base|cutbase[^\/]*|keep[^\/]*|rec-[^\/]*|dry[^\/]*|b2)\//
    GL["^tests/.*\\.js$"] = @/^tests\/.*\.js$/
    GL["^tests/lib/services\\.js$"] = @/^tests\/lib\/services\.js$/
    GL["^tests/(lib/dyn-isweep\\.h|.*_isweep\\.c)$"] = @/^tests\/(lib\/dyn-isweep\.h|.*_isweep\.c)$/
    GL["(\\.(sh|bash)$|^(src|tests|tools|bench|examples)/.*\\.(c|h|js|mjs|cjs)$)"] = @/(\.(sh|bash)$|^(src|tests|tools|bench|examples)\/.*\.(c|h|js|mjs|cjs)$)/
    GL["^tools/(sweep\\.awk|sweep/[a-z-]+\\.(awk|dat))$|^tests/agent/"] = @/^tools\/(sweep\.awk|sweep\/[a-z-]+\.(awk|dat))$|^tests\/agent\//
    GL["^\\.agent-work/(manual-run/)?[^/]+\\.(sh|bash)$"] = @/^\.agent-work\/(manual-run\/)?[^\/]+\.(sh|bash)$/
    GL["\\.(sh|bash)$"] = @/\.(sh|bash)$/
    GL["(^|/)(docker|android)/|^tests/ctest/linux|Dockerfile"] = @/(^|\/)(docker|android)\/|^tests\/ctest\/linux|Dockerfile/
    GL["(\\.(sh|bash)$|^tools/.*\\.(js|mjs)$|^tests/.*\\.(js|mjs)$)"] = @/(\.(sh|bash)$|^tools\/.*\.(js|mjs)$|^tests\/.*\.(js|mjs)$)/
    GL["^tools/(sweep\\.awk|sweep/[a-z-]+\\.(awk|dat))$|(^|/)(docker|android)/|Dockerfile"] = @/^tools\/(sweep\.awk|sweep\/[a-z-]+\.(awk|dat))$|(^|\/)(docker|android)\/|Dockerfile/
    GL["\\.(sh|bash|js|mjs)$"] = @/\.(sh|bash|js|mjs)$/
    GL["^tools/(sweep\\.awk|sweep/[a-z-]+\\.(awk|dat))$"] = @/^tools\/(sweep\.awk|sweep\/[a-z-]+\.(awk|dat))$/
    GL["^tools/(.*\\.(js|mjs)|agent/.*\\.(sh|bash))$"] = @/^tools\/(.*\.(js|mjs)|agent\/.*\.(sh|bash))$/
    GL["/wait-for\\.sh$"] = @/\/wait-for\.sh$/
    GL["^(src|tools|tests|examples|bench)/|^README\\.md$|^build\\.sh$|\\.d\\.ts$"] = @/^(src|tools|tests|examples|bench)\/|^README\.md$|^build\.sh$|\.d\.ts$/
    GL["^src/(core/ds|modules/structures)/.*\\.[ch]$"] = @/^src\/(core\/ds|modules\/structures)\/.*\.[ch]$/
    GL["^(tests|tools)/.*\\.(sh|bash|tsv)$"] = @/^(tests|tools)\/.*\.(sh|bash|tsv)$/
    GL["^(src|tests|tools|examples|bench|docker)/.*\\.(c|h|js|mjs|ts|sh|bash|tsv|json|toml|ya?ml|txt|py)$|^[^/]+\\.(sh|js|ts|c|h)$"] = @/^(src|tests|tools|examples|bench|docker)\/.*\.(c|h|js|mjs|ts|sh|bash|tsv|json|toml|ya?ml|txt|py)$|^[^\/]+\.(sh|js|ts|c|h)$/
}

function file_set(path, raw) {
    FPATH = path
    R = raw
    ISC = path ~ /\.[ch]$/
    ISSH = path ~ /\.(sh|bash)$/
    HAVE_C = HAVE_RL = HAVE_CL = HAVE_FNS = HAVE_LOW = HAVE_HD = 0
}
function need_code() {
    if (!HAVE_C) { C = ISC ? mask(R, 1) : R; HAVE_C = 1 }
}
function need_rl() {
    if (!HAVE_RL) { NRL = lines_of(R, RL, LSR); HAVE_RL = 1 }
}
function need_cl() {
    if (!HAVE_CL) { need_code(); NCL = lines_of(C, CL, LSC); HAVE_CL = 1 }
}
function need_fns() {
    if (!HAVE_FNS) {
        need_code()
        if (ISC) split_fns(C)
        else NFN = 0
        HAVE_FNS = 1
    }
}
function rline(off) { need_rl(); return line_at(LSR, NRL, off) }
function cline(off) { need_cl(); return line_at(LSC, NCL, off) }
function rtext(ln) { need_rl(); return (ln in RL) ? RL[ln] : "" }

function push_finding(ln, snip) {
    NF_++
    FF_RULE[NF_] = CUR
    FF_LINE[NF_] = ln
    FF_SNIP[NF_] = norm_snip(snip)
}
function hit_c(off,   ln) { ln = cline(off); push_finding(ln, rtext(ln)) }
function hit_r(off,   ln) { ln = rline(off); push_finding(ln, rtext(ln)) }
function hit_fn(off, note,   ln) {
    ln = cline(off)
    push_finding(ln, note != "" ? trim(rtext(ln)) "  [" note "]" : rtext(ln))
}

function fn_at(idx,   lo, hi, m, best) {
    need_fns()
    lo = 1
    hi = NFN
    best = 0
    while (lo <= hi) {
        m = int((lo + hi) / 2)
        if (FN_OPEN[m] <= idx) { best = m; lo = m + 1 }
        else hi = m - 1
    }
    return (best && idx <= FN_CLOSE[best]) ? best : 0
}
function fn_body(i) { return substr(C, FN_OPEN[i], FN_CLOSE[i] - FN_OPEN[i] + 1) }
function fn_scope(idx,   f) { f = fn_at(idx); return f ? fn_body(f) : C }

function lb_hits(s, re, set,   P, M, n, i) {
    n = scan(s, re, P, M)
    NH = 0
    split("", HP)
    split("", HM)
    for (i = 1; i <= n; i++) {
        if (in_(pc(s, P[i]), set)) continue
        HP[++NH] = P[i]
        HM[NH] = M[i]
    }
    return NH
}
function lb_first(s, re, set,   P, M, n, i) {
    n = scan(s, re, P, M)
    for (i = 1; i <= n; i++) if (!in_(pc(s, P[i]), set)) return P[i]
    return 0
}

function r_A01(   i, ln) {
    need_code()
    lb_hits(C, @/alloca\s*\(/, WORD ".>")
    for (i = 1; i <= NH; i++) {
        ln = cline(HP[i])
        if (rtext(ln) !~ /^\s*#\s*define($|[^A-Za-z0-9_])/) hit_c(HP[i])
    }
}
function r_A02(   P, M, n, i, p, s0, name, he, semi, q, q1, q2, s, e, last, tail) {
    n = scan(R, @/(printf|JS_Throw[A-Za-z0-9_]*)\s*\(/, P, M)
    last = 0
    for (i = 1; i <= n; i++) {
        p = P[i]
        he = p + length(M[i])
        for (s0 = p; s0 > 1 && index(WORD, substr(R, s0 - 1, 1)); s0--) ;
        if (substr(M[i], 1, 6) == "printf") {
            name = substr(R, s0, p - s0)
            if (name != "" && name != "s" && name != "n" && name != "sn" && name != "f" && name != "d") continue
            p = s0
        } else if (s0 != p) continue
        if (p <= last) continue
        semi = index_from(R, ";", he)
        if (!semi) semi = length(R) + 1
        for (q = he; q < semi; q = q1 + 1) {
            q1 = index_from(R, "\"", q)
            if (!q1 || q1 >= semi) break
            q2 = index_from(R, "\"", q1 + 1)
            if (!q2) break
            s = substr(R, q1 + 1, q2 - q1 - 1)
            if (s !~ /%(l?d|i)/) continue
            e = index_from(R, ";", q2 + 1)
            if (!e) continue
            tail = substr(R, q2 + 1, e - q2)
            if (tail ~ /,\s*(strlen|sizeof)\s*\(?[A-Za-z0-9_.>[:space:]-]*\)?\s*\)\s*;$/) {
                hit_r(p)
                last = e
                break
            }
        }
    }
}
function simple_c(re, set,   i) {
    need_code()
    lb_hits(C, re, set)
    for (i = 1; i <= NH; i++) hit_c(HP[i])
}
function r_A03(   P, M, n, i, p, j, pre, s) {
    need_code()
    n = scan(C, @/=\s*(strlen|strnlen|read|write|recv|send|recvfrom|sendto|pread|pwrite|ftell|lseek|ftello)\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        j = P[i] > 240 ? P[i] - 240 : 1
        pre = substr(C, j, P[i] - j)
        if (!match(pre, /(int|unsigned(\s+int)?|int32_t|uint32_t|short|uint16_t)\s+[A-Za-z0-9_]+\s*$/)) continue
        p = j + RSTART - 1
        if (p > 1 && index(WORD, substr(C, p - 1, 1))) continue
        hit_c(p)
    }
}
function r_A07(   P, M, n, i, p) {
    need_code()
    n = scan(C, @/#[ \t]*if[ \t]+0/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i] + length(M[i])
        if (iw(substr(C, p, 1))) continue
        for (p = P[i] - 1; p >= 1 && (substr(C, p, 1) == " " || substr(C, p, 1) == "\t"); p--) ;
        if (p < 1 || substr(C, p, 1) == "\n") hit_c(p + 1)
    }
}
function assert_side(s,   L, i, c) {
    if (index(s, "++")) return 1
    L = length(s)
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        if (c == "-" && substr(s, i + 1, 1) == "-" && substr(s, i + 2, 1) != ">") return 1
        if (c == "=" && !in_(pc(s, i), "=!<>+-*/%&|^") && substr(s, i + 1, 1) != "=") return 1
    }
    return 0
}
function r_A09(   i, m, a, b) {
    need_code()
    lb_hits(C, @/assert\s*\(([^;()]|\(([^;()]|\([^;()]*\))*\))*\)\s*;/, WORD)
    for (i = 1; i <= NH; i++) {
        m = HM[i]
        a = index(m, "(")
        b = m
        sub(/\)\s*;$/, "", b)
        if (assert_side(substr(b, a + 1))) hit_c(HP[i])
    }
}
function c_lit_len(s,   L, i, n, c, k) {
    L = length(s)
    for (i = 1; i <= L; i++) {
        n++
        if (substr(s, i, 1) != "\\") continue
        c = substr(s, ++i, 1)
        if (c == "x") { while (i < L && substr(s, i + 1, 1) ~ /^[0-9a-fA-F]$/) i++ }
        else if (c ~ /^[0-7]$/) { for (k = 0; k < 2 && i < L && substr(s, i + 1, 1) ~ /^[0-7]$/; k++) i++ }
    }
    return n
}
function r_A10(   P, M, n, i, p, m, func_, rest, lit, L, num) {
    n = scan(R, @/(strn(case)?cmp|memcmp)\s*\(\s*([^,;"]+,\s*"([^"\\\n]|\\[^\n])*"|"([^"\\\n]|\\[^\n])*"\s*,\s*[^,;"]+)\s*,\s*[0-9]+\s*\)/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        m = M[i]
        if (!wb(R, p)) continue
        match(m, /^[a-z]+/)
        func_ = substr(m, 1, RLENGTH)
        rest = substr(m, index(m, "\""))
        match(rest, /^"([^"\\\n]|\\[^\n])*"/)
        lit = substr(rest, 2, RLENGTH - 2)
        match(m, /[0-9]+\s*\)$/)
        num = substr(m, RSTART) + 0
        L = c_lit_len(lit)
        if (func_ == "memcmp" ? (num < L || num > L + 1) : num < L) hit_r(p)
    }
}
function r_A11(   i, m, a) {
    need_code()
    lb_hits(C, @/open(at)?\s*\(([^;()]|\([^;()]*\))*\)/, WORD ".>")
    for (i = 1; i <= NH; i++) {
        m = HM[i]
        a = substr(m, index(m, "(") + 1)
        a = substr(a, 1, length(a) - 1)
        if (a !~ /(^|[^A-Za-z0-9_])O_[A-Z]/ || index(a, "O_CLOEXEC")) continue
        if (tolower(fn_scope(HP[i])) ~ /cloexec/) continue
        hit_c(HP[i])
    }
}
function r_A12(   i, n, Q) {
    need_code()
    n = lb_hits(C, @/(socket|accept|pipe|socketpair)\s*\(/, WORD ".>")
    for (i = 1; i <= n; i++) Q[i] = HP[i]
    for (i = 1; i <= n; i++) if (tolower(fn_scope(Q[i])) !~ /cloexec|sock_cloexec/) hit_c(Q[i])
}
function in_win32(idx,   i, line, k, cond, has, neg, top, W, N, t, j) {
    need_code()
    if (!index(C, "_WIN32")) return 0
    need_cl()
    top = 0
    for (i = 1; i <= NCL && LSC[i] < idx; i++) {
        line = CL[i]
        if (!index(line, "#") || !match(line, /^[ \t]*#[ \t]*(ifdef|ifndef|if|elif|else|endif)/)) continue
        if (iw(substr(line, RLENGTH + 1, 1))) continue
        k = substr(line, 1, RLENGTH)
        sub(/^[ \t]*#[ \t]*/, "", k)
        cond = substr(line, RLENGTH + 1)
        has = cond ~ /(^|[^A-Za-z0-9_])_WIN32($|[^A-Za-z0-9_])/
        neg = has && (k == "ifndef" || cond ~ /!\s*defined\s*\(?\s*_WIN32/)
        if (k == "if" || k == "ifdef" || k == "ifndef") { top++; W[top] = has && !neg; N[top] = neg }
        else if (k == "elif") { if (top) { W[top] = has && !neg; N[top] = 0 } }
        else if (k == "else") { if (top) { W[top] = N[top]; N[top] = 0 } }
        else if (k == "endif" && top) top--
    }
    for (j = 1; j <= top; j++) if (W[j]) return 1
    return 0
}
function r_A13(   i, n, Q) {
    need_code()
    if (C !~ /localtime|gmtime|ctime|asctime|getpw|getgr|gethost|inet_ntoa|ttyname|getlogin/) return
    n = lb_hits(C, @/(localtime|gmtime|ctime|asctime|getpwnam|getpwuid|getgrnam|getgrgid|gethostbyname|gethostbyaddr|inet_ntoa|ttyname|getlogin)\s*\(/, WORD ".>")
    for (i = 1; i <= n; i++) Q[i] = HP[i]
    for (i = 1; i <= n; i++) if (!in_win32(Q[i])) hit_c(Q[i])
}
function r_A14() { simple_c(@/(rand|srand|random|srandom|drand48|lrand48)\s*\(/, WORD ".>") }
function stmt_start(idx,   i, c, j, s, line) {
    i = idx - 1
    while (i >= 1 && substr(C, i, 1) ~ /^\s$/) i--
    if (i < 1) return 1
    c = substr(C, i, 1)
    if (index(";{}:", c)) return 1
    j = i - 4 > 1 ? i - 4 : 1
    s = substr(C, j, i - j + 1)
    if (s ~ /(^|[^A-Za-z0-9_])else$/) return 1
    if (c != ")") return 0
    line = CL[cline(i)]
    return line ~ /^\s*(\}\s*)?(else\s+)?(if|while|for)($|[^A-Za-z0-9_])/
}
function r_A15(   P, M, n, i, p, j, pre) {
    need_code()
    n = scan(C, @/JS_(Call|CallConstructor|Invoke|GetProperty|GetPropertyStr|GetPropertyUint32|GetPropertyInt64|GetPropertyValue|Eval|EvalFunction|EvalThis|NewObject[A-Za-z0-9_]*|NewArray|NewString[A-Za-z0-9_]*|NewError|NewCFunction[A-Za-z0-9_]*|ToString|ToObject|GetGlobalObject|ReadObject|PromiseResult|GetException)\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        j = P[i] > 200 ? P[i] - 200 : 1
        pre = substr(C, j, P[i] - j)
        if (!match(pre, /(^|\n)[ \t]*(\(void\)\s*)?$/)) continue
        if (substr(pre, RSTART, 1) != "\n" && j > 1) continue
        p = j + RSTART - 1
        if (substr(C, p, 1) == "\n") p++
        if (stmt_start(p)) hit_c(p)
    }
}
function a16_freed(body, re, set, POS,   P, M, n, i, v) {
    split("", POS)
    n = scan(body, re, P, M)
    for (i = 1; i <= n; i++) {
        if (in_(pc(body, P[i]), set)) continue
        v = M[i]
        sub(/^[^(]*\(\s*([A-Za-z0-9_]+\s*,\s*)?/, "", v)
        sub(/\s*\)$/, "", v)
        if (!(v in POS)) POS[v] = P[i]
    }
}
function r_A16(   f, body, P, M, n, i, p, m, v, func_, js, kinds, order, no, k, j, found, pre, BARE, JSF) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (!index(body, "alloc") && !index(body, "strdup") && !index(body, "strndup")) continue
        if (!index(body, "free")) continue
        n = scan(body, @/(js_malloc[A-Za-z0-9_]*|js_realloc[A-Za-z0-9_]*|js_strdup[A-Za-z0-9_]*|js_strndup|malloc|calloc|realloc|strdup|strndup)\s*\(/, P, M)
        split("", kinds)
        no = 0
        for (i = 1; i <= n; i++) {
            j = P[i] > 400 ? P[i] - 400 : 1
            pre = substr(body, j, P[i] - j)
            if (!match(pre, /[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*=\s*(\([^()]*\)\s*)?$/)) continue
            p = j + RSTART - 1
            if (p > 1 && index(WORD, substr(body, p - 1, 1))) continue
            match(substr(pre, RSTART), /^[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?/)
            v = substr(body, p, RLENGTH)
            func_ = M[i]
            sub(/\s*\($/, "", func_)
            js = index(func_, "js_") == 1 ? "js" : "libc"
            if (!(v in kinds)) { kinds[v] = js; order[++no] = v }
            else if (kinds[v] != js) kinds[v] = "mixed"
        }
        if (!no) continue
        a16_freed(body, @/free\s*\(\s*[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*\)/, WORD ".>", BARE)
        a16_freed(body, @/js_free[A-Za-z0-9_]*\s*\(\s*[A-Za-z0-9_]+\s*,\s*[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*\)/, WORD, JSF)
        for (k = 1; k <= no; k++) {
            v = order[k]
            if (kinds[v] == "mixed") continue
            if (kinds[v] == "js") found = (v in BARE) ? BARE[v] : 0
            else found = (v in JSF) ? JSF[v] : 0
            if (found) hit_fn(FN_OPEN[f] + found - 1, v (kinds[v] == "js" ? " from js_* alloc, freed by free()" : " from libc alloc, freed by js_free()"))
        }
    }
}
function a32_frees(body, re, v,   P, M, T, n, i, j, m, s) {
    n = scan(body, re, P, M)
    for (i = 1; i <= n; i++) {
        s = M[i]
        sub(/^[^,]*,/, "", s)
        m = split(s, T, /[^A-Za-z0-9_>-]+/)
        for (j = 1; j <= m; j++) if (T[j] == v) return 1
    }
    return 0
}
function r_A32(   f, body, P, M, n, i, v, k, own, told) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (!index(body, "CString") && !index(body, "dyn_nat_cstring")) continue
        if (!index(body, "js_str") && !index(body, "js_malloc") && !index(body, "js_realloc")) continue
        n = scan(body, @/[A-Za-z_][A-Za-z0-9_]*(->[A-Za-z0-9_]+)?\s*=[^=;{}][^;{}]*;/, P, M)
        split("", own)
        split("", told)
        for (i = 1; i <= n; i++) {
            k = M[i] ~ /(^|[^A-Za-z0-9_])js_(strdup|strndup|malloc|mallocz|realloc)[A-Za-z0-9_]*\s*\(/ ? 1 : 0
            if (M[i] ~ /(^|[^A-Za-z0-9_])(JS_ToCString(Len)?|JS_AtomToCString|dyn_nat_cstring[A-Za-z0-9_]*)\s*\(/) k += 2
            if (!k) continue
            v = M[i]
            sub(/\s*=.*/, "", v)
            own[v] = or(own[v] + 0, k)
            if (own[v] == 3 && !(v in told) && !(a32_frees(body, @/JS_FreeCString\s*\([^;]*;/, v) && a32_frees(body, @/js_free[A-Za-z0-9_]*\s*\([^;]*;/, v))) {
                told[v] = 1
                hit_fn(FN_OPEN[f] + P[i] - 1, v " is filled by both a js allocator and JS_ToCString: one release call is wrong")
            }
        }
    }
}

function find_lb(s, re, set,   off, p) {
    off = 0
    while (match(substr(s, off + 1), re)) {
        p = off + RSTART
        if (!in_(pc(s, p), set)) return p
        off = p
    }
    return 0
}
function unsigned_decl(t, VARS, add,   P, M, n, i, p, e, head, rest, opts, no, k, o, name, c, q) {
    if (add) n = scan(t, @/(size_t|unsigned|uint(8|16|32|64)_t|uintptr_t)/, P, M)
    else n = scan(t, @/(ssize_t|int|long|int(8|16|32|64)_t|off_t|intptr_t|ptrdiff_t|double|float)/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (!wb(t, p)) continue
        e = p + length(M[i])
        rest = substr(t, e, 400)
        no = 0
        if (add && M[i] == "unsigned") {
            if (match(rest, /^\s+long\s+long/)) opts[++no] = RLENGTH
            if (match(rest, /^\s+int/)) opts[++no] = RLENGTH
            if (match(rest, /^\s+long/)) opts[++no] = RLENGTH
            if (match(rest, /^\s+char/)) opts[++no] = RLENGTH
            if (match(rest, /^\s+short/)) opts[++no] = RLENGTH
        }
        opts[++no] = 0
        for (k = 1; k <= no; k++) {
            o = substr(rest, opts[k] + 1)
            if (add) { if (!match(o, /^\s+[A-Za-z_][A-Za-z0-9_]*/)) continue }
            else if (!match(o, /^\s+\**[A-Za-z_][A-Za-z0-9_]*/)) continue
            name = substr(o, 1, RLENGTH)
            sub(/^\s+\**/, "", name)
            c = substr(o, RLENGTH + 1)
            sub(/^\s+/, "", c)
            if (c == "" || in_(substr(c, 1, 1), ",;=)[")) {
                if (add) VARS[name] = 1
                else delete VARS[name]
                break
            }
        }
    }
}
function r_A19(   f, body, vars, P, M, n, i, p, v, hp, hv, nh, a, b, na, nb, AP, AV, BP, BV, last, e, AE, BE, m, j) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (!index(body, "0") || (!index(body, "<") && !index(body, ">"))) continue
        split("", vars)
        na = nb = 0
        n = scan(body, @/(<|>=)\s*0/, P, M)
        for (i = 1; i <= n; i++) {
            e = P[i] + length(M[i])
            if (in_(ch(body, e), WORD ".")) continue
            for (p = P[i] - 1; p >= 1 && substr(body, p, 1) ~ /^\s$/; p--) ;
            j = p
            for (; p >= 1 && index(WORD, substr(body, p, 1)); p--) ;
            v = substr(body, p + 1, j - p)
            p++
            if (v !~ /^[A-Za-z_]/ || in_(pc(body, p), WORD ".>)")) continue
            AP[++na] = p
            AV[na] = v
            AE[na] = e
        }
        n = scan(body, @/0\s*>\s*[A-Za-z_][A-Za-z0-9_]*/, P, M)
        for (i = 1; i <= n; i++) {
            p = P[i]
            e = p + length(M[i])
            if (in_(pc(body, p), WORD ".") || in_(ch(body, e), WORD "(")) continue
            match(M[i], /[A-Za-z_][A-Za-z0-9_]*$/)
            BP[++nb] = p
            BV[nb] = substr(M[i], RSTART)
            BE[nb] = e
        }
        if (!(na + nb)) continue
        unsigned_decl(FN_PARAMS[f], vars, 1)
        unsigned_decl(body, vars, 1)
        unsigned_decl(FN_PARAMS[f], vars, 0)
        unsigned_decl(body, vars, 0)
        if (length(vars) == 0) continue
        a = b = 1
        last = 0
        while (a <= na || b <= nb) {
            if (b > nb || (a <= na && AP[a] < BP[b])) { p = AP[a]; v = AV[a]; e = AE[a]; a++ }
            else { p = BP[b]; v = BV[b]; e = BE[b]; b++ }
            if (p < last) continue
            last = e
            if (v in vars) hit_fn(FN_OPEN[f] + p - 1, v " is unsigned")
        }
    }
}
function r_A20(   f, body, p) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (!index(body, "fork") || !lb_first(body, @/v?fork\s*\(/, WORD ".>")) continue
        p = lb_first(body, @/exit\s*\(/, WORD ".>")
        if (p) hit_fn(FN_OPEN[f] + p - 1, "")
    }
}
function r_A21(   f, body, P, M, n, i, v) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (!index(body, "->current_exception")) continue
        if (body ~ /=\s*[A-Za-z0-9_>.-]*current_exception_is_uncatchable($|[^A-Za-z0-9_])/ && body ~ /current_exception_is_uncatchable\s*=($|[^=])/) continue
        n = scan(body, @/->current_exception\s*=\s*[A-Za-z_][A-Za-z0-9_]*\s*;/, P, M)
        for (i = 1; i <= n; i++) {
            v = M[i]
            sub(/^[^=]*=\s*/, "", v)
            sub(/\s*;$/, "", v)
            if (v ~ /^JS_[A-Z_]+$/) continue
            if (body !~ ("(^|[^A-Za-z0-9_])" v "\\s*=\\s*[A-Za-z0-9_>.-]*->current_exception\\s*;")) continue
            hit_fn(FN_OPEN[f] + P[i] - 1, "restores " v " without current_exception_is_uncatchable")
        }
    }
}
function r_A22(   P, M, n, i, m, a, b, f) {
    need_code()
    if (!index(C, "->u.cfunc.c_function.")) return
    n = scan(C, @/[A-Za-z0-9_]+->u\.cfunc\.c_function\.[A-Za-z0-9_]+\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        m = M[i]
        match(m, /^[A-Za-z0-9_]+/)
        a = substr(m, 1, RLENGTH)
        sub(/\s*\($/, "", m)
        match(m, /[A-Za-z0-9_]+$/)
        b = substr(m, RSTART)
        if (a == "mf_cf" || b == "f_f" || b == "f_f_f") continue
        f = fn_at(P[i])
        if (f && FN_NAME[f] ~ /^(js_call_c_function|js_call_cfunc_generic|js_c_function_data_call|js_iterator_step)$/) continue
        hit_c(P[i])
    }
}
function r_A23(   i, e, n, Q) {
    need_code()
    n = lb_hits(C, @/JS_FreeValue(RT)?\s*\(\s*[A-Za-z0-9_]+\s*,\s*JS_(Call|CallConstructor|Invoke)[A-Za-z0-9_]*\s*\(/, WORD)
    for (i = 1; i <= n; i++) {
        e = index_from(C, ";", HP[i])
        if (!e || win(C, e, 160) !~ /(^|[^A-Za-z0-9_])(JS_Has(Uncatchable)?Exception|dyn_exc_drop)($|[^A-Za-z0-9_])/) hit_c(HP[i])
    }
}
function r_A27(   i, n, Q, QM, he, e, seg, A, na, k, after, blk, re) {
    need_code()
    n = lb_hits(C, @/dyn_res_wrap\s*\(/, WORD)
    for (i = 1; i <= n; i++) { Q[i] = HP[i]; QM[i] = HM[i] }
    for (i = 1; i <= n; i++) {
        he = Q[i] + length(QM[i])
        e = index_from(C, ";", he)
        if (!e) continue
        seg = substr(C, he, e - he)
        if (!sub(/\)\s*$/, "", seg)) continue
        na = split(seg, A, ",")
        if (na < 5) continue
        for (k = 1; k <= na; k++) A[k] = trim(A[k])
        after = win(C, e + 1, 320)
        if (!match(after, /^\s*if\s*\(\s*JS_IsException\s*\(\s*[A-Za-z0-9_]+\s*\)\s*\)\s*/)) continue
        blk = substr(after, RLENGTH + 1)
        if (match(blk, /^(\{[^}]*\}|[^;]*;)/)) blk = substr(blk, 1, RLENGTH)
        else continue
        re = "(^|[^A-Za-z0-9_])([A-Za-z0-9_]*(free|unref|close|destroy|release)|" ere_esc(A[5]) ")\\s*\\(\\s*" ere_esc(A[4]) "\\s*[,)]"
        if (blk ~ re) hit_c(Q[i])
    }
}
function r_A28(   P, M, n, i, p, m, v, fnm, he, e, after, end, j, a, b, c, s0, pre) {
    need_code()
    if (!index(C, "js_malloc") && !index(C, "js_mallocz") && !index(C, "js_realloc")) return
    n = scan(C, @/js_(malloc|mallocz|realloc)\s*\(\s*(ctx|c)\s*,/, P, M)
    for (i = 1; i <= n; i++) {
        s0 = P[i] > 300 ? P[i] - 300 : 1
        pre = substr(C, s0, P[i] - s0)
        if (!match(pre, /[A-Za-z0-9_]+\s*=\s*(\([^()]*\)\s*)?$/)) continue
        p = s0 + RSTART - 1
        if (!wb(C, p)) continue
        match(substr(pre, RSTART), /^[A-Za-z0-9_]+/)
        v = substr(C, p, RLENGTH)
        m = M[i]
        sub(/\s*\(\s*(ctx|c)\s*,$/, "", m)
        fnm = m
        he = P[i] + length(M[i])
        e = index_from(C, ";", he)
        if (!e) continue
        after = substr(C, e + 1, 4000)
        if (!match(after, "^[[:space:]\\\\]*if\\s*\\(\\s*" v "\\s*\\)")) continue
        end = e + 1 + RLENGTH
        j = end
        while (j <= length(C) && substr(C, j, 1) ~ /^[[:space:]\\]$/) j++
        c = substr(C, j, 1)
        if (c == "{") {
            b = brace_end(C, j)
            b = b ? b + 1 : length(C) + 1
        } else {
            b = index_from(C, ";", j)
            b = b ? b + 1 : 1
        }
        a = b > j ? substr(C, j, b - j) : ""
        if (fnm == "js_realloc" ? a ~ /^\{?[[:space:]\\]*[][A-Za-z0-9_>.-]+\s*=\s*[A-Za-z0-9_]+\s*;/ : a ~ /(^|[^A-Za-z0-9_])goto($|[^A-Za-z0-9_])|TC_EXIT_CODE|tc_pending/) hit_c(p)
    }
}
function r_A29(   i, n, Q, f) {
    need_code()
    n = lb_hits(C, @/js_(malloc|mallocz|realloc)\s*\(\s*(ctx|c)\s*,/, WORD ".>")
    for (i = 1; i <= n; i++) Q[i] = HP[i]
    for (i = 1; i <= n; i++) {
        f = fn_at(Q[i])
        if (f && FN_NAME[f] ~ /presize|_try_|_opt_|optional|speculat|_hint|_prefetch|_warm/) hit_c(Q[i])
    }
}
function r_A30(   P, M, n, i, v, e) {
    need_code()
    n = scan(C, @/[A-Za-z0-9_]+\s*=\s*dyn_fiber_start\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        if (!wb(C, P[i])) continue
        match(M[i], /^[A-Za-z0-9_]+/)
        v = substr(M[i], 1, RLENGTH)
        e = index_from(C, ";", P[i])
        if (!e || win(C, e, 260) !~ ("(^|[^A-Za-z0-9_])JS_IsException\\s*\\(\\s*" v "\\s*\\)")) hit_c(P[i])
    }
}
function r_A31(   i, n, Q, p, k, j, line, name, s, q, rest, pre, got, tail) {
    need_code()
    need_cl()
    n = lb_hits(C, @/js_loop_run_posts\s*\(/, WORD)
    for (i = 1; i <= n; i++) Q[i] = HP[i]
    for (i = 1; i <= n; i++) {
        p = Q[i]
        j = p - 8 > 1 ? p - 8 : 1
        if (substr(C, j, p - j) ~ /(^|[^A-Za-z0-9_])int\s+$/) continue
        name = ""
        for (k = cline(p); k >= 1 && name == ""; k--) {
            line = CL[k]
            if (LSC[k] + length(line) >= p) line = substr(C, LSC[k], p - LSC[k])
            if (line !~ /^[A-Za-z_].*\)\s*$/) continue
            s = line
            got = ""
            q = 1
            while (match(substr(s, q), /[A-Za-z0-9_]+\s*\(/)) {
                tail = substr(s, q + RSTART - 1, RLENGTH)
                j = q + RSTART - 1
                if (j > 1 && !iw(pc(s, j)) && substr(s, 2, j - 2) !~ /[;=]/) {
                    sub(/\s*\($/, "", tail)
                    got = tail
                    break
                }
                q = j + RLENGTH
            }
            name = got
        }
        if (name == "js_loop_run_posts" || name == "js_std_loop_wait_posts") continue
        if (win(C, p, 200) !~ /JS_HasUncatchableException|goto\s+done/) hit_c(p)
    }
}
function r_C07(   P, M, n, i, c, o) {
    n = scan(R, @/\/\*\*/, P, M)
    for (i = 1; i <= n; i++) {
        c = index_from(R, "*/", P[i] + 3)
        o = index_from(R, "/**", P[i] + 3)
        if (!c || (o && o < c)) hit_r(P[i])
    }
}
function dts_dup(s, start,   w, A, S, n, i, c, seen, depth, pd, m, k, st, pos) {
    for (w = 2048; ; w *= 8) {
        n = split(substr(s, start, w), A, /[(){}\n]/, S)
        depth = 1
        pd = 0
        split("", seen)
        pos = start
        for (i = 1; i < n; i++) {
            pos += length(A[i])
            c = S[i]
            if (c == "(") pd++
            else if (c == ")") pd--
            else if (c == "{") depth++
            else if (c == "}") { if (--depth == 0) return 0 }
            else if (depth == 1 && pd == 0) {
                m = substr(s, pos + 1, 400)
                if (match(m, /^[ \t]*(readonly[ \t]+)?(static[ \t]+)?(readonly[ \t]+)?[A-Za-z_$][A-Za-z0-9_$]*\??[ \t]*:/)) {
                    k = substr(m, 1, RLENGTH)
                    sub(/\??[ \t]*:$/, "", k)
                    st = k ~ /(^|[ \t])static[ \t]/ ? "static " : ""
                    match(k, /[A-Za-z_$][A-Za-z0-9_$]*$/)
                    k = st substr(k, RSTART)
                    if (k in seen) return 1
                    seen[k] = 1
                }
            }
            pos++
        }
        if (start + w > length(s)) return 0
    }
}
function r_C08(   P, M, n, i, p, ts, have) {
    n = scan(R, @/(^|\n)[ \t]*(export\s+)?(declare\s+)?(abstract\s+)?(class|interface)\s+[A-Za-z_$][A-Za-z0-9_$]*[^{;\n]*\{/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (substr(M[i], 1, 1) == "\n") p++
        if (!have) { ts = mask(R, 0); have = 1 }
        if (dts_dup(ts, P[i] + length(M[i]))) hit_r(p)
    }
}
function r_C04(   p, e, q, m) {
    p = index(R, "/**")
    while (p) {
        e = index_from(R, "*/", p + 3)
        if (!e) break
        m = substr(R, p, e + 2 - p)
        if (gsub(/\n/, "\n", m) >= 2) hit_r(p)
        p = index_from(R, "/**", e + 2)
    }
}
function r_C05(   p, e, q, m1, m2, k, c, L, ws, a, b, low) {
    p = index(R, "/**")
    L = length(R)
    while (p) {
        e = index_from(R, "*/", p + 3)
        if (!e) break
        m1 = substr(R, p + 3, e - p - 3)
        q = e + 2
        while (q <= L && substr(R, q, 1) ~ /^\s$/) q++
        a = index_from(R, ";", q)
        b = index_from(R, "{", q)
        k = (a && b) ? (a < b ? a : b) : (a ? a : b)
        if (!k) break
        m2 = substr(R, q, k - q)
        low = tolower(m1)
        if (low ~ /(^|[^a-z0-9_])throws?($|[^a-z0-9_])([^.;]*[^.;a-z0-9_])?(i\/o|eio|enoent|errno|network|connect[a-z0-9_]*|read|write|open[a-z0-9_]*|socket|disk|server|peer|timeout)($|[^a-z0-9_])/ && low !~ /(^|[^a-z0-9_])reject/ && m2 ~ /\)\s*:\s*Promise\s*</ && low !~ /(^|[^a-z0-9_])(synchronously|sync)($|[^a-z0-9_])/) hit_r(p)
        p = index_from(R, "/**", k + 1)
    }
}
function r_F19(   P, M, n, i, p, m, q, body, before, j, r, name) {
    need_code()
    n = scan(C, @/((writeFile|appendFile|makeDir|mkdir)\s*\(\s*|(symlink|link|rename|copyFile)\s*\(\s*[^,()\n]+,\s*)("[^"'\n]+"|'[^"'\n]+')/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        m = M[i]
        if (!wb(C, p)) continue
        q = substr(m, length(m), 1)
        body = substr(m, 1, length(m) - 1)
        match(body, /[^"']*$/)
        body = substr(body, RSTART)
        if (body ~ /^([\/$~]|\.\.?\/)/) continue
        j = p - 24 > 1 ? p - 24 : 1
        before = substr(C, j, p - j)
        if (match(before, /[A-Za-z0-9_]+\.\s*$/)) {
            name = substr(before, RSTART)
            sub(/\.\s*$/, "", name)
            if (name !~ /^(os|fs|file|std|sys|F)$/) continue
        }
        hit_c(p)
    }
}
function r_E04(   P, M, n, i, p, na, nb, AP, AM, BP, BM, a, b, last, m, num) {
    need_code()
    n = scan(C, @/setTimeout\s*\(\s*(r|res|resolve|done|ok|wake)\s*,\s*[0-9]+\s*\)/, P, M)
    for (i = 1; i <= n; i++) if (wb(C, P[i])) { AP[++na] = P[i]; AM[na] = M[i] }
    n = scan(C, @/(os\.)?(sleep|delay|wait)\s*\(\s*[0-9]+\s*\)/, P, M)
    for (i = 1; i <= n; i++) if (!in_(pc(C, P[i]), WORD ".")) { BP[++nb] = P[i]; BM[nb] = M[i] }
    a = b = 1
    while (a <= na || b <= nb) {
        if (b > nb || (a <= na && AP[a] < BP[b])) { p = AP[a]; m = AM[a]; a++ }
        else { p = BP[b]; m = BM[b]; b++ }
        if (p < last) continue
        last = p + length(m)
        match(m, /[0-9]+\s*\)$/)
        num = substr(m, RSTART) + 0
        if (num >= 200) hit_c(p)
    }
}
function r_E05(   P, M, n, i, p, h, e, rest, num, last, cut, seg, k, ln, off, len, c2) {
    need_code()
    n = scan(C, @/(Server\.(listen|create|bind)|listen[A-Za-z0-9_]*|bind|serve|create[A-Za-z0-9_]*Server|new\s+[A-Za-z0-9_]*Server)\s*\(\s*/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        h = M[i]
        if (p < last) continue
        if (h ~ /^(listen|bind|serve)/ && !wb(C, p)) continue
        e = p + length(h)
        num = ""
        if (substr(C, e, 1) == "{") {
            rest = substr(C, e + 1, 4000)
            if (match(rest, /[}\n]/)) rest = substr(rest, 1, RSTART - 1)
            off = 0
            while (match(substr(rest, off + 1), /port\s*:\s*/)) {
                k = off + RSTART
                len = RLENGTH
                seg = substr(C, e + k + len, 8)
                if (wb(rest, k) && match(seg, /^[0-9]+/) && RLENGTH >= 4 && RLENGTH <= 5 && !iw(substr(seg, RLENGTH + 1, 1))) {
                    num = substr(seg, 1, RLENGTH)
                    last = e + k + len + RLENGTH
                    break
                }
                off = k
            }
        } else {
            seg = substr(C, e, 8)
            if (match(seg, /^[0-9]+/) && RLENGTH >= 4 && RLENGTH <= 5 && !iw(substr(seg, RLENGTH + 1, 1))) {
                num = substr(seg, 1, RLENGTH)
                last = e + RLENGTH
            }
        }
        if (num == "" || num + 0 < 1024 || num + 0 > 65535) continue
        ln = cline(p)
        if (rtext(ln) !~ /^\s*(\/\/|\*|#)/) hit_c(p)
    }
}
function r_F20(   i, n, P, M, hasbang, zsh, ok, ln, p, e, rest, na, AP, AZ, k, j, t, line) {
    need_rl()
    ok = substr(R, 1, 80) ~ /^#!\s*(\/usr\/bin\/env\s+bash|\/opt\/homebrew\/bin\/bash)($|[^A-Za-z0-9_])/
    split("", AP)
    for (i = 1; i <= NRL; i++) {
        line = RL[i]
        if (substr(line, 1, 2) == "#!" && match(line, /^#!.*[^A-Za-z0-9_]zsh/)) {
            k = RLENGTH
            while (k && iw(substr(line, k + 1, 1))) {
                if (match(substr(line, 1, k - 1), /^#!.*[^A-Za-z0-9_]zsh/)) k = RLENGTH
                else k = 0
            }
            if (k) { AP[LSR[i]] = k; AZ[LSR[i]] = 1 }
        }
    }
    n = scan(R, @/rsync/, P, M)
    for (i = 1; i <= n; i++) if (wb(R, P[i]) && we(R, P[i] + 5) && !(P[i] in AP)) AP[P[i]] = 5
    n = scan(R, @/for\s+[A-Za-z0-9_]+\s+in\s+\$\{?[A-Za-z_][A-Za-z0-9_]*\}?/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (!wb(R, p)) continue
        e = p + length(M[i])
        rest = substr(R, e, 200)
        if (rest ~ /^\s*;/ || rest ~ /^[ \t\r\f\v]*(\n|$)/ || rest ~ /^\s+do($|[^A-Za-z0-9_])/) AP[p] = length(M[i])
    }
    na = asorti(AP, P, "@ind_num_asc")
    e = 0
    for (i = 1; i <= na; i++) {
        p = P[i] + 0
        if (p < e) continue
        e = p + AP[p]
        if (!ok || (p in AZ)) hit_r(p)
    }
}
function r_F21(   P, M, n, i, p, ln) {
    need_code()
    if (R !~ /from\s+["'][^"']*lib\/services\.js["']/) return
    n = scan(C, @/55432|56379/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (!wb(C, p) || !we(C, p + 5)) continue
        ln = cline(p)
        if (rtext(ln) !~ /^\s*(\/\/|\*)/) hit_c(p)
    }
}
function r_F25(   P, M, n, i) {
    n = scan(R, @/(v?fork|forkpty)\s*\(/, P, M)
    for (i = 1; i <= n; i++) if (wb(R, P[i])) hit_r(P[i])
}
function san_weak_asan(which, val,   A, n, i, e, k, v, floor) {
    n = split(val, A, /[:,]/)
    for (i = 1; i <= n; i++) {
        e = index(A[i], "=")
        if (!e) continue
        k = substr(A[i], 1, e - 1)
        sub(/^[^A-Za-z_]+/, "", k)
        v = substr(A[i], e + 1)
        if (k ~ /^(detect_leaks|leak_check_at_exit|halt_on_error|detect_stack_use_after_return|detect_odr_violation|detect_container_overflow|alloc_dealloc_mismatch|new_delete_type_mismatch|poison_heap|replace_str|replace_intrin|intercept_[A-Za-z0-9_]+|report_globals|handle_segv|check_printf|exitcode)$/ && v ~ /^(0|false)$/) return 1
        floor = k == "malloc_context_size" ? 30 : k == "quarantine_size_mb" ? 256 : k == "thread_local_quarantine_size_kb" ? 1024 : k == "redzone" ? 16 : 0
        if (floor && v ~ /^[0-9]+$/ && v + 0 < floor) return 1
        if (k == "suppressions" && !(which == "LSAN" && v ~ /(^|\/)tests\/asan_suppressions\.txt($|\$\{)/)) return 1
    }
    return 0
}
function san_weak_tsan(val,   A, n, i, e, k, v) {
    n = split(val, A, /[[:space:]:,]+/)
    for (i = 1; i <= n; i++) {
        e = index(A[i], "=")
        if (!e) continue
        k = substr(A[i], 1, e - 1)
        v = substr(A[i], e + 1)
        if ((k ~ /^report_[A-Za-z0-9_]+$/ || k ~ /^(detect_deadlocks|report_bugs|exitcode)$/) && v ~ /^(0|false)$/) return 1
        if (k == "suppressions" || (k == "ignore_noninstrumented_modules" && v ~ /^(1|true)$/)) return 1
    }
    return 0
}
function sanweak(   P, M, n, i, p, h, e, rest, last, which, val, weak, len, q, end) {
    n = scan(R, @/(ASAN|LSAN|UBSAN|MSAN|HWASAN|TSAN)_OPTIONS|-detect_leaks=0|-fsanitize-recover=|-fsanitize-(ignorelist|blacklist)=|-fno-sanitize=|__lsan_(disable|ignore_object|register_root_region)\s*\(|no_sanitize(_address|_undefined)?|LSAN_IGNORE_OBJECT/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        h = M[i]
        if (p < last) continue
        e = p + length(h)
        weak = 0
        if (h ~ /_OPTIONS$/) {
            if (!wb(R, p) || iw(ch(R, e))) continue
            rest = substr(R, e, 4000)
            if (!match(rest, /^["'`]?[ \t]*[:=][ \t]*/)) continue
            len = RLENGTH
            val = substr(rest, len + 1)
            which = h
            sub(/_OPTIONS$/, "", which)
            if (which == "TSAN") {
                q = substr(val, 1, 1)
                if ((q == "\"" || q == "'" || q == "`") && match(substr(val, 2), /^[^"'`\n]*/) && substr(val, RLENGTH + 2, 1) == q) {
                    end = RLENGTH
                    last = e + len + end + 2
                    weak = san_weak_tsan(substr(val, 2, end))
                } else {
                    match(val, /^[^[:space:]"'`;)]*/)
                    val = substr(val, 1, RLENGTH)
                    last = e + len + length(val)
                    weak = san_weak_tsan(val)
                }
            } else {
                q = substr(val, 1, 1)
                if (q == "\"" || q == "'" || q == "`") { val = substr(val, 2); len++ }
                match(val, /^[^[:space:]"'`;)]*/)
                val = substr(val, 1, RLENGTH)
                last = e + len + length(val)
                weak = san_weak_asan(which, val)
            }
        } else if (h == "-detect_leaks=0") {
            if (in_(pc(R, p), WORD "-") || iw(ch(R, e))) continue
            weak = 1
            last = e
        } else if (h ~ /^__lsan_/) {
            if (!wb(R, p)) continue
            weak = 1
            last = e
        } else if (h ~ /^(no_sanitize|LSAN_IGNORE)/) {
            if (!wb(R, p) || iw(ch(R, e))) continue
            weak = 1
            last = e
        } else {
            weak = 1
            last = e
        }
        if (weak) hit_r(p)
    }
}
function r_F23() { sanweak() }
function r_F24() { sanweak() }
function r_F01(   m) {
    if (R ~ /^#!\s*\/bin\/bash($|[^A-Za-z0-9_])/) hit_r(1)
}
function r_F02(   P, M, n, i, p) {
    need_code()
    n = scan(C, @/(^|\n)\s*(setopt|unsetopt|zmodload|autoload\s+-U)|\$\{\([^)[:space:]]+\)|print\s+-P/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (M[i] ~ /(setopt|zmodload|autoload\s+-U)$/) {
            if (iw(ch(C, p + length(M[i])))) continue
            if (substr(M[i], 1, 1) == "\n") p++
        } else if (substr(M[i], 1, 5) == "print") {
            if (!wb(C, p) || iw(ch(C, p + length(M[i])))) continue
        }
        hit_c(p)
    }
}
function r_F03(   i, n, Q, QM, m) {
    need_code()
    n = lb_hits(C, @/seq\s+(-[A-Za-z0-9_]+\s+[^[:space:]]+\s+)*([0-9]+\s+)?([0-9]+\s+)?[0-9]{6,}/, WORD)
    for (i = 1; i <= n; i++) { Q[i] = HP[i]; QM[i] = HM[i] }
    for (i = 1; i <= n; i++) {
        m = QM[i]
        if (iw(ch(C, Q[i] + length(m)))) continue
        match(m, /[0-9]+$/)
        if (substr(m, RSTART) + 0 >= 100000) hit_c(Q[i])
    }
}
function r_F04() { simple_c(@/head\s+(-n\s*-[0-9]+|--lines=-[0-9]+)/, WORD) }
function r_F05(   i, n, Q, p, off, rest, toks, ends, nt, k, got) {
    need_code()
    n = lb_hits(C, @/sed\s+/, WORD)
    for (i = 1; i <= n; i++) Q[i] = HP[i] "\t" length(HM[i])
    for (i = 1; i <= n; i++) {
        split(Q[i], toks, "\t")
        p = toks[1]
        off = p + toks[2]
        nt = 0
        while (1) {
            rest = substr(C, off, 200)
            if (!match(rest, /^-[a-zA-Z]+/)) break
            k = RLENGTH
            ends[++nt] = off + k
            if (!match(substr(rest, k + 1), /^\s+/)) break
            off += k + RLENGTH
        }
        got = 0
        for (k = nt; k >= 1 && !got; k--) {
            if (substr(C, ends[k] - 1, 1) != "i") continue
            rest = substr(C, ends[k], 400)
            if (rest ~ /^\s+(-e($|[^A-Za-z0-9_])|-E($|[^A-Za-z0-9_])|['"][^'"[:space:]]*[\/|#,!])/) got = 1
        }
        if (got) hit_c(p)
    }
}
function r_F06(   P, M, n, i, p, j, c) {
    n = scan(R, @/\/tmp/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        c = pc(R, p)
        if (in_(c, WORD ".$/{}-")) continue
        if (c == "\"" || c == "'" || c == "`") {
            j = p - 2
            while (j >= 1 && substr(R, j, 1) ~ /^\s$/) j--
            if (j >= 1 && substr(R, j, 1) == "+") continue
        }
        if (ch(R, p + 4) != "/" && iw(ch(R, p + 4))) continue
        hit_r(p)
    }
}
function r_F07(   i, line, p, last, k, P, M, n, pos, e, bang) {
    need_cl()
    split("", bang)
    for (i = 1; i <= NCL; i++) {
        line = CL[i]
        if (substr(line, 1, 2) != "#!") continue
        k = 0
        pos = 0
        while ((e = index(substr(line, pos + 1), "python"))) {
            pos += e
            if (!iw(pc(line, pos))) k = pos + 6
        }
        if (k) bang[LSC[i]] = k - 1
    }
    n = scan(C, @/python3?/, P, M)
    last = 0
    for (i = 1; i <= NCL; i++) if (LSC[i] in bang) { hit_c(LSC[i]); }
    for (i = 1; i <= n; i++) {
        p = P[i]
        k = cline(p)
        if ((LSC[k] in bang) && p < LSC[k] + bang[LSC[k]]) continue
        if (in_(pc(C, p), WORD ".-")) continue
        e = p + length(M[i])
        if (win(C, e, 400) ~ /^\s+(-[A-Za-z]|[^[:space:]]+\.py($|[^A-Za-z0-9_]))/) hit_c(p)
    }
}
function r_F08(   P, M, n, i, p) {
    n = scan(R, @/(^|\n)[ \t]*(local|export|declare|readonly|echo|printf)([^A-Za-z0-9_\n][^\n]*)?\$\([^\n]*\n[^\n]*\$\?|(local|export|declare|readonly)\s+[A-Za-z0-9_]+=\$\([^\n]*\)\s*;[^\n]*\$\?|\$\([^\n]*\)\s*\|[^\n]*;\s*[A-Za-z0-9_]+=\$\?/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (substr(M[i], 1, 1) == "\n") p++
        hit_r(p)
    }
}
function status_after_subst(line,   s, i, L, c, two, d, cur, seg, sep, n, k, q, sub_, j) {
    if (line ~ /^\s*#/) return 0
    s = line
    gsub(/'[^']*'/, "''", s)
    gsub(/\$\(\(([^()]|\([^()]*\))*\)\)/, "0", s)
    L = length(s)
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        two = substr(s, i, 2)
        if (two == "$(") { d++; cur = cur two; i++; continue }
        if (c == "(" && d > 0) { d++; cur = cur c; continue }
        if (c == ")" && d > 0) { d--; cur = cur c; continue }
        if (d == 0 && (two == "&&" || two == "||")) { seg[++n] = cur; sep[n] = two; cur = ""; i++; continue }
        if (d == 0 && c == ";") { seg[++n] = cur; sep[n] = ";"; cur = ""; continue }
        cur = cur c
    }
    seg[++n] = cur
    for (k = 1; k <= n; k++) {
        q = index(seg[k], "$?")
        if (!q) continue
        sub_ = index(seg[k], "$(")
        if (sub_ && sub_ < q) return 1
        for (j = 1; j < k; j++) {
            if (!index(seg[j], "$(")) continue
            if (j == k - 1 && sep[j] == ";" && seg[j] ~ /^\s*[A-Za-z_][A-Za-z0-9_]*="?\$\(([^()]|\([^()]*\))*\)"?\s*$/ && (seg[j] ~ /="\$/) == (seg[j] ~ /\)"\s*$/)) continue
            return 1
        }
    }
    return 0
}
function r_F16(   i) {
    need_rl()
    for (i = 1; i <= NRL; i++) if (index(RL[i], "$?") && status_after_subst(RL[i])) hit_r(LSR[i])
}
function r_F10(   i, n, Q) {
    need_code()
    n = lb_hits(C, @/grep\s+(-[a-zA-Z]*\s+)*-[a-zA-Z]*P/, WORD)
    for (i = 1; i <= n; i++) hit_c(HP[i])
}
function r_F11(   i, n) {
    need_code()
    n = lb_hits(C, @/date[^\n|;]*\+[^[:space:]|;]*%N/, WORD)
    for (i = 1; i <= n; i++) if (!iw(ch(C, HP[i] + 4))) hit_c(HP[i])
}
function r_F12(   i, n, Q, QM) {
    need_code()
    n = lb_hits(C, @/stat\s+-c/, WORD)
    for (i = 1; i <= n; i++) { Q[i] = HP[i]; QM[i] = HM[i] }
    for (i = 1; i <= n; i++) if (!iw(ch(C, Q[i] + length(QM[i]))) && CL[cline(Q[i])] !~ /stat\s+-f/) hit_c(Q[i])
}
function r_F13(   i, n, Q, QM) {
    need_code()
    n = lb_hits(C, @/find[^\n|;]*[[:space:]]-printf/, WORD)
    for (i = 1; i <= n; i++) if (!iw(ch(C, HP[i] + 4)) && !iw(ch(C, HP[i] + length(HM[i])))) hit_c(HP[i])
}
function r_F14(   i, n, Q) {
    need_code()
    n = lb_hits(C, @/nproc/, WORD "-")
    for (i = 1; i <= n; i++) Q[i] = HP[i]
    for (i = 1; i <= n; i++) if (!iw(ch(C, Q[i] + 5)) && CL[cline(Q[i])] !~ /sysctl|getconf|\|\||command -v/) hit_c(Q[i])
}
function r_F15(   P, M, n, i, p, file_ok) {
    need_code()
    need_cl()
    for (i = 1; i <= NCL && !file_ok; i++) if (CL[i] ~ /^\s*timeout\s*\(\)|gtimeout|command -v timeout|type timeout/) file_ok = 1
    n = scan(C, @/(^|\n|[;&|(]\s*|\$\(\s*)timeout\s+-?[0-9k]/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        if (substr(M[i], 1, 1) == "\n") p++
        if (!file_ok) hit_c(p)
    }
}
function sh_poll_loop(idx,   A, n, i, s, P, M, nm, k, w, e, pend, np, st, ns, nxt, pre, j, from, last) {
    n = split(substr(R, 1, idx - 1), A, "\n")
    for (i = 1; i <= n; i++) {
        if (A[i] ~ /^\s*#/) continue
        s = A[i]
        gsub(/'[^']*'|"([^"\\]|\\.)*"/, "\"\"", s)
        sub(/[[:space:]]#.*$/, "", s)
        nm = scan(s, @/(while|until|for|select|do|done)/, P, M)
        last = 1
        for (k = 1; k <= nm; k++) {
            w = M[k]
            e = P[k] + length(w)
            nxt = substr(s, e, 1)
            if (nxt != "" && nxt !~ /^[[:space:];)|&>]$/) continue
            pre = substr(s, 1, P[k] - 1)
            sub(/\s+$/, "", pre)
            if (pre == "") from = 1
            else if (pre ~ /[;&|]$/) from = length(pre)
            else if (match(pre, /(then|else|do)$/) && wb(pre, RSTART)) from = RSTART
            else continue
            if (from < last) continue
            last = e
            if (w == "do") st[++ns] = np ? pend[np--] : "?"
            else if (w == "done") { if (ns) ns-- }
            else pend[++np] = w
        }
    }
    for (j = 1; j <= ns; j++) if (st[j] == "while" || st[j] == "until") return 1
    return 0
}
function sh_has_wait(idx,   A, n, i, s) {
    n = split(substr(R, idx + 1), A, "\n")
    for (i = 1; i <= n; i++) {
        if (A[i] ~ /^\s*#/ || !index(A[i], "wait")) continue
        s = A[i]
        gsub(/"([^"\\]|\\.)*"|'[^']*'/, "\"\"", s)
        sub(/[[:space:]]#.*$/, "", s)
        if (s ~ /(^|[;&|([:space:]])wait($|[[:space:];)])|(^|[^A-Za-z0-9_])wait-for\.sh($|[^A-Za-z0-9_])/) return 1
    }
    return 0
}
function sh_heredocs(   i, j, line, off, p, m, pre, rest, q, name, dash, start, e, endre) {
    need_rl()
    NHD = 0
    split("", HDA)
    split("", HDB)
    for (i = 1; i < NRL; i++) {
        line = RL[i]
        if (!index(line, "<<")) continue
        off = 0
        while ((p = index(substr(line, off + 1), "<<"))) {
            p += off
            off = p
            pre = substr(line, 1, p - 1)
            if (index(pre, "#")) break
            if (pc(line, p) == "<" || ch(line, p + 2) == "<") continue
            rest = substr(line, p + 2)
            if (!match(rest, /^-?\s*["']?[A-Za-z_]/)) continue
            dash = substr(rest, 1, 1) == "-"
            if (dash) rest = substr(rest, 2)
            sub(/^\s*/, "", rest)
            q = substr(rest, 1, 1)
            if (q == "\"" || q == "'") rest = substr(rest, 2)
            else q = ""
            if (!match(rest, /^[A-Za-z_][A-Za-z0-9_]*/)) continue
            name = substr(rest, 1, RLENGTH)
            rest = substr(rest, RLENGTH + 1)
            if (q != "") {
                if (substr(rest, 1, 1) != q) continue
                rest = substr(rest, 2)
            }
            if (pre ~ /(^|[[:space:];|&(])(bash|sh|dash|zsh)\s+(-[^[:space:]]+\s*)*$|(^|[[:space:];|&(])(bash|sh|dash|zsh)$/ || rest ~ /\|\s*(bash|sh|dash|zsh)($|[^A-Za-z0-9_])/) break
            start = LSR[i + 1]
            e = length(R) + 1
            endre = "^" (dash ? "\t*" : "") name "$"
            for (j = i + 1; j <= NRL; j++) if (RL[j] ~ endre) { e = LSR[j]; break }
            HDA[++NHD] = start
            HDB[NHD] = e
            break
        }
    }
}
function agent_hygiene(p, m,   ln, line, pre, t, a, b, k, rest) {
    ln = rline(p)
    line = rtext(ln)
    pre = substr(line, 1, p - LSR[ln])
    if (line ~ /^\s*(#|\/\/|\*)/) return 0
    if (ISSH) {
        if (!HAVE_HD) { sh_heredocs(); HAVE_HD = 1 }
        for (k = 1; k <= NHD; k++) if (p >= HDA[k] && p < HDB[k]) return 0
    }
    if (m == "pkill" || m == "killall") {
        if (!ISSH && pre !~ /["'`][^"'`]*$/) return 0
        if (m == "killall") return 1
        rest = substr(line, length(pre) + 1)
        gsub(/["'`,[\]]/, " ", rest)
        return rest !~ /^pkill(\s+(--signal(=|\s+)[^[:space:]]+|-s\s+[^[:space:]]+|-[^[:space:]]+))*\s+(-[A-Za-z]*P($|[^A-Za-z0-9_])|--parent($|[^A-Za-z0-9_]))/
    }
    if (!ISSH) return 0
    t = pre
    if (gsub(/"/, "\"", t) % 2) return 0
    t = pre
    gsub(/"[^"]*"/, "", t)
    if (gsub(/'/, "'", t) % 2) return 0
    if (substr(m, 1, 5) == "sleep") return sh_poll_loop(p)
    return !sh_has_wait(p)
}
function hygiene(   P, M, n, i, p, w, e, c, rest, m) {
    n = scan(R, @/pkill|killall|sleep|&/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        w = M[i]
        e = p + length(w)
        c = pc(R, p)
        m = w
        if (w == "pkill" || w == "killall") {
            if (in_(c, WORD ".-") || in_(ch(R, e), WORD ".-")) continue
        } else if (w == "sleep") {
            if (in_(c, WORD "./-")) continue
            rest = substr(R, e, 80)
            if (!match(rest, /^[ \t]+[0-9.$]/)) continue
            m = w substr(rest, 1, RLENGTH)
        } else {
            if (in_(c, "&>|<\\") || in_(ch(R, e), "&>")) continue
            rest = substr(R, e, 200)
            if (!(rest ~ /^[ \t]*(\n|\r|$|#|[A-Za-z0-9_$])/)) continue
        }
        if (agent_hygiene(p, m)) hit_r(p)
    }
}
function r_F27() { hygiene() }
function r_F28() { hygiene() }
function r_G01(   low, P, M, n, i, p, w, e, last, line, ls, rest, nl, k, F, nf, j, off, q, best, f, c, nx) {
    low = tolower(R)
    n = scan(low, @/--memory-limit|js_setmemorylimit|dynajsc|js_dumpmemoryusage|js_std_eval_binary[a-z0-9_]*|dynajs/, P, M)
    nf = split("--trace --dump --quit --include --strip-source --script --strict", F, " ")
    for (i = 1; i <= n; i++) {
        p = P[i]
        w = M[i]
        e = p + length(w)
        if (p < last) continue
        if (w == "--memory-limit") { if (iw(ch(low, e))) continue }
        else if (w ~ /^js_std_eval_binary/) { if (!wb(low, p)) continue }
        else if (w != "dynajs") { if (!wb(low, p) || iw(ch(low, e))) continue }
        else {
            if (!wb(low, p) || iw(ch(low, e))) continue
            rest = substr(low, e, 65536)
            nl = index(rest, "\n")
            if (nl) rest = substr(rest, 1, nl)
            best = 0
            for (j = 1; j <= nf; j++) {
                f = F[j]
                off = 0
                while ((q = index(substr(rest, off + 1), f))) {
                    q += off
                    off = q
                    c = pc(rest, q)
                    nx = substr(rest, q + length(f), 1)
                    if (c != "" && c !~ /^[[:space:]"'[,]$/) continue
                    if (q == 1) continue
                    if (nx != "" && nx !~ /^[[:space:]"',\]]$/) continue
                    if (q + length(f) > best) best = q + length(f)
                }
            }
            if (!best) continue
            e = e + best - 1
        }
        last = e
        hit_r(p)
    }
}
function fnv_like(name) { return name ~ /(xxh|XXH|hash64|hash32|wyhash|siphash|murmur|fnv|FNV)|._seeded$/ }
function r_A25(   i, n, Q, QM, P, M, name, close_, args, A, na, p, op) {
    need_code()
    n = scan(C, @/[A-Za-z0-9_]+\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        p = P[i]
        name = M[i]
        sub(/\s*\($/, "", name)
        if (!fnv_like(name) || in_(pc(C, p), WORD ".>")) continue
        if (rtext(cline(p)) ~ /^\s*#/) continue
        op = p + length(M[i]) - 1
        close_ = close_paren(C, op)
        if (!close_) continue
        args = substr(C, op + 1, close_ - op - 1)
        na = split(args, A, ",")
        if (na >= 2 && A[na] ~ /^\s*(\(\s*u?int[0-9]*_t\s*\)\s*)?(0x[0-9a-fA-F]+|[0-9]+)[uUlL]*\s*$/) hit_c(p)
    }
}
function uses_var(s, v, set, noderef,   off, p, e) {
    off = 0
    while ((p = index(substr(s, off + 1), v))) {
        p += off
        off = p
        e = p + length(v)
        if (in_(pc(s, p), set) || iw(ch(s, e))) continue
        if (noderef && substr(s, e, 200) ~ /^\s*(->|\.)/) continue
        return 1
    }
    return 0
}
function upper_bound(cond, v,   A, n, i, atom, L, j, c, nx, clen, l, r, inl, inr, other, k) {
    gsub(/&&|\|\|/, "\001", cond)
    n = split(cond, A, "\001")
    for (i = 1; i <= n; i++) {
        atom = A[i]
        L = length(atom)
        clen = 0
        for (j = 1; j <= L && !clen; j++) {
            c = substr(atom, j, 1)
            if (!index("<>=!", c)) continue
            if (in_(pc(atom, j), "-<>=!")) continue
            nx = substr(atom, j + 1, 1)
            if (c == "<" || c == ">") {
                if (nx == "=" && !in_(substr(atom, j + 2, 1), "<>=")) clen = 2
                else if (!in_(nx, "<>=")) clen = 1
            } else if (nx == "=" && !in_(substr(atom, j + 2, 1), "<>=")) clen = 2
            if (clen) k = j
        }
        if (!clen) continue
        l = substr(atom, 1, k - 1)
        r = substr(atom, k + clen)
        inl = uses_var(l, v, WORD ".>&", 1)
        inr = uses_var(r, v, WORD ".>&", 1)
        if (inl == inr) continue
        other = inl ? r : l
        gsub(/[()[:space:]]/, "", other)
        if (other !~ /^([-+]?[01][uUlL]*|NULL|false|true)?$/) return 1
    }
    return 0
}
function stmt_of(s, i,   j) {
    for (j = i - 1; j >= 1; j--) if (index(";{}", substr(s, j, 1))) return j + 1
    return 1
}
function r_A26(   a26a, a26b, f, body, nr, RV, RAT, RST, P, M, n, i, p, m, name, e, args, op, k, a, off, na, AP, AM, close_, v, span, guarded, SP, SM, ns, j, cond, s0, x, L, y, nx) {
    need_fns()
    for (f = 1; f <= NFN; f++) {
        body = fn_body(f)
        if (body !~ /alloc[A-Za-z0-9_]*\s*\(/) continue
        if (body !~ /(rd|read|get|load|src|take|pull|fetch|parse|decode)|\+\+/) continue
        a26a = body ~ /(rd|read|get|load|take|pull|fetch|parse|decode)_?(u|i|uint|int|be|le)?_?(8|16|24|32|64|varint|uleb|leb|len|size|count)|\+\+/
        a26b = body ~ /(rd|read|get|load|src|take|pull|fetch|parse|decode)[A-Za-z0-9_]*(le|be|u8|u16|u32|u64|varint|uleb|leb128|len|size|count)/
        if (!a26a && !a26b) continue
        nr = 0
        n = !a26a ? 0 : scan(body, @/[A-Za-z_][A-Za-z0-9_]*\s*=\s*(\([^()]*\)\s*)?(\*\s*[A-Za-z_][A-Za-z0-9_]*\s*\+\+|[A-Za-z0-9_]+\s*\()/, P, M)
        for (i = 1; i <= n; i++) {
            p = P[i]
            m = M[i]
            if (in_(pc(body, p), WORD ".>")) continue
            if (m !~ /\+\+$/) {
                name = m
                sub(/\s*\($/, "", name)
                match(name, /[A-Za-z0-9_]+$/)
                name = substr(name, RSTART)
                if (name !~ /(rd|read|get|load|take|pull|fetch|parse|decode)_?(u|i|uint|int|be|le)?_?(8|16|24|32|64|varint|uleb|leb|len|size|count)/) continue
            }
            match(m, /^[A-Za-z0-9_]+/)
            RV[++nr] = substr(m, 1, RLENGTH)
            RAT[nr] = p + length(m)
            RST[nr] = stmt_of(body, p)
        }
        n = !a26b ? 0 : scan(body, @/[A-Za-z0-9_]+\s*\(/, P, M)
        for (i = 1; i <= n; i++) {
            p = P[i]
            name = M[i]
            sub(/\s*\($/, "", name)
            if (name !~ /(rd|read|get|load|src|take|pull|fetch|parse|decode)[A-Za-z0-9_]*(le|be|u8|u16|u32|u64|varint|uleb|leb128|len|size|count)/ || !wb(body, p)) continue
            op = p + length(M[i]) - 1
            e = close_paren(body, op)
            if (!e) continue
            args = substr(body, op + 1, e - op - 1)
            a = args
            while (match(a, /&\s*[A-Za-z_][A-Za-z0-9_]*\s*($|[,)])/)) {
                v = substr(a, RSTART + 1, RLENGTH - 1)
                a = substr(a, RSTART + RLENGTH)
                gsub(/[[:space:],)]/, "", v)
                RV[++nr] = v
                RAT[nr] = e + 1
                RST[nr] = stmt_of(body, p)
            }
        }
        if (!nr) continue
        n = scan(body, @/(malloc|calloc|realloc|js_malloc[A-Za-z0-9_]*|js_mallocz[A-Za-z0-9_]*|js_realloc[A-Za-z0-9_]*|dyn_[A-Za-z0-9_]*(alloc|calloc)[A-Za-z0-9_]*)\s*\(/, P, M)
        na = 0
        for (i = 1; i <= n; i++) if (!in_(pc(body, P[i]), WORD ".>")) { AP[++na] = P[i]; AM[na] = M[i] }
        for (i = 1; i <= na; i++) {
            p = AP[i]
            op = p + length(AM[i]) - 1
            close_ = close_paren(body, op)
            if (!close_) continue
            args = substr(body, op + 1, close_ - op - 1)
            for (k = 1; k <= nr; k++) {
                v = RV[k]
                if (RAT[k] > p || !uses_var(args, v, WORD ".>", 1)) continue
                span = substr(body, RST[k], p - RST[k])
                guarded = substr(body, RAT[k], p > RAT[k] ? p - RAT[k] : 0) ~ ("(left|remain|charge|avail|need|check|bound|limit|room|fits|enough)[A-Za-z0-9_]*\\s*\\(([^;]*[^A-Za-z0-9_.>;])?" v "($|[^A-Za-z0-9_])")
                ns = scan(span, @/(if|while)\s*\(|\?/, SP, SM)
                for (j = 1; j <= ns && !guarded; j++) {
                    if (SM[j] == "?") {
                        s0 = 0
                        for (x = SP[j]; x >= 1; x--) if (substr(span, x, 1) == ";") { s0 = x; break }
                        for (x = SP[j] - 1; x > s0; x--) if (substr(span, x, 1) == "=" && !in_(pc(span, x), "=!<>") && substr(span, x + 1, 1) != "=") { s0 = x; break }
                        cond = substr(span, s0 + 1, SP[j] - s0 - 1)
                    } else {
                        if (!wb(span, SP[j])) continue
                        y = span "))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))))"
                        e = close_paren(y, SP[j] + length(SM[j]) - 1)
                        cond = e ? substr(span, SP[j], e - SP[j]) : substr(span, SP[j])
                    }
                    if (upper_bound(cond, v)) guarded = 1
                }
                if (!guarded) {
                    name = AM[i]
                    sub(/\s*\($/, "", name)
                    hit_fn(FN_OPEN[f] + p - 1, name " sized by " v " read from input with no bound check against the bytes left")
                    break
                }
            }
        }
    }
}
function r_F17(   i, line, ok) {
    need_rl()
    ok = FPATH ~ /\.tsv$/
    for (i = 1; i <= NRL; i++) {
        line = RL[i]
        if (length(line) <= 400 || u16len(line) <= 400) continue
        if (ok || line ~ /^\s*(export\s+)?[A-Za-z_][A-Za-z0-9_]*=["'(]|(^|[^A-Za-z0-9_])case($|[^A-Za-z0-9_])([^\n]*[^A-Za-z0-9_\n])?in\s+[A-Za-z0-9_-]+(\|[A-Za-z0-9_-]+){4,}|(^|[^A-Za-z0-9_])for\s+[A-Za-z0-9_]+\s+in\s+[^[:space:]]+(\s+[^[:space:]]+){9,}/) hit_r(LSR[i])
    }
}
function r_F18(   i, line) {
    need_rl()
    for (i = 1; i <= NRL; i++) {
        line = RL[i]
        sub(/\r$/, "", line)
        if (line == "=======" || line ~ /^(<<<<<<<|>>>>>>>) [^[:space:]][^\n]*$/) hit_r(LSR[i])
    }
}

function prefilter(id) {
    if (id == "A02") return index(R, "printf") || index(R, "JS_Throw")
    if (id == "A15") return index(R, "JS_")
    if (id == "E04") return index(R, "setTimeout") || index(R, "sleep") || index(R, "delay") || index(R, "wait")
    if (id == "E05") return index(R, "listen") || index(R, "bind") || index(R, "serve") || index(R, "Server")
    if (id == "F06") return index(R, "/tmp")
    if (id == "F19") return index(R, "writeFile") || index(R, "appendFile") || index(R, "makeDir") || index(R, "mkdir") || index(R, "link") || index(R, "rename") || index(R, "copyFile")
    if (id == "F21") return index(R, "55432") || index(R, "56379")
    if (id == "F25") return index(R, "fork")
    if (id == "F18") return index(R, "=======") || index(R, "<<<<<<<") || index(R, ">>>>>>>")
    if (id == "A25") return R ~ /xxh|XXH|hash64|hash32|wyhash|siphash|murmur|fnv|FNV|_seeded/
    return 1
}
