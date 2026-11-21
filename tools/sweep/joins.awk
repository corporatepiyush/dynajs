function jraw(p,   s) {
    if (p in OVR) { if (!(p in JCACHE)) JCACHE[p] = slurp(OVR[p]); return JCACHE[p] }
    if (MEMMODE) return MEM[p]
    if (p in JCACHE) return JCACHE[p]
    s = slurp(JROOT "/" p)
    if (p !~ /^tests\/agent\//) JCACHE[p] = s
    return s
}
function jhas(p) { return p in JHAVE }
function jlines(p,   n, i, off, A) {
    if (p == JL_CUR) return
    n = split(jraw(p), A, "\n")
    if (n == 0) { n = 1; A[1] = "" }
    split("", JL_TEXT)
    split("", JL_OFF)
    off = 1
    for (i = 1; i <= n; i++) { JL_TEXT[i] = A[i]; JL_OFF[i] = off; off += length(A[i]) + 1 }
    JL_N = n
    JL_CUR = p
}
function jline(p, off,   lo, hi, m) {
    jlines(p)
    lo = 1
    hi = JL_N
    while (lo < hi) {
        m = int((lo + hi + 1) / 2)
        if (JL_OFF[m] <= off) lo = m
        else hi = m - 1
    }
    return lo
}
function jtext(p, ln) { jlines(p); return JL_TEXT[ln] }

function want_id(id) { return wanted(IDX[id]) }
function emit_note(id, p, ln, note, sev,   r) {
    r = IDX[id]
    if (!wanted(r)) return
    add_result(r, p, ln, norm_snip(note), sev)
}
function emit_at(id, p, off, note,   ln) {
    ln = jline(p, off)
    emit_note(id, p, ln, note != "" ? note : jtext(p, ln), "")
}

function jcode(p) {
    if (!(p in JC)) JC[p] = mask(jraw(p), 0)
    return JC[p]
}
function jfns(p,   i, k) {
    if (p in JFN_N) return
    split_fns(jcode(p))
    k = ""
    for (i = 1; i <= NFN; i++) {
        NENT++
        E_FILE[NENT] = p; E_NAME[NENT] = FN_NAME[i]; E_OPEN[NENT] = FN_OPEN[i]; E_CLOSE[NENT] = FN_CLOSE[i]; E_PARAMS[NENT] = FN_PARAMS[i]; E_HDR[NENT] = FN_HDR[i]
        if (i == 1) JFN_FIRST[p] = NENT
        if (!((p, FN_NAME[i]) in JFN_LOCAL)) JFN_LOCAL[p, FN_NAME[i]] = NENT
        else JFN_LOCAL[p, FN_NAME[i]] = JFN_LOCAL[p, FN_NAME[i]] " " NENT
    }
    JFN_N[p] = NFN
}
function is_csrc(p) { return p ~ /^src\/.*\.[ch]$/ }
function fn_index(   i, p, k, e) {
    if (HAVE_FNIDX) return
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (!is_csrc(p)) continue
        jfns(p)
        for (k = 0; k < JFN_N[p]; k++) {
            e = JFN_FIRST[p] + k
            FNIDX[E_NAME[e]] = (E_NAME[e] in FNIDX) ? FNIDX[E_NAME[e]] " " e : e ""
        }
    }
    HAVE_FNIDX = 1
}
function fn_def(p, name,   a) {
    if ((p, name) in JFN_LOCAL) { split(JFN_LOCAL[p, name], a, " "); return a[1] + 0 }
    fn_index()
    if (name in FNIDX) { split(FNIDX[name], a, " "); return a[1] + 0 }
    return 0
}
function fn_text(e, incl) { return substr(jcode(E_FILE[e]), E_OPEN[e], E_CLOSE[e] - E_OPEN[e] + incl) }
function fn_at_j(p, idx,   k, e, best) {
    jfns(p)
    for (k = 0; k < JFN_N[p]; k++) {
        e = JFN_FIRST[p] + k
        if (E_OPEN[e] <= idx) best = e
        else break
    }
    return (best && idx <= E_CLOSE[best]) ? best : 0
}
function first_word_hit(s, re, needend,   P, M, n, i) {
    n = scan(s, re, P, M)
    for (i = 1; i <= n; i++) {
        if (!wb(s, P[i])) continue
        if (needend && M[i] ~ /[A-Za-z0-9_]$/ && iw(ch(s, P[i] + length(M[i])))) continue
        FWH_M = M[i]
        return P[i]
    }
    return 0
}

function j_B01(   i, p, code, P, M, n, k, m, name, es, ne, E, e, key, seen, body, t, sline, tm) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (!is_csrc(p) || jraw(p) !~ /dyn_(pool_submit|aio_offload)/) continue
        jfns(p)
        code = jcode(p)
        n = scan(code, @/(dyn_pool_submit(_cpu)?|dyn_aio_offload(_cpu)?)\s*\(\s*([^,()]|\([^()]*\))+,\s*[A-Za-z_][A-Za-z0-9_]*\s*,/, P, M)
        for (k = 1; k <= n; k++) {
            if (!wb(code, P[k])) continue
            m = M[k]
            sub(/\s*,$/, "", m)
            match(m, /[A-Za-z0-9_]+$/)
            name = substr(m, RSTART)
            if ((p, name) in JFN_LOCAL) es = JFN_LOCAL[p, name]
            else { fn_index(); es = (name in FNIDX) ? FNIDX[name] : "" }
            ne = split(es, E, " ")
            for (e = 1; e <= ne; e++) {
                key = E_FILE[E[e]] ":" name
                if (key in seen) continue
                seen[key] = 1
                body = fn_text(E[e], 0)
                t = first_touch(body)
                if (t) {
                    tm = trim(FWH_M)
                    emit_at("B01", E_FILE[E[e]], E_OPEN[E[e]] + t - 1, "work fn " name " (submitted at " p ":" jline(p, P[k]) ") touches " tm)
                }
            }
        }
    }
}
function first_touch(s) { return first_word_hit(s, @/JS_[A-Z][A-Za-z0-9_]*\s*\(|JSContext|ctx\s*->|JSValue/, 1) }

function j_B02(   i, p, k, e, body, P, M, n, j, name) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p !~ /^src\/modules\/.*\.c$/) continue
        jfns(p)
        for (k = 0; k < JFN_N[p]; k++) {
            e = JFN_FIRST[p] + k
            if (E_HDR[e] !~ /\(\s*JSContext\s*\*\s*[A-Za-z0-9_]+\s*,\s*JSValueConst\s+[A-Za-z0-9_]+\s*,\s*int\s+[A-Za-z0-9_]+\s*,\s*JSValueConst\s*\*\s*[A-Za-z0-9_]+/) continue
            body = fn_text(e, 0)
            if (body !~ /inflate|deflate|EVP_|SHA|HMAC|PKCS5_|BZ2_|ZSTD_|LZ4_|Brotli|compress|encrypt|decrypt/) continue
            n = scan(body, @/[A-Za-z0-9_]+\s*\(/, P, M)
            for (j = 1; j <= n; j++) {
                name = M[j]
                sub(/\s*\($/, "", name)
                if (name !~ /^(inflate[A-Za-z0-9_]*|deflate[A-Za-z0-9_]*|EVP_(Digest|Cipher|Encrypt|Decrypt|PKEY_sign|PKEY_verify|DigestSign|DigestVerify)[A-Za-z0-9_]*|SHA(1|224|256|384|512)(_Update|_Final)?|HMAC(_Update)?|PKCS5_[A-Za-z0-9_]+|BZ2_[A-Za-z0-9_]+|ZSTD_(de)?compress[A-Za-z0-9_]*|LZ4_[A-Za-z0-9_]+|Brotli[A-Za-z0-9_]+|[A-Za-z0-9_]+_(decompress|compress|encrypt|decrypt|inflate|deflate))$/) continue
                emit_at("B02", p, E_OPEN[e] + P[j] - 1, E_NAME[e] " calls " name " on the JS thread")
                break
            }
        }
    }
}

function ids_into(s, SET,   A, n, i, t) {
    n = split(s, A, /[^A-Za-z0-9_$]+/)
    for (i = 1; i <= n; i++) {
        t = A[i]
        if (t ~ /^[0-9]/) sub(/^[0-9]+/, "", t)
        if (t != "") SET[t] = 1
    }
}
function used_name(s, name,   from, p, e, L, n, c, j, b) {
    L = length(s)
    n = length(name)
    for (from = 1; (p = index_from(s, name, from)); from = p + 1) {
        if (p > 1 && index(WORD, substr(s, p - 1, 1))) {
            continue
        }
        e = p + n
        if (e <= L && index(WORD, substr(s, e, 1))) continue
        for (j = e; j <= L && substr(s, j, 1) ~ /^\s$/; j++) ;
        c = substr(s, j, 1)
        if (c != "" && index(":(=", c)) return 1
        for (b = p - 1; b >= 1 && substr(s, b, 1) ~ /^\s$/; b--) ;
        if (b < p - 1 && b >= 8 && substr(s, b - 7, 8) == "function" && (b == 8 || !index(WORD, substr(s, b - 8, 1)))) return 1
    }
    return 0
}
function parse_params(t, open,   d, i, c, start, parts, np, L, p, k, opt) {
    L = length(t)
    start = open + 1
    for (i = open; i <= L; i++) {
        c = substr(t, i, 1)
        if (c == "(" || c == "[" || c == "{") d++
        else if (c == "<" && substr(t, i - 1, 1) != "=") d++
        else if (c == ")" || c == "]" || c == "}") { if (--d == 0) { parts[++np] = substr(t, start, i - start); break } }
        else if (c == ">" && substr(t, i - 1, 1) != "=") d--
        else if (c == "," && d == 1) { parts[++np] = substr(t, start, i - start); start = i + 1 }
    }
    PP_REQ = PP_TOTAL = PP_REST = 0
    for (k = 1; k <= np; k++) {
        p = trim(parts[k])
        if (p == "" || p ~ /^this\s*:/) continue
        if (index(p, "...") == 1) { PP_REST = 1; continue }
        PP_TOTAL++
        if (p ~ /^[A-Za-z0-9_$]+\s*\?/) opt = 1
        gsub(/=>/, "", p)
        if (index(p, "=")) opt = 1
        if (!opt) PP_REQ++
    }
}
function decl_name(m) {
    sub(/\s*\($/, "", m)
    sub(/\s*\??\s*$/, "", m)
    if (substr(m, length(m)) == ">") { sub(/<.*$/, "", m); sub(/\s*\??\s*$/, "", m) }
    match(m, /[A-Za-z_$][A-Za-z0-9_$]*$/)
    return substr(m, RSTART)
}
function j_C01(   i, p, m, MODS, MORDER, nm, dts, types, mod, a, srcs, dtsall, k, j, tok, srctext, allsrc, haveall, P, M, n, name, num, lens_n, LF, LI, LN, LORDER, nl, t, SO, ns, SIG_FN, SIG_IDX, SIG_REQ, SIG_TOT, SIG_REST, SIG_LIST, S, cnt, q, lit, en, off, minreq, maxtot, rest, u, U, nu, any, found) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p ~ /^src\/types\/.*\.d\.ts$/) ids_into(mask(jraw(p), 1), types)
        if (!match(p, /^src\/modules\/[^\/]+\//)) continue
        m = substr(p, 13, RLENGTH - 13)
        if (!(m in MODS)) { MODS[m] = 1; MORDER[++nm] = m }
        if (p == "src/modules/" m "/" m ".d.ts") dts[m] = p
        if (p ~ /\.d\.ts$/) dtsall[m] = dtsall[m] p "\n"
        else if (p ~ /\.(c|h|js)$/) srcs[m] = srcs[m] p "\n"
    }
    for (a = 1; a <= nm; a++) {
        mod = MORDER[a]
        if (!(mod in dts)) continue
        t = mask(jraw(dts[mod]), 0)
        split("", tok)
        n = split(dtsall[mod], S, "\n")
        for (j = 1; j < n; j++) ids_into(mask(jraw(S[j]), 1), tok)
        srctext = ""
        ns = split(srcs[mod], SO, "\n")
        for (j = 1; j < ns; j++) srctext = srctext (j > 1 ? "\n" : "") jraw(SO[j])
        split("", LF); split("", LI); split("", LN); split("", LORDER); split("", lens_n)
        nl = 0
        for (j = 1; j < ns; j++) {
            p = SO[j]
            if (p !~ /\.c$/) continue
            n = scan(jraw(p), @/JS_(CFUNC_(MAGIC_)?DEF|CGETSET_(MAGIC_)?DEF|ITERATOR_NEXT_DEF|PROP_[A-Za-z0-9_]+_DEF|ALIAS_DEF)\s*\(\s*"[^"]+"(\s*,\s*[0-9]+)?/, P, M)
            for (k = 1; k <= n; k++) {
                if (!wb(jraw(p), P[k])) continue
                name = M[k]
                sub(/^[^"]*"/, "", name)
                num = name
                sub(/".*$/, "", name)
                sub(/^[^"]*"/, "", num)
                sub(/^\s*,\s*/, "", num)
                if (name ~ /^\[|^Symbol\.|^(next|return|throw)$/) continue
                if (!(name in tok) && !(name in types)) emit_at("C01", p, P[k], mod ": \"" name "\" exported, not in any " mod " d.ts (outside comments)")
                if (num != "" && M[k] ~ /CFUNC/) {
                    if (!(name in lens_n)) LORDER[++nl] = name
                    q = ++lens_n[name]
                    LF[name, q] = p; LI[name, q] = P[k]; LN[name, q] = num + 0
                }
            }
        }
        split("", SIG_FN); split("", SIG_IDX); split("", SIG_REQ); split("", SIG_TOT); split("", SIG_REST); split("", SIG_LIST)
        cnt = 0
        n = scan(t, @/(^|\n)[ \t]*(export\s+)?(declare\s+)?(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*(<([^<>]|<[^<>]*>)*>)?\s*\(/, P, M)
        for (k = 1; k <= n; k++) {
            off = P[k]
            m = M[k]
            if (substr(m, 1, 1) == "\n") { off++; m = substr(m, 2) }
            name = decl_name(m)
            if (name ~ /^(if|for|while|switch|return|new|constructor|typeof|keyof|function)$/) continue
            parse_params(t, off + length(m) - 1)
            if (!(name in SIG_IDX)) { SIG_IDX[name] = off; SIG_LIST[++cnt] = name; SIG_REQ[name] = PP_REQ; SIG_TOT[name] = PP_TOTAL }
            if (PP_REQ < SIG_REQ[name]) SIG_REQ[name] = PP_REQ
            if (PP_TOTAL > SIG_TOT[name]) SIG_TOT[name] = PP_TOTAL
            if (PP_REST) SIG_REST[name] = 1
            if (m ~ /(^|[^A-Za-z0-9_])function\s/) SIG_FN[name] = 1
        }
        for (k = 1; k <= cnt; k++) {
            name = SIG_LIST[k]
            if (!(name in SIG_FN)) continue
            if (index(srctext, "\"" name "\"") || (!index(name, "$") && used_name(srctext, name))) continue
            if (index(name, "$")) {
                en = ere_esc(name)
                lit = "(^|[^A-Za-z0-9_])(function\\s+" en "($|[^A-Za-z0-9_])|" en "\\s*[:(=])"
                if (srctext ~ lit) continue
            }
            found = 0
            for (i = 1; i <= NJ && !found; i++) if (is_csrc(JF[i]) && index(jraw(JF[i]), "\"" name "\"")) found = 1
            if (!found) emit_at("C02", dts[mod], SIG_IDX[name], mod ": " name "() declared, no source names it")
        }
        for (k = 1; k <= nl; k++) {
            name = LORDER[k]
            if (!(name in SIG_IDX)) continue
            for (u = 1; u <= lens_n[name]; u++) {
                num = LN[name, u]
                if (num < SIG_REQ[name] || (num > SIG_TOT[name] && !(name in SIG_REST))) emit_at("C03", LF[name, u], LI[name, u], mod ": " name " length " num ", d.ts params " SIG_REQ[name] ".." SIG_TOT[name] ((name in SIG_REST) ? "+rest" : ""))
            }
        }
    }
}

function kit_rx(p,   a, b, inner) {
    gsub(/[.+?^$()|[\]\\]/, "\\\\&", p)
    gsub(/\*/, "[^/]*", p)
    while (match(p, /\{[^}]*\}/)) {
        inner = substr(p, RSTART + 1, RLENGTH - 2)
        gsub(/,/, "|", inner)
        p = substr(p, 1, RSTART - 1) "(" inner ")" substr(p, RSTART + RLENGTH)
    }
    return "^" p "$"
}
function kit_in(LIST, n, f,   i, e, neg, p, m, hit) {
    for (i = 1; i <= n; i++) {
        e = LIST[i]
        neg = substr(e, 1, 1) == "!"
        p = neg ? substr(e, 2) : e
        if (p ~ /\/$/) m = index(f, p) == 1
        else if (p ~ /[*{]/) { if (!(p in KITRX)) KITRX[p] = kit_rx(p); m = f ~ KITRX[p] }
        else m = f == p
        if (m) { if (neg) return 0; hit = 1 }
    }
    return hit
}
function j_D01(   mt, L, n, i, c, nc, FUZZ, nf, BYDIR, p, mod, dirs, nd, d, TF, ntf, seen, k, j, has, KL, nk, KITS, kseen, nks, kit, mrx, alt, gaps, ng, vals, row, COL, A, na, v, f, CH_, nch) {
    if (!jhas("tools/modules.tsv")) return
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p ~ /^src\/fuzz\/.*\.c$/) FUZZ[++nf] = p
        if (match(p, /^tests\/[^\/]+\//)) {
            d = substr(p, 1, RLENGTH)
            if (p ~ /\.(js|mjs|c)$/) BYDIR[d] = BYDIR[d] p "\n"
        }
    }
    split("hostile nul limits mallocfail gc interrupt fuzz", COL, " ")
    split("", CH_)
    nch = 0
    for (j = 1; j <= NPATH; j++) if (PATHS[j] ~ /\.[ch]$/) CH_[++nch] = PATHS[j]
    n = split(jraw("tools/modules.tsv"), L, "\n")
    R18_TSV = "module\ttestFiles\thostile\tnul\tlimits\tmallocfail\tgc\tinterrupt\tfuzz\tgaps\n"
    R18_N = 0
    for (i = 2; i <= n; i++) {
        nc = split(L[i], c, "\t")
        if (nc < 8 || c[2] != "module") continue
        mod = c[1]
        split("", dirs)
        nd = split(trim(c[8]), dirs, /[[:space:]]+/)
        if (!nd) dirs[++nd] = "tests/" mod
        split("", TF); split("", seen)
        ntf = 0
        for (d = 1; d <= nd; d++) {
            sub(/\/?$/, "/", dirs[d])
            if (dirs[d] ~ /^tests\/[^\/]+\/$/) {
                na = split(BYDIR[dirs[d]], A, "\n")
                for (j = 1; j < na; j++) if (!(A[j] in seen)) { seen[A[j]] = 1; TF[++ntf] = A[j] }
            } else for (j = 1; j <= NJ; j++) if (index(JF[j], dirs[d]) == 1 && JF[j] ~ /\.(js|mjs|c)$/ && !(JF[j] in seen)) { seen[JF[j]] = 1; TF[++ntf] = JF[j] }
        }
        split("000000", has, "")
        has[1] = has[2] = has[3] = has[4] = has[5] = has[6] = 0
        for (j = 1; j <= ntf; j++) {
            v = jraw(TF[j])
            for (k = 1; k <= 6; k++) if (!has[k] && r18_col(k, TF[j], v)) has[k] = 1
        }
        split("", KL); split("", KITS); split("", kseen)
        nk = split(trim(c[5]), KL, /[[:space:]]+/)
        nks = 0
        for (j = 1; j <= nk; j++) if (KL[j] !~ /[*{!]/ && KL[j] !~ /\/$/ && !(KL[j] in kseen)) { kseen[KL[j]] = 1; KITS[++nks] = KL[j] }
        if (nk) for (j = 1; j <= nch; j++) if (!(CH_[j] in kseen) && kit_in(KL, nk, CH_[j])) { kseen[CH_[j]] = 1; KITS[++nks] = CH_[j] }
        alt = mod
        gsub(/-/, "_", alt)
        alt = ere_esc(alt)
        for (j = 1; j <= nks; j++) {
            kit = KITS[j]
            sub(/^.*\//, "", kit)
            sub(/\.[ch]$/, "", kit)
            sub(/^dyn-/, "", kit)
            gsub(/-/, "_", kit)
            alt = alt "|" ere_esc(kit)
        }
        mrx = "(^|/)fuzz_(" alt ")|modules/" ere_esc(mod) "/"
        has[7] = 0
        for (j = 1; j <= nf && !has[7]; j++) {
            if (FUZZ[j] ~ mrx) has[7] = 1
            else if (index(jraw(FUZZ[j]), "modules/" mod "/") || index(jraw(FUZZ[j]), "fuzz_")) { if (jraw(FUZZ[j]) ~ mrx) has[7] = 1 }
        }
        gaps = ""
        ng = 0
        row = mod "\t" ntf
        for (k = 1; k <= 7; k++) {
            row = row "\t" has[k]
            if (!has[k]) { gaps = gaps (ng ? "," : "") COL[k]; ng++ }
        }
        R18_TSV = R18_TSV row "\t" gaps "\n"
        R18_ROW[++R18_N] = row "\t" gaps
        if (ng) {
            p = dirs[1]
            sub(/\/$/, "", p)
            emit_note("D01", p, 1, mod " missing: " gaps, ng >= 4 ? "med" : "low")
        }
    }
    HAVE_R18 = 1
    if (R18_N == 0) R18_TSV = R18_TSV "\n"
}

function words_of(raw, key, SET, ORD,   P, M, n, A, na, i, m) {
    n = scan(raw, "(^|\n)" key "=\"[^\"]*\"", P, M)
    if (!n) return
    m = M[1]
    sub(/^[^"]*"/, "", m)
    sub(/"$/, "", m)
    na = split(trim(m), A, /[[:space:]]+/)
    for (i = 1; i <= na; i++) if (!(A[i] in SET)) { SET[A[i]] = 1; ORD[++NWORDS] = A[i] }
}
function j_E01(   run, raw, targets, TO, P, M, n, i, k, m, LAB, NAMES, na, off, lidx, lbody, nl, e, body, R_IDX, R_BODY, RO, nr, name, inT, inAny, p, b, A, other, f, t, q, pos, OTH, noth, k2, found) {
    run = "tests/ctest/run.sh"
    if (!jhas(run)) return
    raw = jraw(run)
    NWORDS = 0
    words_of(raw, "TARGETS", targets, TO)
    words_of(raw, "SAN_TARGETS", targets, TO)
    n = scan(raw, @/(^|\n)[ \t]*[A-Za-z0-9_-]+(\s*\|\s*[A-Za-z0-9_-]+)*\)[ \t]*/, P, M)
    for (i = 1; i <= n; i++) {
        off = P[i]
        m = M[i]
        e = off + length(m)
        if (e <= length(raw) && substr(raw, e, 1) != "\n") continue
        if (substr(m, 1, 1) == "\n") { off++; m = substr(m, 2) }
        nl++
        lidx[nl] = off
        lbody[nl] = e
        sub(/^[ \t]*/, "", m)
        sub(/\)[ \t]*$/, "", m)
        LAB[nl] = m
    }
    for (i = 1; i <= nl; i++) {
        body = substr(raw, lbody[i], (i < nl ? lidx[i + 1] : length(raw) + 1) - lbody[i])
        na = split(LAB[i], NAMES, /\s*\|\s*/)
        for (k = 1; k <= na; k++) {
            if (!(NAMES[k] in R_IDX)) RO[++nr] = NAMES[k]
            R_IDX[NAMES[k]] = lidx[i]
            R_BODY[NAMES[k]] = body
        }
    }
    for (i = 1; i <= nr; i++) {
        name = RO[i]
        body = R_BODY[name]
        n = scan(body, @/[A-Za-z0-9_.\/$-]+\.c/, P, M)
        for (k = 1; k <= n; k++) {
            if (iw(ch(body, P[k] + length(M[k])))) continue
            b = M[k]
            sub(/^.*\//, "", b)
            inAny[b] = 1
            if (name in targets) inT[b] = 1
        }
        n = scan(body, @/test_[A-Za-z0-9_]+/, P, M)
        for (k = 1; k <= n; k++) {
            if (!wb(body, P[k])) continue
            b = M[k] ".c"
            inAny[b] = 1
            if (name in targets) inT[b] = 1
        }
    }
    for (i = 1; i <= NWORDS; i++) {
        t = TO[i]
        if (!(t in R_IDX) && t !~ /^tsan-/) emit_at("E02", run, index(raw, t), "TARGETS entry " t " has no case recipe")
    }
    for (i = 1; i <= nr; i++) {
        name = RO[i]
        body = R_BODY[name]
        n = scan(body, @/(^|\s)tests\/[A-Za-z0-9_.\/-]+\.c/, P, M)
        for (k = 1; k <= n; k++) {
            if (iw(ch(body, P[k] + length(M[k])))) continue
            q = trim(M[k])
            if (!jhas(q)) emit_at("E02", run, R_IDX[name], "recipe " name " names missing " q)
        }
    }
    for (i = 1; i <= NJ; i++) {
        f = JF[i]
        if (f != run && (f ~ /\.(sh|bash)$/ || f ~ /^tools\/.*\.js$/)) OTH[++noth] = jraw(f)
    }
    for (i = 1; i <= NJ; i++) {
        f = JF[i]
        if (f !~ /^tests\/(.*\/)?test_[^\/]*\.c$/) continue
        body = jraw(f)
        pos = first_word_hit(body, @/int\s+main\s*\(/, 0)
        if (!pos) continue
        b = f
        sub(/^.*\//, "", b)
        t = b
        sub(/\.c$/, "", t)
        gsub(/_/, "-", t)
        if ((b in inT) || (t in targets)) continue
        if (b in inAny) emit_at("E01", f, pos, b " has a run.sh recipe that is not in TARGETS")
        else {
            found = 0
            for (k2 = 1; k2 <= noth && !found; k2++) if (index(OTH[k2], b)) found = 1
            if (!found) emit_at("E01", f, pos, b " is built by no run.sh recipe or other script")
        }
    }
}

function j_E03(   skip, L, n, i, p, c, suite, names, base, f, raw, P, M, k, m, v, off, st, hit, t, tbase, line, fbase, ref, at, last) {
    if (jhas("tests/known-unrun.txt")) {
        n = split(jraw("tests/known-unrun.txt"), L, "\n")
        for (i = 1; i <= n; i++) if (L[i] != "" && substr(L[i], 1, 1) != "#") { split(L[i], c, "\t"); skip[trim(c[1])] = 1 }
    }
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p ~ /^tests\/.*\/(test_|bb_)[^\/]*\.js$/ && p !~ /\/lib\// && p !~ /_child\.js$/ && p !~ /^tests\/(sdl|ui|raylib|uring|agent)\// && !(p in skip)) {
            suite[p] = 1
            base = p
            sub(/^.*\//, "", base)
            names[base] = p
        }
    }
    for (i = 1; i <= NJ; i++) {
        f = JF[i]
        if (f !~ /^tests\/.*\.(js|mjs)$/) continue
        raw = jraw(f)
        fbase = f
        sub(/^.*\//, "", fbase)
        if (f in suite) {
            if (raw !~ / assert\(| throw | eq\(| ok\(| check\(|\.eq\(|\.ok\(/ && raw !~ /(^|[^A-Za-z0-9_])(assert[A-Za-z0-9_]*\s*\(|throw($|[^A-Za-z0-9_])|exit\s*\(|fail[A-Za-z0-9_]*\s*\(|expect[A-Za-z0-9_]*\s*\(|check[A-Za-z0-9_]*\s*\(|eq\s*\(|ok\s*\(|deepEqual|same\s*\(|t\.[A-Za-z0-9_]+\s*\(|run[A-Za-z0-9_]*\s*\(|case[A-Za-z0-9_]*\s*\(|test[A-Za-z0-9_]*\s*\()|from\s+["'][^"']*\/lib\/(kit|assert|harness|check)/) emit_note("E03", f, 1, fbase " has no assertion", "")
            if (index(raw, "ections") && raw ~ /lib\/kit\.js["']/) {
                n = scan(raw, @/(^|\n)const\s+[A-Za-z0-9_]+\s*=\s*[A-Za-z0-9_]*[sS]ections\s*\(/, P, M)
                if (n) {
                    off = P[1]
                    m = M[1]
                    if (substr(m, 1, 1) == "\n") { off++; m = substr(m, 2) }
                    sub(/^const\s+/, "", m)
                    match(m, /^[A-Za-z0-9_]+/)
                    v = substr(m, 1, RLENGTH)
                    if (raw !~ ("(^|[^A-Za-z0-9_])" v "\\.end\\s*\\(")) emit_at("E09", f, off, v " = sections(...) never calls " v ".end()")
                }
            }
        }
        if (f != "tests/lib/services.js" && index(raw, "ensure")) {
            st = first_word_hit(raw, @/ensure(Redis|Postgres|Exim|Mailpit)\s*\(/, 0)
            if (st) {
                m = trim(FWH_M)
                if (raw !~ /(^|[^A-Za-z0-9_])(stop|teardown)[A-Za-z0-9_]*\s*\(/) emit_at("E06", f, st, m " without stopStarted()/stop")
            }
        }
        if (!index(raw, "test_") && !index(raw, "bb_")) continue
        n = scan(raw, @/(test|bb)_[A-Za-z0-9_-]+\.js["'`]/, P, M)
        last = 0
        for (k = 1; k <= n; k++) {
            at = P[k] - 1
            if (at < 1 || at < last || !index("\"'`/", substr(raw, at, 1))) continue
            last = P[k] + length(M[k])
            ref = substr(M[k], 1, length(M[k]) - 1)
            if (!(ref in names)) continue
            t = names[ref]
            if (t == f || (t in hit) || index(jraw(t), fbase)) continue
            m = line_of_text(raw, at)
            if (m !~ /(^|[^A-Za-z0-9_])(import|from)($|[^A-Za-z0-9_])|Worker|Exec|Spawn|spawn|exec|run[A-Za-z0-9_]*\(|DYNAJS|dynajs|argv|\[\s*["'][^"']*["']\s*,/) continue
            if (tolower(m) ~ /test262|tests\.txt|suites|known-unrun|skip|allow/) continue
            hit[t] = 1
            emit_note("E08", t, 1, ref " referenced by " f ":" LOT_N, "")
        }
    }
}
function line_of_text(s, off,   A, n, e, rest, k) {
    n = split(substr(s, 1, off - 1), A, "\n")
    LOT_N = n ? n : 1
    rest = substr(s, off, 4096)
    e = index(rest, "\n")
    if (e) rest = substr(rest, 1, e - 1)
    return (n ? A[n] : "") rest
}

function j_E07(   ku, L, n, i, c, p) {
    ku = "tests/known-unrun.txt"
    if (!jhas(ku)) return
    n = split(jraw(ku), L, "\n")
    for (i = 1; i <= n; i++) {
        split("", c)
        split(L[i], c, "\t")
        p = trim(c[1])
        if (p == "" || substr(p, 1, 1) == "#" || p !~ /\.js$/) continue
        if (!jhas(p) && !jexists(p)) emit_note("E07", ku, i, p " (known-unrun) does not exist", "")
    }
}
function jexists(p) { return MEMMODE ? 0 : exists(JROOT "/" p) }

function j_F22(   i, f, raw, at, A, n, k, off, P, M, pos, line, q, j, last) {
    for (i = 1; i <= NJ; i++) {
        f = JF[i]
        if (f !~ /^(tests|tools|examples|bench)\/.*\.(js|mjs|sh)$/ || f ~ /^tests\/agent\/|^tests\/sys\/test_module_gating\.js$|^tools\/(sweep\.awk|sweep\/[a-z-]+\.(awk|dat))$/) continue
        raw = jraw(f)
        if (!index(raw, "std") && !index(raw, "os")) continue
        at = 0
        n = split(raw, A, "\n")
        off = 1
        for (k = 1; k <= n && !at; k++) {
            line = A[k]
            if (index(line, "import") && match(line, /^[ \t]*import($|[^A-Za-z0-9_;])/)) {
                q = f22_from(line)
                if (q) at = off + q - 1
            }
            off += length(line) + 1
        }
        if (!at) {
            pos = first_word_hit(raw, @/import\s*\(\s*["'](std|os)["']\s*\)/, 0)
            if (pos) at = pos + length(FWH_M) - 1
        }
        if (!at) {
            for (k = (n < 3 ? n : 3); k >= 1 && !at; k--) {
                if (A[k] !~ /^\/\/ *flags:/) continue
                off = 1
                for (j = 1; j < k; j++) off += length(A[j]) + 1
                q = 0
                j = 0
                while (match(substr(A[k], j + 1), /--std/)) {
                    j += RSTART
                    if (!iw(substr(A[k], j + 5, 1))) q = j + 4
                }
                if (q) at = off + q - 1
            }
        }
        if (!at && match(raw, /["']--std["']/)) at = RSTART + RLENGTH - 1
        if (!at && index(raw, "--std")) {
            n = scan(raw, @/(dynajs["']?|DYNAJS["']?|\$\{[A-Za-z0-9_]+\}|EXE|BIN)\s+--std/, P, M)
            for (k = 1; k <= n && !at; k++) {
                j = P[k] + length(M[k])
                if (j > length(raw) || substr(raw, j, 1) ~ /^[[:space:]"'`)\\]$/) at = j - 1
            }
        }
        if (at) emit_at("F22", f, at, "")
    }
}
function f22_from(line,   rest, base, p, c) {
    rest = line
    sub(/^[ \t]*import/, "", rest)
    base = length(line) - length(rest)
    p = 0
    while (match(substr(rest, p + 1), /from\s*["'](std|os)["']/)) {
        c = p + RSTART
        if (index(substr(rest, 1, c - 1), ";")) return 0
        if (!iw(pc(line, base + c))) return base + c + RLENGTH - 1
        p = c
    }
    return 0
}

function j_F07b(   i, p) {
    for (i = 1; i <= NPATH; i++) {
        p = PATHS[i]
        if (p ~ /\.py[co]?$/ || p ~ /(^|\/)__pycache__(\/|$)/) emit_note("F07b", p, 1, p, "")
    }
}
function run_from_log(p, raw,   A, n, i, off, l, m, v, vars, VO, nv, k, direct, via) {
    n = split(raw, A, "\n")
    off = 1
    for (i = 1; i <= n; i++) {
        l = A[i]
        if (match(l, /^\s*(local\s+|export\s+)?[A-Za-z_][A-Za-z0-9_]*=\$\(/)) {
            m = substr(l, 1, RLENGTH - 3)
            if (substr(l, RLENGTH + 1) ~ /\.log($|[^A-Za-z0-9_])|ledger\.tsv|summary\.txt/) {
                match(m, /[A-Za-z0-9_]+$/)
                v = substr(m, RSTART)
                if (!(v in vars)) { vars[v] = 1; VO[++nv] = v }
            }
        }
        if (match(l, /(mapfile|readarray)\s+(-[A-Za-z0-9_]+\s+)*[A-Za-z_][A-Za-z0-9_]*\s*<\s*<\(/)) {
            m = substr(l, RSTART, RLENGTH)
            if (substr(l, RSTART + RLENGTH) ~ /\.log($|[^A-Za-z0-9_])|ledger\.tsv|summary\.txt/) {
                sub(/\s*<\s*<\($/, "", m)
                match(m, /[A-Za-z0-9_]+$/)
                v = substr(m, RSTART)
                if (!(v in vars)) { vars[v] = 1; VO[++nv] = v }
            }
        }
        if (l ~ /(^|[^A-Za-z0-9_])(run2\.sh|merge[A-Za-z0-9_]*\.sh)($|[^A-Za-z0-9_])/ && l !~ /^\s*#/) {
            direct = match(l, /\$\([^)]*/) ? substr(l, RSTART, RLENGTH) : ""
            via = ""
            for (k = 1; k <= nv && via == ""; k++) if (l ~ ("\\$\\{?" VO[k] "($|[^A-Za-z0-9_])")) via = VO[k]
            if ((direct != "" && direct ~ /\.log($|[^A-Za-z0-9_])|ledger\.tsv|summary\.txt/) || via != "") {
                m = via != "" ? "run list $" via " comes from a log" : "run list from a log: " u16head(trim(l), 120)
                emit_note("H01", p, i, m, "")
            }
        }
        off += length(l) + 1
    }
}
function j_H01(   i, p, raw) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p !~ /\.(sh|bash)$/) continue
        raw = jraw(p)
        if (index(raw, "run2.sh") || index(raw, "merge")) run_from_log(p, raw)
    }
    for (i = 1; i <= NAUX; i++) if (AUXP[i] ~ /\.(sh|bash)$/) run_from_log(AUXP[i], AUXT[i])
}
function j_H02(   map, merges, head, A, n, i, built, day, rows, newer, at, count, have) {
    if (MEMMODE) {
        map = jhas(".obj/cov/map.tsv") ? MEM[".obj/cov/map.tsv"] : ""
        merges = jhas(".agent-work/merges.tsv") ? MEM[".agent-work/merges.tsv"] : ""
    } else {
        map = COVHEAD
        merges = COVMERGES
    }
    if (map == "") return
    split(map, A, "\n")
    head = A[1]
    if (!match(head, /\tbuilt=[0-9]+/)) { emit_note("H02", ".obj/cov/map.tsv", 1, "map.tsv has no built= header: rebuild with tools/coverage-map.js all", ""); return }
    built = substr(head, RSTART + 7, RLENGTH - 7) + 0
    day = strftime("%Y-%m-%d", built)
    n = split(merges, A, "\n")
    for (i = 1; i <= n; i++) if (A[i] ~ /^[0-9]{4}-[0-9][0-9]-[0-9][0-9]\t/) { rows++; if (substr(A[i], 1, 10) > day) newer++ }
    count = newer + 0
    if (match(head, /\tmerges=[0-9]+/)) count = rows - (substr(head, RSTART + 8, RLENGTH - 8) + 0)
    if (count > 20) emit_note("H02", ".obj/cov/map.tsv", 1, "built " day ", " count " merges since (limit 20): rebuild with tools/coverage-map.js all", "")
}
function j_F09(   i, f, raw, p) {
    for (i = 1; i <= NJ; i++) {
        f = JF[i]
        if (f !~ /\.(sh|bash)$/ && f !~ /^tools\/.*\.js$/) continue
        raw = jraw(f)
        if (!index(raw, "brew")) continue
        if (match(raw, /brew\s+services\s+(start|run|restart)/)) {
            p = RSTART
            while (iw(ch(raw, p + RLENGTH))) {
                if (!match(substr(raw, p + 1), /brew\s+services\s+(start|run|restart)/)) { p = 0; break }
                p += RSTART
            }
            if (!p) continue
            match(substr(raw, p), /^brew\s+services\s+(start|run|restart)/)
            if (raw !~ /brew\s+services\s+stop($|[^A-Za-z0-9_])/) emit_at("F09", f, p, substr(raw, p, RLENGTH))
        }
    }
}
function j_F26(   i, p, n) {
    n = HAVE_GIT ? NGIT : NPATH
    for (i = 1; i <= n; i++) {
        p = HAVE_GIT ? GITF[i] : PATHS[i]
        if (tolower(p) !~ /\.md$/ || p == "README.md" || p ~ /^\.agent-work\// || (AGENT_TREE && p ~ /^tmp\//)) continue
        emit_note("F26", p, 1, p " is markdown that git add -A would commit", "")
    }
}

function must_base(n) { return n ~ /^(JS_ToInt32|JS_ToInt64|JS_ToUint32|JS_ToFloat64|JS_ToIndex|JS_ToBigInt64|JS_ToInt32Clamp|JS_ToInt64Clamp|JS_ToInt32Sat|JS_ToInt64Sat|wst_drop_exc|dyn_exc_drop)$/ }
function must_names(GL_, LOC,   i, p, code, hdr, dshdr, P, M, n, k, m, name, pre, W_, nw, j, type, isvoid, must, ds, isstatic, key, SEG, nseg, g) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (!is_csrc(p)) continue
        hdr = p ~ /\.h$/
        dshdr = p ~ /^src\/core\/ds\/[^\/]+\.h$/
        if (!dshdr && jraw(p) !~ /DYN_MUST_USE|JS_ToInt32|JS_ToInt64|JS_ToUint32|JS_ToFloat64|JS_ToIndex|JS_ToBigInt64|wst_drop_exc|dyn_exc_drop/) continue
        code = jcode(p)
        nseg = split(code, SEG, /[;{}]/)
        for (g = 1; g <= nseg; g++) {
        if (!dshdr && SEG[g] !~ /DYN_MUST_USE|JS_ToInt32|JS_ToInt64|JS_ToUint32|JS_ToFloat64|JS_ToIndex|JS_ToBigInt64|wst_drop_exc|dyn_exc_drop/) continue
        if (dshdr && !index(SEG[g], "(")) continue
        n = scan(g > 1 ? ")" SEG[g] : SEG[g], @/(^|\n)[ \t]*([A-Za-z_][A-Za-z0-9_]*[ \t\n]+|[A-Za-z_][A-Za-z0-9_]*[ \t\n]*\*+[ \t\n]*)+[A-Za-z_][A-Za-z0-9_]*[ \t]*\(/, P, M)
        for (k = 1; k <= n; k++) {
            m = M[k]
            sub(/^\n?[ \t]*/, "", m)
            sub(/[ \t]*\($/, "", m)
            match(m, /[A-Za-z_][A-Za-z0-9_]*$/)
            name = substr(m, RSTART)
            pre = substr(m, 1, RSTART - 1)
            if (!index(pre, "DYN_MUST_USE") && !must_base(name) && !(dshdr && name ~ /^dyn_ds_[A-Za-z0-9_]+$/)) continue
            if (pre ~ /(^|[^A-Za-z0-9_])(return|else|case|goto|if|while|for|do|switch|sizeof|typedef|define|undef|include)($|[^A-Za-z0-9_])/ || name ~ /^[A-Z_][A-Z0-9_]*$/) continue
            must = pre ~ /(^|[^A-Za-z0-9_])DYN_MUST_USE($|[^A-Za-z0-9_])/
            ds = dshdr && name ~ /^dyn_ds_[A-Za-z0-9_]+$/
            if (!must && !must_base(name) && !ds) continue
            type = ""
            isstatic = 0
            gsub(/\*/, " * ", pre)
            nw = split(trim(pre), W_, /[[:space:]]+/)
            for (j = 1; j <= nw; j++) {
                if (W_[j] == "static") isstatic = 1
                if (W_[j] ~ /^(static|inline|extern|const|volatile|register|__inline__|__attribute__|DYN_MUST_USE|DYN_[A-Za-z0-9_]*INLINE[A-Za-z0-9_]*)$/) continue
                type = type (type == "" ? "" : " ") W_[j]
            }
            isvoid = type == "void"
            if (ds && !must && type != "int") continue
            if (isstatic && !hdr) {
                key = p SUBSEP name
                LOC[key] = (LOC[key] == "void" || isvoid) ? "void" : "val"
            } else GL_[name] = (GL_[name] == "void" || isvoid) ? "void" : "val"
        }
        }
    }
}
function num_guarded(c, from, to, val,   ve, neg, pos, s, P, M, n, i, o, e, cond, t, t0, k, rest, A, tmp, posok, off, q) {
    ve = ere_esc(val)
    gsub(/\\\[/, "\\s*\\[\\s*", ve)
    gsub(/\\\]/, "\\s*\\]", ve)
    neg = "!\\s*JS_IsNumber\\s*\\(\\s*" ve "\\s*\\)"
    pos = "JS_IsNumber\\s*\\(\\s*" ve "\\s*\\)"
    if (!index(substr(c, from, to - from), "JS_IsNumber")) return 0
    s = substr(c, 1, to - 1)
    t = substr(s, from)
    n = scan(t, @/if\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        if (!wb(t, P[i])) continue
        o = from + P[i] - 1 + length(M[i]) - 1
        e = close_paren(s, o)
        if (!e) continue
        cond = substr(s, o + 1, e - o - 1)
        posok = 0
        off = 0
        while (!posok && match(substr(cond, off + 1), pos)) {
            q = off + RSTART
            tmp = substr(cond, 1, q - 1)
            if (wb(cond, q) && tmp !~ /!\s*$/) posok = 1
            off = q
        }
        if (posok && !index(cond, "||")) {
            tmp = substr(c, e + 1)
            sub(/^\s+/, "", tmp)
            t0 = length(c) - length(tmp) + 1
            if (substr(tmp, 1, 1) == "{") { if (brace_end(c, t0) > to) return 1 }
            else if (t0 == to) return 1
        }
        if (cond !~ neg) continue
        tmp = cond
        gsub("&&\\s*!\\s*JS_Is(Bool|Null|Undefined)\\s*\\(\\s*" ve "\\s*\\)", "", tmp)
        if (index(tmp, "&&")) continue
        rest = substr(s, e + 1)
        sub(/^\s+/, "", rest)
        if (substr(rest, 1, 1) == "{") {
            k = brace_end(rest, 1)
            if (k && substr(rest, 2, k - 2) ~ /(^|[^A-Za-z0-9_])(return|goto)($|[^A-Za-z0-9_])/) return 1
        } else if (rest ~ /^(return|goto)($|[^A-Za-z0-9_])/) return 1
    }
    return 0
}
function must_check_call(p, c, idx, name, cast,   k, j, open, close_, after, semi, args, A, na, val, f, dm) {
    if (!stmt_start_j(p, c, idx) || jtext(p, jline(p, idx)) ~ /^\s*#/) return 0
    k = idx - 1
    while (k >= 1 && substr(c, k, 1) ~ /^\s$/) k--
    if (substr(c, k, 1) == ":") {
        for (j = k - 1; j >= 1; j--) if (index(";{}", substr(c, j, 1))) break
        if (index(substr(c, j + 1, k - j - 1), "?")) return 0
    }
    open = index_from(c, "(", idx + cast + length(name))
    close_ = close_paren(c, open)
    if (!close_ || substr(c, close_ + 1, 39) !~ /^\s*;/) return 0
    semi = index_from(c, ";", close_)
    after = substr(c, semi + 1, 119)
    if (index(name, "drop") && after ~ /^\s*(return\s+(-\s*[0-9]+|JS_EXCEPTION|NULL)\s*;|goto\s+[A-Za-z0-9_]+\s*;)/) return 0
    if (name ~ /^JS_To/) {
        args = substr(c, open + 1, close_ - open - 1)
        na = split(args, A, ",")
        val = na ? A[na] : ""
        gsub(/\s+/, "", val)
        f = fn_at_j(p, idx)
        if (val != "" && f && name ~ /^JS_To(Int32|Int64|Uint32|Float64)(Clamp|Sat)?$/ && num_guarded(c, E_OPEN[f], idx, val)) return 0
        if (match(val, /^(func_)?data\[/) && f) {
            dm = substr(val, 1, RLENGTH - 1)
            if (E_PARAMS[f] ~ ("(^|[^A-Za-z0-9_])JSValue(Const)?\\s*\\*\\s*" dm "\\s*(,|$)")) return 0
        }
    }
    return 1
}
function stmt_start_j(p, c, idx,   i, ch_, j, s, line) {
    i = idx - 1
    while (i >= 1 && substr(c, i, 1) ~ /^\s$/) i--
    if (i < 1) return 1
    ch_ = substr(c, i, 1)
    if (index(";{}:", ch_)) return 1
    j = i - 4 > 1 ? i - 4 : 1
    s = substr(c, j, i - j + 1)
    if (s ~ /(^|[^A-Za-z0-9_])else$/) return 1
    if (ch_ != ")") return 0
    line = jtext(p, jline(p, i))
    line = substr(c, JL_OFF[jline(p, i)], length(line))
    return line ~ /^\s*(\}\s*)?(else\s+)?(if|while|for)($|[^A-Za-z0-9_])/
}
function j_A24(   G_, LOC, i, p, code, A, n, k, name, key, off, pre, cast, idx, s0, SUF, SK, nm, a, e, w, open, base) {
    must_names(G_, LOC)
    SK = 4
    for (key in G_) if (G_[key] == "val") { nm[key] = 1 }
    for (key in LOC) if (LOC[key] == "val") nm[substr(key, index(key, SUBSEP) + 1)] = 1
    if (!length(nm)) return
    for (key in nm) if (length(key) < SK) SK = length(key)
    for (key in nm) SUF[substr(key, length(key) - SK + 1)] = 1
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (!is_csrc(p)) continue
        code = jcode(p)
        n = split(code, A, "(")
        base = 1
        for (k = 1; k < n; k++) {
            a = A[k]
            open = base + length(a)
            base = open + 1
            e = length(a)
            while (e > 0 && index(" \t\n\r\f\v", substr(a, e, 1))) e--
            if (!(substr(a, e - SK + 1, SK) in SUF)) continue
            w = e > 120 ? substr(a, e - 119, 120) : substr(a, 1, e)
            if (!match(w, /[A-Za-z0-9_]+$/)) continue
            if (RSTART == 1 && e > 120) { w = substr(a, 1, e); match(w, /[A-Za-z0-9_]+$/) }
            name = substr(w, RSTART)
            sub(/^[0-9]+/, "", name)
            if (!(name in nm)) continue
            if (!((name in G_) && G_[name] == "val") && !(((p SUBSEP name) in LOC) && LOC[p SUBSEP name] == "val")) continue
            off = open - length(a) + e - length(name)
            if (in_(pc(code, off), WORD ".>")) continue
            s0 = off > 80 ? off - 80 : 1
            pre = substr(code, s0, off - s0)
            cast = 0
            if (match(pre, /\(\s*void\s*\)\s*$/)) cast = length(pre) - RSTART + 1
            idx = off - cast
            if (must_check_call(p, code, idx, name, cast)) emit_note("A24", p, jline(p, off), name "() result " (cast ? "(void)-cast" : "dropped") ": " trim(jtext(p, jline(p, idx))), "")
        }
    }
}
function r18_col(k, p, s,   low) {
    if (k == 1) return (index(s, "Proxy") && s ~ /new Proxy($|[^A-Za-z0-9_])/) || (index(s, "valueOf") && s ~ /(^|[^A-Za-z0-9_])valueOf\s*[(:]/) || (index(s, "toString") && s ~ /(^|[^A-Za-z0-9_])toString\s*[(:]/) || index(s, "[Symbol.toPrimitive]") || (index(s, "throw") && s ~ /(^|[^A-Za-z0-9_])get\s+[A-Za-z0-9_]+\s*\(\)\s*\{[^}]*throw/)
    if (k == 2) return (index(s, "\\") || index(s, "fromCharCode")) && s ~ /\\0($|[^0-9])|\\x00|\\u0000|\\u\{0\}|fromCharCode\(\s*0\s*\)/
    if (k == 4 && p !~ /\.c$/) return 0
    if (k == 5) return index(s, "FinalizationRegistry") || index(s, "JS_RunGC") || ((index(s, "gc") || index(s, "WeakRef")) && s ~ /(^|[^A-Za-z0-9_])(gc\s*\(\s*\)|WeakRef($|[^A-Za-z0-9_]))/)
    low = tolower(s)
    if (k == 3) return low ~ /max_safe_integer|0x7fffffff|0xffffffff|2147483647|4294967295|number\.max_value|size_max|int_max/ || (index(low, "**") && low ~ /2\s*\*\*\s*(31|32|53)/)
    if (k == 4) return index(low, "fail") && low ~ /fail_at($|[^a-z0-9_])|_fail_at|malloc_fail|alloc_fail|fail_after|fault_inject|failing_malloc/
    return index(low, "interrupt") > 0
}

function mat_walk(p, name, depth,   e, b, P, M, n, i, r, c) {
    if (tolower(name) ~ /snapshot|toarray|to_array/) return name
    e = fn_def(p, name)
    if (!e) return ""
    b = fn_text(e, 1)
    if (b ~ /(^|[^A-Za-z0-9_])([A-Za-z0-9_]*_(iter|arr|array)[A-Za-z0-9_]*_take|JS_NewArray[A-Za-z0-9_]*|js_create_array|JS_NewArrayFrom[A-Za-z0-9_]*)\s*\(/ && b ~ /(^|[^A-Za-z0-9_])(for|while)\s*\(/ && b !~ /^\s*\{\s*(\(void\)\s*[A-Za-z0-9_]+;\s*)*return\s+[A-Za-z_][A-Za-z0-9_]*\s*\([^;]*\)\s*;\s*\}\s*$/) return name
    if (depth > 0) {
        n = scan(b, @/return\s+[A-Za-z_][A-Za-z0-9_]*\s*\(/, P, M)
        for (i = 1; i <= n; i++) {
            if (!wb(b, P[i])) continue
            c = M[i]
            sub(/^return\s+/, "", c)
            sub(/\s*\($/, "", c)
            r = mat_walk(p, c, depth - 1)
            if (r != "") return name " -> " r
        }
    }
    return ""
}
function j_C09(   i, p, raw, P, M, n, k, m, key, fnm, r) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p !~ /^src\/modules\/.*\.c$/) continue
        raw = jraw(p)
        if (!index(raw, "JS_CFUNC_")) continue
        jfns(p)
        n = scan(raw, @/JS_CFUNC_(MAGIC_)?DEF\s*\(\s*"(keys|values|entries|\[Symbol\.iterator\])"\s*,\s*[0-9]+\s*,\s*[A-Za-z_][A-Za-z0-9_]*/, P, M)
        for (k = 1; k <= n; k++) {
            if (!wb(raw, P[k])) continue
            m = M[k]
            match(m, /[A-Za-z0-9_]+$/)
            fnm = substr(m, RSTART)
            sub(/^[^"]*"/, "", m)
            sub(/".*$/, "", m)
            r = mat_walk(p, fnm, 1)
            if (r != "") emit_at("C09", p, P[k], m " bound to " r " (copies the collection)")
        }
    }
}

function top_split(s, sep, OUT,   d, start, i, c, L, n) {
    split("", OUT)
    L = length(s)
    start = 1
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        if (c == "(" || c == "[" || c == "{" || (c == "<" && substr(s, i - 1, 1) != "=")) d++
        else if (c == ")" || c == "]" || c == "}" || (c == ">" && substr(s, i - 1, 1) != "=")) d--
        else if (c == sep && d == 0) { OUT[++n] = substr(s, start, i - start); start = i + 1 }
    }
    OUT[++n] = substr(s, start)
    return n
}
function dts_shape(type, ALIAS, depth,   T, n, i, t, name, res, rest, sub_, k, S, ns) {
    n = top_split(type, "|", T)
    res = ""
    for (i = 1; i <= n; i++) {
        t = trim(T[i])
        sub(/^readonly\s+/, "", t)
        if (!match(t, /^[A-Za-z_$][A-Za-z0-9_$]*/)) continue
        name = substr(t, 1, RLENGTH)
        rest = substr(t, RLENGTH + 1)
        if (rest !~ /^\s*(<|$)/) continue
        if (name == "Iterable" || name == "ArrayLike") res = shape_add(res, name)
        else if ((name in ALIAS) && depth < 3) {
            sub_ = dts_shape(ALIAS[name], ALIAS, depth + 1)
            ns = split(sub_, S, " ")
            for (k = 1; k <= ns; k++) res = shape_add(res, S[k])
        }
    }
    return res
}
function shape_add(set, x) { return index(" " set " ", " " x " ") ? set : (set == "" ? x : set " " x) }
function shape_has(set, x) { return index(" " set " ", " " x " ") > 0 }
function alias_into(t, ALIAS,   P, M, n, i, m, name) {
    n = scan(t, @/type\s+[A-Za-z_$][A-Za-z0-9_$]*\s*(<[^=]*>)?\s*=\s*[^;]+;/, P, M)
    for (i = 1; i <= n; i++) {
        if (!wb(t, P[i])) continue
        m = M[i]
        sub(/^type\s+/, "", m)
        match(m, /^[A-Za-z_$][A-Za-z0-9_$]*/)
        name = substr(m, 1, RLENGTH)
        m = substr(m, RLENGTH + 1)
        sub(/^\s*(<[^=]*>)?\s*=\s*/, "", m)
        sub(/;$/, "", m)
        ALIAS[name] = m
    }
}
function close_any(s, i,   d, k, c, L) {
    L = length(s)
    for (k = i; k <= L; k++) {
        c = substr(s, k, 1)
        if (c == "(" || c == "[" || c == "{") d++
        else if ((c == ")" || c == "]" || c == "}") && --d == 0) return k
    }
    return 0
}
function dts_scan(t, ALIAS,   P, M, n, i, m, off, name, open, close_, C_NAME, C_OPEN, C_CLOSE, nc, k, cls, best, PS, np, c, p, sh) {
    split("", D_NAME); split("", D_CLS); split("", D_NP); split("", D_SH); split("", DBY)
    ND = 0
    n = scan(t, @/(class|interface)\s+[A-Za-z_$][A-Za-z0-9_$]*[^{;]*\{/, P, M)
    for (i = 1; i <= n; i++) {
        if (!wb(t, P[i])) continue
        m = M[i]
        sub(/^(class|interface)\s+/, "", m)
        match(m, /^[A-Za-z_$][A-Za-z0-9_$]*/)
        nc++
        C_NAME[nc] = substr(m, 1, RLENGTH)
        C_OPEN[nc] = P[i] + length(M[i]) - 1
        C_CLOSE[nc] = brace_end(t, C_OPEN[nc])
    }
    n = scan(t, @/(^|\n)[ \t]*(export\s+)?(declare\s+)?(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*\??\s*(<([^<>]|<([^<>]|<[^<>]*>)*>)*>)?\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        off = P[i]
        m = M[i]
        if (substr(m, 1, 1) == "\n") { off++; m = substr(m, 2) }
        name = decl_name(m)
        open = off + length(m) - 1
        close_ = close_any(t, open)
        if (!close_) continue
        best = 0
        for (k = 1; k <= nc; k++) if (C_OPEN[k] < off && off < C_CLOSE[k] && (!best || C_OPEN[k] > C_OPEN[best])) best = k
        ND++
        D_NAME[ND] = name
        DBY[name] = DBY[name] " " ND
        D_CLS[ND] = best ? C_NAME[best] : ""
        np = top_split(substr(t, open + 1, close_ - open - 1), ",", PS)
        D_NP[ND] = np
        for (k = 1; k <= np; k++) {
            p = PS[k]
            c = index(p, ":")
            sh = c ? dts_shape(substr(p, c + 1), ALIAS, 0) : ""
            D_SH[ND, k - 1] = sh
            D_REST[ND, k - 1] = p ~ /^\s*\.\.\./
        }
    }
}
function c_param_name(params, ai,   A, n, p) {
    n = top_split(params, ",", A)
    if (ai > n) return ""
    p = trim(A[ai])
    sub(/\s*(\[[^]]*\])?\s*$/, "", p)
    return match(p, /[A-Za-z_][A-Za-z0-9_]*$/) ? substr(p, RSTART) : ""
}
function tok_hit(s, tok,   v, P, M, n, i) {
    if (substr(tok, 1, 1) == "A") {
        n = scan(s, "argv\\s*\\[\\s*" substr(tok, 2) "\\s*\\]", P, M)
        for (i = 1; i <= n; i++) if (wb(s, P[i])) return 1
        return 0
    }
    v = substr(tok, 2)
    return uses_var(s, v, WORD ".>", 0)
}
function shape_len(raw, A_, B_, na,   P, M, n, i, j, inside, m) {
    n = scan(raw, @/"length"|JS_ATOM_length|js_get_length[A-Za-z0-9_]*\s*\(|JS_GetLength\s*\(/, P, M)
    for (i = 1; i <= n; i++) {
        m = M[i]
        if (m ~ /^(JS_ATOM|js_get|JS_Get)/ && !wb(raw, P[i])) continue
        if (m == "JS_ATOM_length" && iw(ch(raw, P[i] + length(m)))) continue
        inside = 0
        for (j = 1; j <= na; j++) if (A_[j] < P[i] && P[i] < B_[j]) inside = 1
        if (!inside) return 1
    }
    return 0
}
function shape_flow(e, tok, depth,   key, raw, code, f, P, M, n, i, m, cp, op, j, neg, cond, t1, a, b, na, AA, AB, toks, nt, am, rhs, name, args, A, nargs, ai, k, d, defs, nd, D, pick, pn, sub_, inA, SF, x, pre, gate_throw, q1, q2, semi, msg, he, pfx) {
    key = e SUBSEP tok
    if (key in SF_DONE) return key
    SF_DONE[key] = 1
    SF_ITER[key] = 0
    SF_ARR[key] = 0
    SF_GATE[key] = ""
    f = E_FILE[e]
    code = fn_text(e, 1)
    raw = substr(jraw(f), E_OPEN[e], E_CLOSE[e] - E_OPEN[e] + 1)
    if (raw ~ /Symbol_iterator|Symbol\.iterator|(^|[^A-Za-z0-9_])JS_GetIterator[A-Za-z0-9_]*\s*\(|"next"/) SF_ITER[key] = 1
    na = 0
    if (index(code, "JS_IsArray")) {
        n = scan(code, @/if\s*\(\s*(!\s*)?JS_IsArray\s*\(/, P, M)
        for (i = 1; i <= n; i++) {
            if (!wb(code, P[i])) continue
            cp = close_paren(code, index_from(code, "(", P[i]))
            if (!cp) continue
            j = cp + 1
            while (substr(code, j, 1) ~ /^\s$/) j++
            op = index_from(code, "(", P[i] + 2)
            cond = substr(code, op + 1, cp - op - 1)
            sub(/^\s*!?\s*JS_IsArray/, "", cond)
            neg = M[i] ~ /\(\s*!/ || cond ~ /^\s*\([^()]*\)\s*(<=\s*0|==\s*0|<\s*1)\s*$/
            a = cp
            if (substr(code, j, 1) == "{") b = brace_end(code, j)
            else b = index_from(code, ";", cp)
            if (neg && b > 0 && substr(code, j, b + 1 - j) ~ /(^|[^A-Za-z0-9_])(return|goto)($|[^A-Za-z0-9_])/) { a = b; b = length(code) + 1 }
            AA[++na] = a
            AB[na] = b
        }
    }
    if (shape_len(raw, AA, AB, na)) SF_ARR[key] = 1
    if (code ~ /(^|[^A-Za-z0-9_])(JS_IsArray|JS_GetFastArray[A-Za-z0-9_]*|JS_GetTypedArray[A-Za-z0-9_]*|JS_GetArrayBuffer)\s*\(|_typed_kind[A-Za-z0-9_]*\s*\(/ && index(raw, "JS_ThrowTypeError")) {
        n = scan(raw, @/JS_ThrowTypeError\s*\(/, P, M)
        pre = 0
        for (i = 1; i <= n && SF_GATE[key] == ""; i++) {
            if (P[i] < pre || !wb(raw, P[i])) continue
            he = P[i] + length(M[i])
            semi = index_from(raw, ";", he)
            if (!semi) semi = length(raw) + 1
            for (q1 = index_from(raw, "\"", he); q1 && q1 < semi; q1 = index_from(raw, "\"", q1 + 1)) {
                q2 = index_from(raw, "\"", q1 + 1)
                if (!q2) break
                msg = substr(raw, q1 + 1, q2 - q1 - 1)
                if (msg !~ /(^|[^A-Za-z0-9_])(array|Array|iterable)($|[^A-Za-z0-9_])/) continue
                pre = q2 + 1
                if (!index(msg, "detached")) SF_GATE[key] = E_NAME[e]
                break
            }
        }
    }
    toks[++nt] = tok
    if (substr(tok, 1, 1) == "A") rhs = "argv\\s*\\[\\s*" substr(tok, 2) "\\s*\\]"
    else rhs = substr(tok, 2)
    if (index(code, substr(tok, 1, 1) == "A" ? "argv" : substr(tok, 2))) {
        n = scan(code, "[A-Za-z_][A-Za-z0-9_]*\\s*=\\s*([^;=]*\\?\\s*)?(" rhs ")\\s*[;:]", P, M)
        for (i = 1; i <= n; i++) {
            if (in_(pc(code, P[i]), WORD ".>")) continue
            match(M[i], /^[A-Za-z0-9_]+/)
            toks[++nt] = "P" substr(M[i], 1, RLENGTH)
        }
    }
    if (depth > 0) {
        n = scan(code, @/[A-Za-z_][A-Za-z0-9_]*\s*\(/, P, M)
        for (i = 1; i <= n; i++) {
            if (in_(pc(code, P[i]), WORD ".>")) continue
            name = M[i]
            sub(/\s*\($/, "", name)
            if (name ~ /^(if|for|while|switch|return|sizeof)$/ || name == E_NAME[e] || index(name, "JS_") == 1) continue
            fn_index()
            if (!(name in FNIDX)) continue
            op = P[i] + length(M[i]) - 1
            cp = close_paren(code, op)
            if (!cp) continue
            nargs = top_split(substr(code, op + 1, cp - op - 1), ",", A)
            ai = 0
            for (k = 1; k <= nargs && !ai; k++) for (x = 1; x <= nt; x++) if (tok_hit(A[k], toks[x])) { ai = k; break }
            if (!ai) continue
            nd = split(FNIDX[name], D, " ")
            pick = 0
            defs = 0
            pfx = path3(f)
            for (k = 1; k <= nd; k++) if (E_FILE[D[k]] !~ /^src\/(parser|vm|object|runtime|serialize|builtins|mm)\/|^src\/libregexp/ && E_FILE[D[k]] == f) { pick = D[k]; break }
            if (!pick) for (k = 1; k <= nd; k++) if (E_FILE[D[k]] !~ /^src\/(parser|vm|object|runtime|serialize|builtins|mm)\/|^src\/libregexp/ && path3(E_FILE[D[k]]) == pfx) { pick = D[k]; break }
            if (!pick) for (k = 1; k <= nd; k++) if (E_FILE[D[k]] !~ /^src\/(parser|vm|object|runtime|serialize|builtins|mm)\/|^src\/libregexp/) { pick = D[k]; break }
            if (!pick) continue
            pn = c_param_name(E_PARAMS[pick], ai)
            if (pn == "") continue
            inA = 0
            for (k = 1; k <= na; k++) if (AA[k] < P[i] && P[i] < AB[k]) inA = 1
            sub_ = shape_flow(pick, "P" pn, depth - 1)
            if (!inA) {
                if (SF_ITER[sub_]) SF_ITER[key] = 1
                if (SF_ARR[sub_]) SF_ARR[key] = 1
                if (SF_GATE[key] == "") SF_GATE[key] = SF_GATE[sub_]
            }
        }
    }
    return key
}
function path3(p,   A, n) { n = split(p, A, "/"); return A[1] "/" A[2] (n > 2 ? "/" A[3] : "") }
function kebab(s,   i, L, c, out) {
    L = length(s)
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        out = out c
        if (c ~ /[a-z0-9]/ && substr(s, i + 1, 1) ~ /[A-Z]/) out = out "-"
    }
    s = out
    out = ""
    L = length(s)
    for (i = 1; i <= L; i++) {
        c = substr(s, i, 1)
        out = out c
        if (c ~ /[A-Z]/ && substr(s, i + 1, 2) ~ /^[A-Z][a-z]/) out = out "-"
    }
    return tolower(out)
}
function j_C10(   i, p, types, MODS, MORDER, nm, mod, m, rest, DTSF, CS, a, t, ALIAS, k, cs, ncs, C_, raw, P, M, n, j, x, BF, BI, BN, BFN, BCLS, BCTOR, nb, f, name, cls, fnm, MAC, nmac, body, P2, M2, n2, p1, p2, mname, sm, b, cand, nc, CAND, ALL, nall, NARROW, nn, stem, kb, e, KS, nks, kk, seenk, shapes, S, ns, s, ok, pool, np, POOL, miss, q, key, clsname, lines, L, nl, def, nby, BYN) {
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (p ~ /^src\/types\/.*\.d\.ts$/) alias_into(mask(jraw(p), 0), types)
        if (!match(p, /^src\/modules\/[^\/]+\/./)) continue
        m = substr(p, 13, RLENGTH - 14)
        rest = substr(p, RLENGTH)
        if (!(m in MODS)) { MODS[m] = 1; MORDER[++nm] = m }
        if (rest == m ".d.ts") DTSF[m] = p
        else if (rest ~ /\.c$/) CS[m] = CS[m] p "\n"
    }
    for (a = 1; a <= nm; a++) {
        mod = MORDER[a]
        if (!(mod in DTSF) || !(mod in CS)) continue
        t = mask(jraw(DTSF[mod]), 0)
        split("", ALIAS)
        for (k in types) ALIAS[k] = types[k]
        alias_into(t, ALIAS)
        dts_scan(t, ALIAS)
        any_shape = 0
        for (k in D_SH) if (D_SH[k] != "" && !D_REST[k]) { any_shape = 1; break }
        if (!any_shape) continue
        split("", BF); split("", BI); split("", BN); split("", BFN); split("", BCLS); split("", BCTOR)
        nb = 0
        ncs = split(CS[mod], C_, "\n")
        for (j = 1; j < ncs; j++) {
            f = C_[j]
            raw = jraw(f)
            if (raw !~ /JS_CFUNC_|ctor|constructor/) continue
            n = scan(raw, @/JS_CFUNC_(MAGIC_)?DEF\s*\(\s*"[^"]+"\s*,\s*[0-9]+\s*,\s*[A-Za-z_][A-Za-z0-9_]*/, P, M)
            for (i = 1; i <= n; i++) {
                if (!wb(raw, P[i])) continue
                name = M[i]
                match(name, /[A-Za-z0-9_]+$/)
                fnm = substr(name, RSTART)
                sub(/^[^"]*"/, "", name)
                sub(/".*$/, "", name)
                nb++
                BF[nb] = f; BI[nb] = P[i]; BN[nb] = name; BFN[nb] = fnm; BCTOR[nb] = 0
            }
            n = scan(raw, @/[A-Za-z_][A-Za-z0-9_]*\s*,\s*"[A-Za-z_$][A-Za-z0-9_$]*"\s*[,)]/, P, M)
            for (i = 1; i <= n; i++) {
                match(M[i], /^[A-Za-z0-9_]+/)
                fnm = substr(M[i], 1, RLENGTH)
                if (fnm !~ /.(ctor|constructor)/ || !wb(raw, P[i])) continue
                cls = M[i]
                sub(/^[^"]*"/, "", cls)
                sub(/".*$/, "", cls)
                nb++
                BF[nb] = f; BI[nb] = P[i]; BN[nb] = "constructor"; BCLS[nb] = cls; BFN[nb] = fnm; BCTOR[nb] = 1
            }
            if (!index(raw, "##")) continue
            nl = split(raw, L, "\n")
            for (i = 1; i <= nl; i++) {
                if (!match(L[i], /^[ \t]*#[ \t]*define[ \t]+[A-Za-z0-9_]+\([A-Za-z0-9_]+,\s*[A-Za-z0-9_]+\)/)) continue
                body = substr(L[i], RLENGTH + 1)
                mname = substr(L[i], 1, RLENGTH)
                while (substr(L[i], length(L[i])) == "\\" && i < nl) { i++; body = body "\n" L[i] }
                sub(/^[ \t]*#[ \t]*define[ \t]+/, "", mname)
                p1 = mname
                sub(/^[^(]*\(/, "", p1)
                p2 = p1
                sub(/,.*$/, "", p1)
                sub(/^[^,]*,\s*/, "", p2)
                sub(/\)$/, "", p2)
                sub(/\(.*$/, "", mname)
                if (!match(body, "(^|[^A-Za-z0-9_])" p1 "\\s*##\\s*[A-Za-z0-9_]*(ctor|constructor)[A-Za-z0-9_]*")) continue
                sm = substr(body, RSTART, RLENGTH)
                sub(/^.*##\s*/, "", sm)
                if (body !~ ("(^|[^A-Za-z0-9_])" p2 "($|[^A-Za-z0-9_])")) continue
                n2 = scan(raw, mname "\\s*\\(\\s*[A-Za-z0-9_]+\\s*,\\s*\"[A-Za-z_$][A-Za-z0-9_$]*\"\\s*\\)", P2, M2)
                for (x = 1; x <= n2; x++) {
                    if (!wb(raw, P2[x])) continue
                    fnm = M2[x]
                    sub(/^[A-Za-z0-9_]+\s*\(\s*/, "", fnm)
                    sub(/\s*,.*$/, "", fnm)
                    cls = M2[x]
                    sub(/^[^"]*"/, "", cls)
                    sub(/".*$/, "", cls)
                    nb++
                    BF[nb] = f; BI[nb] = P2[x]; BN[nb] = "constructor"; BCLS[nb] = cls; BFN[nb] = fnm sm; BCTOR[nb] = 1
                }
            }
        }
        for (b = 1; b <= nb; b++) {
            split("", CAND); split("", ALL); split("", NARROW)
            nc = nall = nn = 0
            nby = split((BN[b] in DBY) ? DBY[BN[b]] : "", BYN, " ")
            for (q = 1; q <= nby; q++) {
                i = BYN[q] + 0
                if (!BCTOR[b] || D_CLS[i] == BCLS[b]) ALL[++nall] = i
            }
            for (i = 1; i <= nall; i++) {
                x = ALL[i]
                if (D_NAME[x] ~ /^(if|for|while|switch|return|new|typeof|keyof|function)$/) continue
                for (k = 0; k < D_NP[x]; k++) if (D_SH[x, k] != "" && !D_REST[x, k]) { nc++; CAND[nc] = x SUBSEP k }
            }
            if (!nc) continue
            stem = BF[b]
            sub(/^.*\//, "", stem)
            sub(/\.c$/, "", stem)
            gsub(/_/, "-", stem)
            for (i = 1; i <= nall; i++) {
                x = ALL[i]
                if (D_CLS[x] == "") continue
                kb = kebab(D_CLS[x])
                if (stem == kb || (length(stem) > length(kb) && substr(stem, length(stem) - length(kb)) == "-" kb)) NARROW[++nn] = x
            }
            jfns(BF[b])
            e = fn_def(BF[b], BFN[b])
            if (!e) continue
            split("", seenk)
            for (i = 1; i <= nc; i++) {
                split(CAND[i], S, SUBSEP)
                kk = S[2] + 0
                if (kk in seenk) continue
                seenk[kk] = 1
                shapes = ""
                for (j = i; j <= nc; j++) {
                    split(CAND[j], S, SUBSEP)
                    if (S[2] + 0 != kk) continue
                    ns = split(D_SH[S[1], S[2]], SS, " ")
                    for (s = 1; s <= ns; s++) shapes = shape_add(shapes, SS[s])
                }
                ns = split(shapes, S, " ")
                ok = ""
                np = nn ? nn : nall
                for (s = 1; s <= ns; s++) {
                    x = 1
                    for (j = 1; j <= np; j++) {
                        q = nn ? NARROW[j] : ALL[j]
                        if (!(kk < D_NP[q] && shape_has(D_SH[q, kk], S[s]))) x = 0
                    }
                    if (x) ok = shape_add(ok, S[s])
                }
                if (ok == "") continue
                key = shape_flow(e, "A" kk, 5)
                ns = split(ok, S, " ")
                miss = ""
                for (s = 1; s <= ns; s++) if (S[s] == "Iterable" ? !SF_ITER[key] : !SF_ARR[key]) miss = miss (miss == "" ? "" : "|") S[s]
                if (miss != "" && SF_GATE[key] != "") {
                    split(CAND[1], S, SUBSEP)
                    clsname = nn == 1 ? D_CLS[NARROW[1]] : D_CLS[S[1]]
                    emit_at("C10", BF[b], BI[b], mod ": " (clsname != "" ? clsname "." : "") BN[b] " param " kk + 1 " typed " miss " -> " BFN[b] ", rejected by " SF_GATE[key])
                }
            }
        }
    }
}

function metrics(   i, p, t, a, o, P, M, n, k, name, d, j, c, L, ret, off, m) {
    METRIC_N = 0
    MF_HAVE = 0
    for (i = 1; i <= NJ; i++) {
        p = JF[i]
        if (!match(p, /^src\/modules\/[^\/]+\//)) continue
        name = substr(p, 13, RLENGTH - 13)
        if (p != "src/modules/" name "/" name ".d.ts") continue
        t = mask(jraw(p), 0)
        a = word_count(t, "any")
        o = word_count(t, "object")
        if (a + o) { MET_NAME[++METRIC_N] = name; MET_ANY[METRIC_N] = a; MET_OBJ[METRIC_N] = o }
        if (name != "file") continue
        MF_HAVE = 1
        MF_SYNC = MF_ASYNC = 0
        n = scan(t, @/(^|\n)[ \t]*(static\s+)?(async\s+)?(function\s+)?[A-Za-z_$][A-Za-z0-9_$]*\s*(<[^>]*>)?\s*\(/, P, M)
        L = length(t)
        for (k = 1; k <= n; k++) {
            off = P[k] + length(M[k]) - 1
            d = 0
            for (j = off; j <= L; j++) {
                c = substr(t, j, 1)
                if (c == "(") d++
                else if (c == ")" && --d == 0) break
            }
            ret = substr(t, j + 1, 199)
            if (!match(ret, /^\s*:\s*[^;{]*/)) continue
            m = substr(ret, 1, RLENGTH)
            sub(/^\s*:\s*/, "", m)
            if (trim(m) ~ /^(Promise($|[^A-Za-z0-9_])|AsyncIterable)/) MF_ASYNC++
            else MF_SYNC++
        }
    }
}
function word_count(t, w,   off, p, c) {
    off = 0
    while ((p = index(substr(t, off + 1), w))) {
        p += off
        off = p
        if (wb(t, p) && !iw(ch(t, p + length(w)))) c++
    }
    return c + 0
}

function run_joins(list,   i, n, A, id, fn, T0) {
    n = split(list, A, " ")
    for (i = 1; i <= n; i++) {
        id = A[i]
        if (!join_wanted(id)) continue
        fn = "j_" id
        T0 = now_ms()
        @fn()
        JTIME[id] = now_ms() - T0
    }
}
function join_wanted(id) {
    if (want_id(id)) return 1
    if (id == "C01") return want_id("C02") || want_id("C03")
    if (id == "E01") return want_id("E02")
    if (id == "E03") return want_id("E06") || want_id("E09") || want_id("E08")
    return 0
}
