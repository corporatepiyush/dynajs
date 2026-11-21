@load "filefuncs"

function usage(rc) {
    print "usage: gawk -f tools/dod_scan.awk -- remarks [FILE...] [--root DIR] [--project FILE] [--out DIR] [--jobs N] [--no-cache]\n" \
        "  compiles every translation unit (or those that are or include FILE...) with the optimization records,\n" \
        "  -Wpadded and the record layouts into OUT/<unit>.{opt.yaml,padded,layout,key}; unchanged units are skipped.\n" \
        "  --jobs: parallel compiles, 1..4 (default 2). Exit 1 on a failed unit, 2 on a usage error.\n" \
        "  records remarks|padded|layouts FILE... [--jobs N, remarks only, default 4]: parse those compiler record files to tab-separated rows on stdout.\n" \
        "  report, profile, aggregate, bytes, all and selftest: ./dynajs tools/dod_scan.js (not converted yet),\n" \
        "  except the selftest of this file: gawk -f tools/dod_scan.awk -- selftest-awk" > (rc ? "/dev/stderr" : "/dev/stdout")
    finish(rc)
}

function finish(rc) { EXITING = 1; cleanup(); exit rc }
function cleanup() { if (JOBDIR != "") { system("rm -rf -- " q(JOBDIR)); JOBDIR = "" } }
function die(msg) { fflush(""); print msg > "/dev/stderr"; finish(1) }
function say(s) { print s; fflush("") }
function q(s) { gsub(/'/, "'\\''", s); return "'" s "'" }

function sh(cmd,    rc) {
    fflush("")
    rc = system(cmd)
    if (rc >= 256 || rc < 0) die("dod_scan: a child process was killed (status " rc "): " substr(cmd, 1, 160))
    return rc
}
function must(cmd, what) { if (sh(cmd) != 0) die("dod_scan: " what) }
function capture(cmd,    save, out, r) {
    save = RS; RS = "^$"; out = ""
    r = (cmd | getline out)
    RS = save
    CAPTURE_RC = close(cmd)
    if (r < 0) die("dod_scan: cannot run: " cmd)
    return out
}
function capture_nul(cmd, A, okrc,    save, p, n, r, rc) {
    split("", A); n = 0
    save = RS; RS = "\0"
    while ((r = (cmd | getline p)) > 0) A[++n] = p
    RS = save
    rc = close(cmd)
    if ((rc != 0 && rc != okrc) || r < 0) die("dod_scan: failed: " cmd)
    return n
}
function exists(p,    st) { return p != "" && stat(p, st, 1) == 0 }
function isdir(p,    st) { return p != "" && stat(p, st, 1) == 0 && st["type"] == "directory" }
function slurp(p,    save, body, r) {
    save = RS; RS = "^$"; body = ""
    r = (getline body < p)
    if (r >= 0) close(p)
    RS = save
    SLURP_OK = (r >= 0)
    return body
}
function read_text(p,    t) { t = slurp(p); gsub(/\r\n?/, "\n", t); return t }
function write_text(p, t) {
    printf "%s", t > p
    if (close(p) < 0) die("dod_scan: cannot write " p)
}

function normpath(p,    abs, n, A, i, x, m, O, r) {
    abs = (substr(p, 1, 1) == "/")
    n = split(p, A, "/"); m = 0
    for (i = 1; i <= n; i++) {
        x = A[i]
        if (x == "" || x == ".") continue
        if (x == ".." && m && O[m] != "..") m--
        else if (x == ".." && abs) continue
        else O[++m] = x
    }
    r = abs ? "/" : ""
    for (i = 1; i <= m; i++) r = r (i > 1 ? "/" : "") O[i]
    return r != "" ? r : (abs ? "/" : ".")
}
function abspath(p) { if (substr(p, 1, 1) != "/") p = CWD "/" p; return normpath(p) }
function join_path(a, b) { if (substr(b, 1, 1) == "/") return b; if (a == "") return b; return a ~ /\/$/ ? a b : a "/" b }
function dirname(p) { if (index(p, "/") == 0) return ""; sub(/\/[^\/]*$/, "", p); return p == "" ? "/" : p }
function basename(p) { sub(/.*\//, "", p); return p }
function relpath(p, base,    na, nb, A, B, i, j, r) {
    na = split(substr(abspath(p), 2), A, "/")
    nb = split(substr(abspath(base), 2), B, "/")
    i = 1
    while (i <= na && i <= nb && A[i] == B[i]) i++
    r = ""
    for (j = i; j <= nb; j++) r = r (r == "" ? "" : "/") ".."
    for (j = i; j <= na; j++) r = r (r == "" ? "" : "/") A[j]
    return r == "" ? "." : r
}

function utf8(cp) {
    if (cp < 128) return sprintf("%c", cp)
    if (cp < 2048) return sprintf("%c%c", 192 + int(cp / 64), 128 + cp % 64)
    if (cp < 65536) return sprintf("%c%c%c", 224 + int(cp / 4096), 128 + int(cp / 64) % 64, 128 + cp % 64)
    return sprintf("%c%c%c%c", 240 + int(cp / 262144), 128 + int(cp / 4096) % 64, 128 + int(cp / 64) % 64, 128 + cp % 64)
}
function json_unquote(t,    s, out, i, c, e, cp, lo) {
    s = substr(t, 2, length(t) - 2)
    if (index(s, "\\") == 0) return s
    out = ""
    while ((i = index(s, "\\")) > 0) {
        out = out substr(s, 1, i - 1)
        e = substr(s, i + 1, 1)
        c = e
        if (e == "n") c = "\n"
        else if (e == "t") c = "\t"
        else if (e == "r") c = "\r"
        else if (e == "b") c = "\b"
        else if (e == "f") c = "\f"
        else if (e == "u") {
            cp = strtonum("0x" substr(s, i + 2, 4))
            if (cp >= 55296 && cp < 56320 && substr(s, i + 6, 2) == "\\u") {
                lo = strtonum("0x" substr(s, i + 8, 4))
                cp = 65536 + (cp - 55296) * 1024 + (lo - 56320)
                s = substr(s, 1, i) substr(s, i + 7)
            }
            c = utf8(cp)
            s = substr(s, 1, i) substr(s, i + 5)
        }
        out = out c
        s = substr(s, i + 2)
    }
    return out s
}
function json_quote(s) {
    gsub(/\\/, "\\\\", s); gsub(/"/, "\\\"", s)
    gsub(/\n/, "\\n", s); gsub(/\r/, "\\r", s); gsub(/\t/, "\\t", s); gsub(/\001/, "\\u0001", s)
    if (s ~ "[\001-\037]") s = json_controls(s)
    return "\"" s "\""
}
function json_controls(s,    i) {
    for (i = 1; i < 32; i++) gsub(sprintf("%c", i), sprintf("\\u%04x", i), s)
    return s
}
function json_parse(text, J,    n, T, S, i, pos, nt) {
    split("", J)
    n = patsplit(text, T, /"([^"\\]|\\.)*"|[]{}[,:]|[^]{}[,:" \t\r\n]+/, S)
    for (i = 0; i <= n; i++) if (S[i] !~ /^[ \t\r\n]*$/) return 0
    JPOS = 1; JBAD = 0
    json_value(T, n, J, "$")
    return !JBAD && JPOS == n + 1
}
function json_value(T, n, J, path,    t, k, c) {
    t = T[JPOS]
    if (JPOS > n) { JBAD = 1; return }
    JPOS++
    if (t == "{") {
        J["t", path] = "object"; c = 0
        if (T[JPOS] == "}") JPOS++
        else while (!JBAD) {
            if (substr(T[JPOS], 1, 1) != "\"" || T[JPOS + 1] != ":") { JBAD = 1; break }
            k = json_unquote(T[JPOS]); JPOS += 2
            c++; J["k", path, c] = k
            json_value(T, n, J, path SUBSEP k)
            if (T[JPOS] == ",") { JPOS++; continue }
            if (T[JPOS] != "}") JBAD = 1
            JPOS++; break
        }
        J["n", path] = c
    } else if (t == "[") {
        J["t", path] = "array"; c = 0
        if (T[JPOS] == "]") JPOS++
        else while (!JBAD) {
            c++
            json_value(T, n, J, path SUBSEP c)
            if (T[JPOS] == ",") { JPOS++; continue }
            if (T[JPOS] != "]") JBAD = 1
            JPOS++; break
        }
        J["n", path] = c
    } else if (substr(t, 1, 1) == "\"") {
        J["t", path] = "string"; J["v", path] = json_unquote(t)
    } else if (t ~ /^(true|false|null|-?[0-9]+(\.[0-9]+)?([eE][-+]?[0-9]+)?)$/) {
        J["t", path] = (t == "true" || t == "false") ? "boolean" : t == "null" ? "null" : "number"; J["v", path] = t
    } else JBAD = 1
}
function jtype(J, path) { return (("t", path) in J) ? J["t", path] : "" }
function jtruthy(J, path,    t) {
    t = jtype(J, path)
    if (t == "" || t == "null") return 0
    if (t == "string") return J["v", path] != ""
    if (t == "boolean") return J["v", path] == "true"
    if (t == "number") return J["v", path] + 0 != 0
    return 1
}
function jlist(J, path, A,    n, i) {
    split("", A); n = jtype(J, path) == "array" ? J["n", path] : 0
    for (i = 1; i <= n; i++) A[i] = jv(J, path SUBSEP i)
    return n
}
function proj(a, b) { return b == "" ? "$" SUBSEP a : "$" SUBSEP a SUBSEP b }

function shlex_split(s, A,    n, i, S, t, slow) {
    split("", A)
    t = s
    slow = index(s, "\\ ") || index(s, "\\\t") || index(s, "\\\n") || index(s, "\r") || index(s, "\f") || index(s, "\v")
    if (!slow && index(s, "\\")) gsub(/\\./, "", t)
    if (!slow && !index(t, "\"") && !index(t, "'") && !index(t, "\\")) {
        n = split(s, A, " ")
        if (index(s, "\\")) for (i = 1; i <= n; i++) if (index(A[i], "\\")) A[i] = shlex_word(A[i])
        return n
    }
    n = patsplit(s, A, /([^ \t\n\r\f\v'"\\]|\\(.|$)|'[^']*'|"([^"\\]|\\.)*")+/, S)
    for (i = 0; i <= n; i++) if (S[i] !~ /^[ \t\n\r\f\v]*$/) die("Error: No closing quotation")
    for (i = 1; i <= n; i++) if (A[i] ~ "['\"\\\\]") A[i] = shlex_word(A[i])
    return n
}

function shlex_word(t,    out, c, j, M) {
    out = ""
    while (match(t, "['\"\\\\]")) {
        out = out substr(t, 1, RSTART - 1)
        c = substr(t, RSTART, 1)
        t = substr(t, RSTART + 1)
        if (c == "\\") { out = out substr(t, 1, 1); t = substr(t, 2) }
        else if (c == "'") { j = index(t, "'"); out = out substr(t, 1, j - 1); t = substr(t, j + 1) }
        else {
            while (match(t, "[\"\\\\]")) {
                out = out substr(t, 1, RSTART - 1)
                c = substr(t, RSTART, 1)
                t = substr(t, RSTART + 1)
                if (c == "\"") break
                c = substr(t, 1, 1)
                if (c != "" && index("\\\"$`\n", c)) { out = out c; t = substr(t, 2) }
                else out = out "\\"
            }
        }
    }
    return out t
}

function find_root(start,    d, i) {
    for (i = 1; i <= 2; i++) {
        d = abspath(start)
        while (d != "/") {
            if (i == 1 && (exists(d "/.git") || exists(d "/compile_commands.json") || exists(d "/tools/dod_scan.json"))) return d
            if (i == 2 && exists(d "/dod_scan.json")) return d
            d = dirname(d)
        }
    }
    return abspath(start)
}

function configure(root, cfg,    C, i, n, t) {
    ROOT = root != "" ? abspath(root) : find_root(HERE)
    split("", P); PFILE = ""
    if (cfg != "") { n = 1; C[1] = cfg }
    else { n = 2; C[1] = join_path(ROOT, "dod_scan.json"); C[2] = join_path(ROOT, "tools/dod_scan.json") }
    for (i = 1; i <= n; i++) if (exists(C[i])) {
        t = read_text(C[i])
        if (!SLURP_OK || !json_parse(t, P)) die("dod_scan: invalid JSON in " C[i])
        PFILE = C[i]
        break
    }
    OUT_DEFAULT = join_path(ROOT, jtruthy(P, proj("out")) ? jv(P, proj("out")) : ".dod-scan")
}

function walk_sorted(top, type, OUT,    n, A, i, K, m, k) {
    split("", OUT)
    if (!isdir(top)) return 0
    n = capture_nul("find -H " q(top) " " type " -print0 2>/dev/null", A, 1)
    split("", K)
    for (i = 1; i <= n; i++) { k = A[i]; gsub(/\//, "\001", k); K[k] = 1 }
    m = asorti(K, OUT, "@ind_str_asc")
    for (i = 1; i <= m; i++) gsub(/\001/, "/", OUT[i])
    return m
}

function source_roots(R,    n, i, A) {
    split("", R)
    n = jlist(P, proj("roots"), A)
    if (n == 0) { n = 1; A[1] = isdir(join_path(ROOT, "src")) ? "src" : "." }
    for (i = 1; i <= n; i++) R[i] = normpath(join_path(ROOT, A[i]))
    return n
}

function source_files(F,    nr, R, ne, E, i, j, k, n, A, S, p) {
    ne = jlist(P, proj("extensions"), E)
    if (jtype(P, proj("extensions")) != "array") { ne = 2; E[1] = ".c"; E[2] = ".h" }
    nr = source_roots(R)
    split("", S)
    for (i = 1; i <= nr; i++) {
        n = walk_sorted(R[i], "! -type d", A)
        for (j = 1; j <= n; j++) {
            p = A[j]
            for (k = 1; k <= ne; k++) if (substr(p, length(p) - length(E[k]) + 1) == E[k]) { S[p] = 1; break }
        }
    }
    split("", F)
    return asorti(S, F, "@ind_str_asc")
}

function cc_version(cc) {
    if (!(cc in CCVER)) {
        CCVER[cc] = capture(q(cc) " --version 2>/dev/null")
        if (CAPTURE_RC == 127) die("dod_scan: cannot run " cc " --version")
    }
    return CCVER[cc]
}

function glob_sorted(pat, OUT,    cmd, A, n, i, S, m) {
    gsub(/[^A-Za-z0-9_.\/*?\[\]-]/, "\\\\&", pat)
    cmd = "for f in " pat "; do [ -e \"$f\" ] && printf '%s\\0' \"$f\"; done; :"
    n = capture_nul(cmd, A)
    split("", S)
    for (i = 1; i <= n; i++) S[A[i]] = 1
    split("", OUT)
    return asorti(S, OUT, "@ind_str_asc")
}

function words(s, A,    t) { split("", A); t = s; sub(/^[ \t\n\r\f\v]+/, "", t); sub(/[ \t\n\r\f\v]+$/, "", t); return t == "" ? 0 : split(t, A, /[ \t\n\r\f\v]+/) }

function harden_flags(H,    h, n, i, A, m, cc, want, G, ng, k, L, nl, got, F, nf, txt, rx, M, W, nw, mach, X, nx, shown) {
    split("", H); n = 0
    h = proj("harden")
    if (!jtruthy(P, h)) return 0
    m = jlist(P, h SUBSEP "flags", A)
    for (i = 1; i <= m; i++) H[++n] = A[i]
    cc = capture("clang --version 2>/dev/null")
    sub(/\n.*/, "", cc)
    nw = words(cc, W); want = ""
    for (i = 1; i <= nw; i++) want = want (i > 1 ? "_" : "") W[i]
    if (jtruthy(P, h SUBSEP "cache_glob")) {
        ng = glob_sorted(join_path(ROOT, jv(P, h SUBSEP "cache_glob")), G)
        for (k = 1; k <= ng; k++) {
            nl = split(read_text(G[k]), L, "\n")
            if (nl && L[nl] == "") nl--
            if (nl >= 2 && index(L[1], want) == 1 && index(L[2], "flags;") == 1) {
                nf = split(L[2], F, ";"); shown = ""
                for (i = 2; i <= nf; i++) if (F[i] != "" && index(F[i], "-W") != 1) { H[++n] = F[i]; shown = shown (shown == "" ? "" : " ") F[i] }
                say("hardening flags from " relpath(G[k], ROOT) ": " shown)
                return n
            }
        }
    }
    if (jtruthy(P, h SUBSEP "probe_file") && jtruthy(P, h SUBSEP "probe_regex") && exists(join_path(ROOT, jv(P, h SUBSEP "probe_file")))) {
        txt = read_text(join_path(ROOT, jv(P, h SUBSEP "probe_file")))
        rx = js_regex(jv(P, h SUBSEP "probe_regex"))
        if (match(txt, rx, M)) {
            nw = words(M[JSGROUP], W)
            mach = capture("uname -m"); sub(/\n$/, "", mach)
            nx = jlist(P, h SUBSEP ("probe_extra_" mach), X)
            for (i = 1; i <= nx; i++) W[++nw] = X[i]
            for (i = 1; i <= nw; i++) {
                if (index(W[i], "-W") == 1) continue
                if (sh("printf %s 'int main(void){return 0;}' | clang -Werror " q(W[i]) " -x c -o /dev/null - > /dev/null 2>&1") == 0) H[++n] = W[i]
            }
            shown = ""
            for (i = 1; i <= n; i++) shown = shown (i > 1 ? " " : "") H[i]
            say("hardening flags probed for " cc ": " shown)
        }
    }
    return n
}

function add_cmd(src, cwd, ARGS, n,    i, x, s, skip, inc) {
    NCMD++
    CSRC[NCMD] = src; CCWD[NCMD] = cwd
    s = ""; skip = 0; inc = ""
    for (i = 1; i <= n; i++) {
        x = ARGS[i]
        if (x == "-include" && (i < n || NHARD)) inc = inc (i < n ? ARGS[i + 1] : HARD[1]) SUBSEP
        if (skip) { skip = 0; continue }
        if (x in FLAG_TAKES_ARG) { skip = 1; continue }
        if (x in FLAG_DROPPED || substr(x, 1, 2) == "-W") continue
        s = s x "\001"
    }
    CFLAG[NCMD] = s
    if (inc != "") CINC[NCMD] = inc
}

function remark_cmds(    ccj, J, n, i, k, e, dir, file, A, na, hook, out, L, nl, hasc, haso, src, R, nr, D, nd, inc, ni, cc, F, nf) {
    NCMD = 0; delete CSRC; delete CCWD; delete CFLAG; delete CINC; delete CBASE
    NHARD = harden_flags(HARD)
    ccj = join_path(ROOT, jtruthy(P, proj("compile_commands")) ? jv(P, proj("compile_commands")) : "compile_commands.json")
    if (exists(ccj)) {
        if (!json_parse(read_text(ccj), J) || jtype(J, "$") != "array") die("dod_scan: invalid compile commands: " ccj)
        n = J["n", "$"]
        for (i = 1; i <= n; i++) {
            e = "$" SUBSEP i
            if (jtype(J, e SUBSEP "arguments") == "array") na = jlist(J, e SUBSEP "arguments", A)
            else na = shlex_split(jv(J, e SUBSEP "command"), A)
            dir = jtruthy(J, e SUBSEP "directory") ? jv(J, e SUBSEP "directory") : ROOT
            if (jtype(J, e SUBSEP "file") != "string" || !na) die("dod_scan: invalid compile commands: " ccj " entry " i)
            file = jv(J, e SUBSEP "file")
            add_cmd(normpath(join_path(dir, file)), dir, A, na)
        }
        say("compile commands: " relpath(ccj, ROOT) " (" NCMD " entries)")
        return NCMD
    }
    if (jtruthy(P, proj("compile_hook"))) {
        hook = jv(P, proj("compile_hook"))
        out = capture("cd " q(ROOT) " && /bin/sh -c " q(hook))
        if (CAPTURE_RC != 0) die("dod_scan: compile hook failed (status " CAPTURE_RC "): " hook)
        nl = split(out, L, "\n")
        out = ""
        if (nl && L[nl] == "") nl--
        for (i = 1; i <= nl; i++) {
            na = shlex_split(L[i], A)
            delete L[i]
            hasc = haso = 0; src = ""
            for (k = 1; k <= na; k++) {
                e = A[k]
                if (e == "-c") hasc = 1
                else if (e == "-o") haso = 1
                else if (src == "" && substr(e, length(e) - 1) == ".c") src = e
            }
            if (hasc && haso && src != "") add_cmd(src, ROOT, A, na)
        }
        if (!NCMD) die("dod_scan: compile hook gave no compile command (a line with -c, -o and a .c file): " hook)
        say("compile commands: hook `" hook "` (" NCMD " entries)")
        return NCMD
    }
    ni = 0
    nr = source_roots(R)
    for (i = 1; i <= nr; i++) {
        nd = walk_sorted(R[i], "-type d", D)
        for (k = 1; k <= nd; k++) inc[++ni] = "-I" D[k]
    }
    cc = ENVIRON["CC"] != "" ? ENVIRON["CC"] : "clang"
    nf = source_files(F)
    for (i = 1; i <= nf; i++) if (F[i] ~ /\.c$/ && F[i] !~ /\.inc\.c$/) {
        split("", A)
        A[1] = cc; A[2] = "-O2"; A[3] = "-c"; A[4] = F[i]; A[5] = "-o"; A[6] = "/dev/null"
        for (k = 1; k <= ni; k++) A[6 + k] = inc[k]
        add_cmd(F[i], ROOT, A, 6 + ni)
    }
    say("compile commands: none found; compiling " NCMD " sources with " cc " -O2 and the source dirs as includes")
    return NCMD
}

function remark_src(i) { return normpath(join_path(CCWD[i], CSRC[i])) }
function remark_base(i,    s) {
    if (i in CBASE) return CBASE[i]
    s = remark_src(i)
    return CBASE[i] = unit_name(index(s, ROOT "/") == 1 ? substr(s, length(ROOT) + 2) : relpath(s, ROOT))
}

function compile_flags(i) { return CFLAG[i] TAILFLAGS }

function read_key(p, DEPP,    t, J, n, i) {
    split("", DEPP)
    t = slurp(p)
    if (!SLURP_OK || !json_parse(t, J) || jtype(J, "$" SUBSEP "deps") != "array") return -1
    n = J["n", "$" SUBSEP "deps"]
    for (i = 1; i <= n; i++) DEPP[i] = jv(J, "$" SUBSEP "deps" SUBSEP i SUBSEP 1)
    return n
}

function read_own_key(p, k, sig,    t, head, E, n, i, e, id) {
    t = slurp(p)
    head = "{\"sig\":" json_quote(sig) ",\"deps\":["
    if (!SLURP_OK || index(t, head) != 1 || substr(t, length(t) - 1) != "]}") return -1
    t = substr(t, length(head) + 1, length(t) - length(head) - 2)
    if (t == "") return 0
    if (substr(t, 1, 1) != "[" || substr(t, length(t)) != "]") return -1
    n = split(substr(t, 2, length(t) - 2), E, /\],\[/)
    KFIRST[k] = NUSE + 1
    for (i = 1; i <= n; i++) {
        e = E[i]
        if (e in DID) id = DID[e]
        else if (!(id = dep_id(e))) return -1
        USE[++NUSE] = id
    }
    return n
}

function hash_files(NEED,    p, n, list, cmd, l, r, A, i, rc) {
    n = 0
    for (p in NEED) if (!(p in HASH)) {
        HASH[p] = "-"
        if (index(p, "\n")) continue
        if (exists(p) && !isdir(p)) { HASH[p] = "?"; A[++n] = p }
    }
    if (!n) return
    list = SCRATCH "/hash." PROCINFO["pid"]
    for (i = 1; i <= n; i++) printf "%s%c", A[i], 0 > list
    close(list)
    cmd = "xargs -0 " HASHTOOL " < " q(list) " 2>/dev/null"
    while ((r = (cmd | getline l)) > 0) hash_line(l)
    rc = close(cmd)
    if (rc == 126 || rc == 127) die("dod_scan: cannot run " HASHTOOL)
}

function hash_line(l,    p) {
    if (substr(l, 1, 1) != "\\") { HASH[substr(l, 67)] = substr(l, 1, 64); return }
    p = substr(l, 68)
    gsub(/\\\\/, "\\", p)
    HASH[p] = substr(l, 2, 64)
}

function include_names(f, A,    t, n, L, i, m, M) {
    split("", A); n = 0
    t = read_text(f)
    if (index(t, "include") == 0) return 0
    m = split(t, L, "\n")
    for (i = 1; i <= m; i++)
        if (index(L[i], "include") && match(L[i], /^[ \t]*#[ \t]*include[ \t]*["<]([^">]+)[">]/, M)) A[++n] = M[1]
    return n
}

function includes_of(f,    n, A, i, tail, base, c, nc, C, k, r) {
    if (f in INC) return INC[f]
    r = ""
    INC[f] = r
    n = include_names(f, A)
    for (i = 1; i <= n; i++) {
        tail = A[i]
        sub(/^(\.\.?\/)+/, "", tail)
        tail = "/" tail
        base = basename(A[i])
        nc = split(BYBASE[base], C, "\n")
        for (k = 1; k <= nc; k++) {
            c = C[k]
            if (c != "" && substr(c, length(c) - length(tail) + 1) == tail) r = r c "\n"
        }
    }
    INC[f] = r
    return r
}

function reach(start, TARGETS,    seen, todo, n, f, N, m, i) {
    seen[start] = 1; todo[1] = start; n = 1
    while (n) {
        f = todo[n--]
        if (f in TARGETS) return 1
        m = split(includes_of(f), N, "\n")
        for (i = 1; i <= m; i++) if (N[i] != "" && !(N[i] in seen)) { seen[N[i]] = 1; todo[++n] = N[i] }
    }
    return 0
}

function units_for(TARGETS, outdir, SEL,    nf, F, i, k, n, argc, X, hit, cwd, DP, nd, d) {
    delete BYBASE; delete INC
    nf = source_files(F)
    for (i = 1; i <= nf; i++) BYBASE[basename(F[i])] = BYBASE[basename(F[i])] F[i] "\n"
    split("", SEL); n = 0
    for (i = 1; i <= NCMD; i++) {
        cwd = CCWD[i]
        hit = reach(remark_src(i), TARGETS)
        if (!hit && (i in CINC)) {
            argc = split(CINC[i], X, SUBSEP)
            for (k = 1; k < argc && !hit; k++) hit = reach(normpath(join_path(cwd, X[k])), TARGETS)
        }
        for (k = 1; k < NHARD && !hit; k++) if (HARD[k] == "-include") hit = reach(normpath(join_path(cwd, HARD[k + 1])), TARGETS)
        if (!hit) {
            nd = read_key(join_path(outdir, remark_base(i) ".key"), DP)
            for (d = 1; d <= nd && !hit; d++) hit = (DP[d] in TARGETS)
        }
        if (hit) SEL[++n] = i
    }
    return n
}

function target_files(FILES, nn, TARGETS,    nf, F, i, k, known, ne, E, a, ok, n) {
    nf = source_files(F)
    for (i = 1; i <= nf; i++) known[F[i]] = 1
    ne = jlist(P, proj("extensions"), E)
    if (jtype(P, proj("extensions")) != "array") { ne = 2; E[1] = ".c"; E[2] = ".h" }
    split("", TARGETS); n = 0
    for (i = 1; i <= nn; i++) {
        a = abspath(FILES[i])
        if (!exists(a)) die("dod_scan: no such file: " FILES[i])
        ok = 0
        for (k = 1; k <= ne; k++) if (substr(a, length(a) - length(E[k]) + 1) == E[k]) ok = 1
        if (!ok) { say("dod_scan: not a C file, ignored: " FILES[i]); continue }
        if (!(a in known)) die("dod_scan: outside the scanned source roots: " FILES[i])
        if (!(a in TARGETS)) n++
        TARGETS[a] = 1
    }
    return n
}

function make_jobdir(outdir) {
    JOBDIR = outdir "/.remarks." PROCINFO["pid"]
    must("for d in " q(outdir) "/.remarks.*; do [ -d \"$d\" ] || continue; kill -0 \"${d##*.}\" 2>/dev/null || rm -rf -- \"$d\"; done", "cannot reap stale job directories")
    must("rm -rf -- " q(JOBDIR) " && mkdir -p -- " q(JOBDIR), "cannot create " JOBDIR)
    SCRATCH = JOBDIR
}

function pick_hashtool() {
    HASHTOOL = system("command -v sha256sum >/dev/null 2>&1") == 0 ? "sha256sum" : "shasum -a 256"
}

function remarks(outdir, jobs, TARGETS, have_targets, use_cache,    n, SEL, i, k, nsel, nf, F, FL, sig, d, id, NEED, MISS, nmiss, KSIG, KN, STALE, same, cached, compiled, bad, job, err, base, ccv, p1, ORDER) {
    remark_cmds()
    if (!NCMD) die("dod_scan: no translation unit to compile under " ROOT)
    TAILFLAGS = tail_flags()
    nsel = 0
    if (have_targets) nsel = units_for(TARGETS, outdir, SEL)
    else for (i = 1; i <= NCMD; i++) SEL[++nsel] = i
    say("remarks: " nsel " of " NCMD " translation units, " jobs " at a time, nice 19, passes " PASSES)
    make_jobdir(outdir)
    pick_hashtool()
    delete HASH; delete DID; delete DPATH; delete DHASH; delete USE
    NDEP = 0; NUSE = 0
    for (k = 1; k <= nsel; k++) {
        i = SEL[k]
        base = remark_base(i)
        FL = compile_flags(i)
        p1 = substr(FL, 1, index(FL, "\001") - 1)
        ccv = (p1 in CCVER) ? CCVER[p1] : cc_version(p1)
        sig = ccv "|" CCWD[i] "\001" FL
        KSIG[k] = sig
        KN[k] = -1
        if (use_cache) {
            p1 = outdir "/" base
            if (exists(p1 ".opt.yaml") && exists(p1 ".padded") && exists(p1 ".layout") && exists(p1 ".key")) KN[k] = read_own_key(p1 ".key", k, sig)
        }
    }
    split("", NEED)
    for (id = 1; id <= NDEP; id++) NEED[DPATH[id]] = 1
    hash_files(NEED)
    for (id = 1; id <= NDEP; id++) STALE[id] = HASH[DPATH[id]] != DHASH[id]
    nmiss = 0; cached = 0
    for (k = 1; k <= nsel; k++) {
        n = KN[k]
        same = n >= 0
        for (d = KFIRST[k]; n > 0 && same; n--) same = !STALE[USE[d++]]
        if (same) { cached++; continue }
        MISS[++nmiss] = k
    }
    delete DID; delete DPATH; delete DHASH; delete USE; delete KFIRST; delete STALE
    compiled = nmiss
    if (nmiss) {
        split("", NEED)
        nf = source_files(F)
        for (i = 1; i <= nf; i++) NEED[F[i]] = 1
        hash_files(NEED)
        ENVIRON["DOD_DRIVER"] = PROCINFO["pid"] ""
        write_jobs(outdir, nmiss, MISS, SEL, KSIG)
        split("", ORDER)
        run_stage("job", nmiss, jobs, "exec nice -n 19 ", outdir, ORDER)
    }
    bad = 0
    for (job = 1; job <= nmiss; job++) {
        k = MISS[job]; i = SEL[k]
        if (!(job in RES)) { RES[job] = -1; ERR[job] = "no result (compile stage status " STAGE_RC ")" }
        if (RES[job] + 0 != 0) {
            bad++
            err = ERR[job]
            sub(/^[ \t\n\r\f\v]+/, "", err); sub(/[ \t\n\r\f\v]+$/, "", err)
            if (length(err) > 300) err = substr(err, length(err) - 299)
            say("  FAIL " CSRC[i] ": " err)
        }
    }
    say("remarks: done, " compiled " compiled, " cached " unchanged, " bad " failed")
    cleanup()
    return bad
}

function write_jobs(outdir, nmiss, MISS, SEL, KSIG,    job, k, i, d, F2, nfl, argv, tmp, keyf, f, alive, mk) {
    alive = "{ " alive_test() "; } || { rm -rf -- " q(JOBDIR) "; exit 255; }"
    mk = JOBDIR "/dirs"
    for (job = 1; job <= nmiss; job++) printf "%d%c", job, 0 > mk
    close(mk)
    must("cd " q(JOBDIR) " && xargs -0 mkdir -- < dirs", "cannot create job directories")
    delete RES; delete ERR
    for (job = 1; job <= nmiss; job++) {
        k = MISS[job]; i = SEL[k]
        nfl = split(compile_flags(i), F2, "\001")
        argv = ""
        for (d = 1; d <= nfl; d++) {
            if (index(F2[d], "\n")) die("dod_scan: newline inside a compile argument of " CSRC[i])
            argv = argv " " q(F2[d])
        }
        JBASE[job] = remark_base(i); JCWD[job] = CCWD[i]; JSIG[job] = json_quote(KSIG[k])
        tmp = JOBDIR "/" job "/" JBASE[job]
        keyf = outdir "/" JBASE[job] ".key"
        f = JOBDIR "/job." job
        print "exec 3>&1 1>&2" > f
        print alive > f
        if (exists(keyf)) print "rm -f -- " q(keyf) > f
        print "( cd " q(JCWD[job]) " && exec" argv " " q("-foptimization-record-file=" tmp ".opt.yaml") " -MMD -MF " q(JOBDIR "/" job "/dep") " -MT x ) > " q(tmp ".layout") " 2> " q(tmp ".padded") > f
        print "r=$?" > f
        print "set --; for f in " q(tmp ".opt.yaml") " " q(tmp ".padded") " " q(tmp ".layout") "; do [ -e \"$f\" ] && set -- \"$@\" \"$f\"; done" > f
        print "mv -f -- \"$@\" " q(outdir "/") " || r=125" > f
        print "trap \"\" PIPE; echo \"" job " $r\" >&3 || { rm -rf -- " q(JOBDIR) "; exit 255; }" > f
        close(f)
    }
}

function run_stage(prefix, n, width, wrap, outdir, order,    i, list, cmd, line, A, r) {
    list = JOBDIR "/" prefix ".list"
    for (i = 1; i <= n; i++) print prefix "." (i in order ? order[i] : i) > list
    close(list)
    cmd = "cd " q(JOBDIR) " && sh=$(command -v dash || command -v sh) && x=/usr/bin/xargs && { [ -x $x ] || x=xargs; } && " wrap "$x -n 1 -P " (width < n ? width : n) " \"$sh\" < " prefix ".list"
    while ((r = (cmd | getline line)) > 0) {
        split(line, A, " ")
        if (prefix == "job") job_done(A[1] + 0, A[2] + 0, outdir)
    }
    STAGE_RC = close(cmd)
    if (r < 0) die("dod_scan: cannot read from the " prefix " stage")
    if (STAGE_RC >= 256 || STAGE_RC < 0) die("dod_scan: the " prefix " stage was killed (status " STAGE_RC ")")
}

function job_done(job, rc, outdir,    dep, t, D, nd, i, deps, NEED, E, ne, h, f, l) {
    dep = JOBDIR "/" job "/dep"
    if (rc == 0 && exists(dep)) {
        t = read_text(dep)
        gsub(/\\\n/, " ", t)
        nd = shlex_split(t, D)
        split("", NEED)
        for (i = 2; i <= nd; i++) { D[i] = normpath(join_path(JCWD[job], D[i])); NEED[D[i]] = 1 }
        hash_files(NEED)
        deps = ""
        for (i = 2; i <= nd; i++) {
            h = HASH[D[i]]
            deps = deps (i > 2 ? "," : "") "[" json_quote(D[i]) "," (h == "-" || h == "?" ? "null" : "\"" h "\"") "]"
        }
        write_text(outdir "/" JBASE[job] ".key", "{\"sig\":" JSIG[job] ",\"deps\":[" deps "]}")
    }
    RES[job] = rc
    if (rc == 0) return
    ne = 0
    f = outdir "/" JBASE[job] ".padded"
    while ((getline l < f) > 0) if (index(l, " error: ")) E[++ne] = l
    close(f)
    ERR[job] = ""
    for (i = (ne > 3 ? ne - 2 : 1); i <= ne; i++) ERR[job] = ERR[job] (ERR[job] == "" ? "" : "\n") E[i]
}

function parse_args(    i, a, name, val, hasval, eq) {
    OPT_ROOT = ""; OPT_PROJECT = ""; OPT_HASPROJECT = 0; OPT_HASJOBS = 0; OPT_OUT = ""; OPT_JOBS = "2"; OPT_NOCACHE = 0; CMD = ""; NNAMES = 0
    for (i = 1; i < ARGC; i++) {
        a = ARGV[i]
        if (a == "--help" || a == "-h") usage(0)
        if (substr(a, 1, 2) == "--") {
            eq = index(a, "=")
            name = eq ? substr(a, 3, eq - 3) : substr(a, 3)
            if (name == "no-cache" && !eq) { OPT_NOCACHE = 1; continue }
            if ((name == "update-baseline" || name == "update-budget") && !eq) continue
            if (name !~ /^(root|project|out|jobs|binary|seconds|limit|check|cache)$/) usage(2)
            if (eq) val = substr(a, eq + 1)
            else { if (i + 1 >= ARGC) usage(2); val = ARGV[++i] }
            if (name == "root") OPT_ROOT = val
            else if (name == "project") { OPT_PROJECT = val; OPT_HASPROJECT = 1 }
            else if (name == "out") OPT_OUT = val
            else if (name == "jobs") { OPT_JOBS = val; OPT_HASJOBS = 1 }
        } else if (CMD == "") CMD = a
        else NAMES[++NNAMES] = a
    }
    if (OPT_JOBS !~ /^[0-9]+$/ || OPT_JOBS + 0 < 1) usage(2)
    OPT_JOBS = OPT_JOBS + 0 > 4 ? 4 : OPT_JOBS + 0
}

function self_path(    i, p) {
    for (i = 1; (i in PROCINFO["argv"]); i++) {
        p = PROCINFO["argv"][i]
        if (p == "--") break
        if ((p == "-f" || p == "-E") && PROCINFO["argv"][i + 1] ~ /dod_scan\.awk$/) return PROCINFO["argv"][i + 1]
    }
    return ""
}

function reexec(extra,    cmd, i, rc) {
    cmd = "LC_ALL=C exec gawk -f " q(SELF) extra " --"
    for (i = 1; i < ARGC; i++) cmd = cmd " " q(ARGV[i])
    fflush("")
    ENVIRON["DOD_WRAPPER"] = PROCINFO["pid"] ""
    rc = system(cmd)
    EXITING = 1
    exit (rc >= 256 ? 130 : rc)
}

function main(    outdir, TARGETS, have, bad, s) {
    PASSES = "loop-vectorize|licm|gvn|regalloc|slp-vectorizer|inline"
    FLAG_TAKES_ARG["-o"]; FLAG_TAKES_ARG["-MF"]; FLAG_TAKES_ARG["-MT"]
    FLAG_DROPPED["-c"]; FLAG_DROPPED["-MMD"]; FLAG_DROPPED["-MD"]; FLAG_DROPPED["-MP"]; FLAG_DROPPED["-g"]; FLAG_DROPPED["-w"]
    SELF = self_path()
    if (SELF == "") { print "dod_scan: run me as: gawk -f path/to/dod_scan.awk -- ..." > "/dev/stderr"; exit 2 }
    CWD = capture("pwd -P"); sub(/\n$/, "", CWD)
    if (substr(SELF, 1, 1) != "/") SELF = normpath(CWD "/" SELF)
    HERE = dirname(SELF)
    if (ARGV[1] == "selftest-awk" && !("dod_selftest" in FUNCTAB)) reexec(" -f " q(HERE "/dod_scan-selftest.awk"))
    if (ARGV[1] == "records" && !("dod_records_start" in FUNCTAB)) reexec(" -f " q(HERE "/dod_scan-records.awk"))
    if (ENVIRON["LC_ALL"] != "C") reexec(("dod_selftest" in FUNCTAB ? " -f " q(HERE "/dod_scan-selftest.awk") : "") ("dod_records_start" in FUNCTAB ? " -f " q(HERE "/dod_scan-records.awk") : ""))
    parse_args()
    if (CMD == "selftest-awk") { s = "dod_selftest"; bad = @s(); finish(bad ? 1 : 0) }
    if (CMD != "remarks" && CMD != "records") {
        if (CMD ~ /^(profile|aggregate|report|bytes|all|selftest)$/) {
            print "dod_scan.awk: " CMD " is not converted yet: run ./dynajs tools/dod_scan.js " CMD > "/dev/stderr"
            finish(2)
        }
        usage(2)
    }
    if (OPT_HASPROJECT && (!exists(OPT_PROJECT) || isdir(OPT_PROJECT))) die("dod_scan: no such project file: " OPT_PROJECT)
    if (CMD != "records" && OPT_ROOT != "" && !isdir(OPT_ROOT)) die("dod_scan: no such root directory: " OPT_ROOT)
    if (CMD == "records") {
        if (!("dod_records_start" in FUNCTAB)) reexec(" -f " q(HERE "/dod_scan-records.awk"))
        s = "dod_records_start"
        @s()
        return
    }
    configure(OPT_ROOT, OPT_PROJECT)
    outdir = OPT_OUT != "" ? abspath(OPT_OUT) : normpath(OUT_DEFAULT)
    must("mkdir -p -- " q(outdir), "cannot create " outdir)
    have = 0
    if (NNAMES) {
        if (!target_files(NAMES, NNAMES, TARGETS)) { say("dod_scan: no C files to scan"); finish(0) }
        have = 1
    }
    bad = remarks(outdir, OPT_JOBS, TARGETS, have, !OPT_NOCACHE)
    finish(bad ? 1 : 0)
}

function jv(J, path) { return (("v", path) in J) ? J["v", path] : "" }

function js_regex(rx,    i, n, c, d, out, cls, groups) {
    n = length(rx); out = ""; JSGROUP = 0; groups = 0; cls = 0
    for (i = 1; i <= n; i++) {
        c = substr(rx, i, 1)
        if (c == "\\") {
            d = substr(rx, ++i, 1)
            if (d == "n") out = out "\n"
            else if (d == "t") out = out "\t"
            else if (d == "r") out = out "\r"
            else if (d == "d") out = out (cls ? "0-9" : "[0-9]")
            else if (cls && d == "s") out = out "[:space:]"
            else if (cls && d == "w") out = out "[:alnum:]_"
            else if (!cls && d == "D") out = out "[^0-9]"
            else if (!cls && index("sSwWB", d)) out = out "\\" d
            else if (!cls && d == "b") out = out "\\y"
            else if (d == "" || d ~ /[A-Za-z0-9]/) die("dod_scan: probe_regex: \\" d " has no gawk form")
            else out = out "\\" d
            continue
        }
        if (cls) {
            if (c == "]") cls = 0
            out = out (c == "[" ? "\\[" : c)
            continue
        }
        if (c == "[") {
            cls = 1; out = out c
            if (substr(rx, i + 1, 1) == "^") { out = out "^"; i++ }
            if (substr(rx, i + 1, 1) == "]") die("dod_scan: probe_regex: an empty class has no gawk form")
            continue
        }
        if (c == "(") {
            groups++
            if (substr(rx, i + 1, 1) == "?") {
                if (substr(rx, i + 2, 1) != ":") die("dod_scan: probe_regex: lookaround and named groups have no gawk form")
                i += 2
            } else if (!JSGROUP) JSGROUP = groups
            out = out "("
            continue
        }
        if (c == "^") { groups++; out = out "(^|\n)"; continue }
        if (c == "$") { groups++; out = out "(\n|$)"; continue }
        if (c == ".") { out = out "[^\n\r]"; continue }
        if (index("*+?}", c) && substr(rx, i + 1, 1) == "?") die("dod_scan: probe_regex: lazy quantifiers have no gawk form")
        out = out c
    }
    if (!JSGROUP) die("dod_scan: probe_regex needs a capture group")
    return out
}

function unit_name(r) {
    if (r ~ "[\200-\377]") {
        gsub("[\360-\367][\200-\277][\200-\277][\200-\277]", "__", r)
        gsub("[\300-\357][\200-\277]+", "_", r)
    }
    gsub(/[^A-Za-z0-9_.-]/, "_", r)
    return r
}

function tail_flags(    s, k) {
    s = ""
    for (k = 1; k <= NHARD; k++) s = s HARD[k] "\001"
    return s "-S\001-o\001/dev/null\001-Wno-everything\001-Wpadded\001-Xclang\001-fdump-record-layouts-complete\001-fsave-optimization-record=yaml\001-foptimization-record-passes=" PASSES
}

function dep_id(e,    k, id) {
    if (e !~ /^"([^"\\]|\\.)*",("[0-9a-f]*"|null)$/) return 0
    id = ++NDEP
    DID[e] = id
    if (substr(e, length(e) - 4) == ",null") { DHASH[id] = "-"; DPATH[id] = json_unquote(substr(e, 1, length(e) - 5)) }
    else { k = match(e, /,"[0-9a-f]*"$/); DHASH[id] = substr(e, k + 2, length(e) - k - 2); DPATH[id] = json_unquote(substr(e, 1, k - 1)) }
    return id
}

function alive_test(    s) {
    s = "kill -0 " PROCINFO["pid"] " 2>/dev/null"
    if (ENVIRON["DOD_WRAPPER"] == PROCINFO["ppid"]) s = s " && kill -0 " PROCINFO["ppid"] " 2>/dev/null"
    return s
}

BEGIN { main() }

END { if (!EXITING) cleanup() }
