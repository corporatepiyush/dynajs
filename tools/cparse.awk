@load "filefuncs"
@load "readfile"
@load "time"


function lex_init(    i, c) {
    RE = @/\/\*([^*]|\*+[^*\/])*\**\/?|\/\/.*|(u8|[uUL])?"([^"\\]|\\.)*"|(u8|[uUL])?'([^'\\]|\\.)*'|[^[:cntrl:] -#%-@[-^`{-~]([^[:cntrl:] -#%-\/:-@[-^`{-~]|\\[uU][0-9A-Fa-f]+)*|\.?[0-9]([eEpP][+-]|'?[A-Za-z0-9_]|\.)*|%:%:|\.\.\.|<<=|>>=|->|\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||[*\/%+&^|-]=|##|::|<:|:>|<%|%>|%:|[^ \t\r\f\v]/
    NH = 500000000
    for (i = 0; i < 256; i++) {
        c = sprintf("%c", i)
        CLS[c] = (c ~ /[A-Za-z_$]/ || i >= 128) ? 1 : (c ~ /[0-9]/) ? 2 : (c == "/" || c == "." || c == "\"" || c == "'") ? 0 : 5
    }
    PFX["u"] = PFX["U"] = PFX["L"] = 1
    FASTRE = @/[A-Za-z_][A-Za-z0-9_]*|[0-9][A-Za-z0-9_]*|->|\+\+|--|<<=?|>>=?|[<>=!*+&^|-]=|&&|\|\||[^ \t\r\f\v]/
    SLOWRE = @/["'\\$.%]|[^[:cntrl:] -~]|\/[\/*=]|<[:%]|:[:>]|##|[eEpP][+-]/
    for (c in CLS) FCLS[c] = CLS[c] ? CLS[c] : 5
}

function lex_file(path, fid, perm, lo, hi,    s, raw, nraw, i, line, T, SEP, n, k, t, c, id, nl, open, incom, p, ln, sp, kind) {
    s = readfile(path)
    if (s == "" && ERRNO != "") return -1
    nraw = split(s, raw, "\n")
    LEXN = nraw
    id = perm ? NH : NP
    nl = 0
    open = 0
    incom = 0
    for (i = 1; i <= nraw; i++) {
        line = raw[i]
        ln = i
        if (index(line, "\\"))
            while (line ~ /\\[ \t\r]*$/ && i < nraw) {
                sub(/\\[ \t\r]*$/, "", line)
                line = line raw[++i]
            }
        if (incom) {
            p = index(line, "*/")
            if (!p) continue
            line = substr(line, p + 2)
            incom = 0
        }
        if (!open && line !~ SLOWRE) {
            n = patsplit(line, T, FASTRE, SEP)
            if (!n) continue
            lo[++nl] = id + 1
            t = T[1]
            TT[++id] = t; TK[id] = FCLS[substr(t, 1, 1)]; TS[id] = 1; TL[id] = ln; TF[id] = fid
            for (k = 2; k <= n; k++) { t = T[k]; TT[++id] = t; TK[id] = FCLS[substr(t, 1, 1)]; TS[id] = SEP[k - 1] != ""; TL[id] = ln; TF[id] = fid }
            hi[nl] = id
            continue
        }
        n = patsplit(line, T, RE, SEP)
        sp = 1
        for (k = 1; k <= n; k++) {
            t = T[k]
            c = substr(t, 1, 1)
            kind = CLS[c]
            if (kind == 1) {
                if ((c in PFX) && (index(t, "\"") || index(t, "'"))) kind = index(t, "\"") ? 3 : 4
            } else if (!kind) {
                if (c == "/") {
                    if (t ~ /^\/\//) break
                    if (t ~ /^\/\*/) {
                        if (length(t) < 4 || substr(t, length(t) - 1) != "*/") { incom = 1; break }
                        sp = 1
                        continue
                    }
                    kind = 5
                } else if (c == ".") kind = t ~ /^\.[0-9]/ ? 2 : 5
                else if (length(t) > 1) kind = c == "\"" ? 3 : 4
                else kind = 5
            }
            if (!open) { open = 1; lo[++nl] = id + 1 }
            TT[++id] = t
            TK[id] = kind
            TS[id] = sp || SEP[k - 1] != ""
            sp = 0
            TL[id] = ln
            TF[id] = fid
        }
        if (open && !incom) { hi[nl] = id; open = 0 }
    }
    if (open) hi[nl] = id
    if (perm) NH = id; else NP = id
    return nl
}


function num_make(u, h, l) { return u " " h " " l }
function num_fromint(v) { return num_make(0, v < 0 ? 4294967295 : 0, v < 0 ? 4294967296 + v : v) }
function num_parse(s,    t, u, base, i, c, d, h, l, x, n) {
    t = tolower(s)
    gsub(/'/, "", t)
    u = 0
    base = 10
    if (t ~ /^0x/) { base = 16; t = substr(t, 3) }
    else if (t ~ /^0b/) { base = 2; t = substr(t, 3) }
    else if (t ~ /^0[0-7]/) base = 8
    sub(/(wb|l|z)+$/, "", t)
    if (t ~ /u/) { u = 1; sub(/(u|wb|l|z)+$/, "", t) }
    sub(/(u|wb|l|z)+$/, "", t)
    h = 0
    l = 0
    n = length(t)
    for (i = 1; i <= n; i++) {
        d = index("0123456789abcdef", substr(t, i, 1)) - 1
        if (d < 0 || d >= base) break
        x = l * base + d
        l = x % 4294967296
        h = (h * base + int(x / 4294967296)) % 4294967296
    }
    if (h >= 2147483648) u = 1
    return num_make(u, h, l)
}
function num_iszero(a,    p) { split(a, p, " "); return p[2] == 0 && p[3] == 0 }
function num_bool(c) { return c ? "0 0 1" : "0 0 0" }
function num_add(a, b,    p, q, l, c) {
    split(a, p, " "); split(b, q, " ")
    l = p[3] + q[3]
    c = l >= 4294967296
    return num_make(p[1] || q[1], (p[2] + q[2] + c) % 4294967296, l % 4294967296)
}
function num_inv(a,    p) { split(a, p, " "); return num_make(p[1], 4294967295 - p[2], 4294967295 - p[3]) }
function num_neg(a,    p) { split(a, p, " "); return num_keep(num_add(num_inv(a), "0 0 1"), p[1]) }
function num_keep(a, u,    p) { split(a, p, " "); return num_make(u, p[2], p[3]) }
function num_sub_(a, b) { return num_add(a, num_neg(b)) }
function num_mul(a, b,    p, q, x, y, r, i, j, c, v) {
    split(a, p, " "); split(b, q, " ")
    x[0] = p[3] % 65536; x[1] = int(p[3] / 65536); x[2] = p[2] % 65536; x[3] = int(p[2] / 65536)
    y[0] = q[3] % 65536; y[1] = int(q[3] / 65536); y[2] = q[2] % 65536; y[3] = int(q[2] / 65536)
    c = 0
    for (i = 0; i < 4; i++) {
        v = c
        for (j = 0; j <= i; j++) v += x[j] * y[i - j]
        r[i] = v % 65536
        c = int(v / 65536)
    }
    return num_make(p[1] || q[1], r[2] + r[3] * 65536, r[0] + r[1] * 65536)
}
function num_ucmp(a, b,    p, q) {
    split(a, p, " "); split(b, q, " ")
    if (p[2] + 0 != q[2] + 0) return p[2] + 0 < q[2] + 0 ? -1 : 1
    if (p[3] + 0 != q[3] + 0) return p[3] + 0 < q[3] + 0 ? -1 : 1
    return 0
}
function num_isneg(a,    p) { split(a, p, " "); return !p[1] && p[2] >= 2147483648 }
function num_cmp(a, b,    p, q) {
    split(a, p, " "); split(b, q, " ")
    if (!(p[1] || q[1])) {
        a = num_make(0, (p[2] + 2147483648) % 4294967296, p[3])
        b = num_make(0, (q[2] + 2147483648) % 4294967296, q[3])
    }
    return num_ucmp(a, b)
}
function num_shl1(a,    p, l) { split(a, p, " "); l = p[3] * 2; return num_make(p[1], (p[2] * 2 + (l >= 4294967296)) % 4294967296, l % 4294967296) }
function num_shr1(a, arith,    p, top) {
    split(a, p, " ")
    top = (arith && p[2] >= 2147483648) ? 2147483648 : 0
    return num_make(p[1], int(p[2] / 2) + top, int(p[3] / 2) + (p[2] % 2) * 2147483648)
}
function num_shift(a, b, left,    p, q, n, i, ar) {
    split(a, p, " "); split(b, q, " ")
    n = q[3] % 64
    ar = !p[1]
    for (i = 0; i < n; i++) a = left ? num_shl1(a) : num_shr1(a, ar)
    return a
}
function num_bits(a, b, op,    p, q) {
    split(a, p, " "); split(b, q, " ")
    if (op == "&") return num_make(p[1] || q[1], and(p[2] + 0, q[2] + 0), and(p[3] + 0, q[3] + 0))
    if (op == "|") return num_make(p[1] || q[1], or(p[2] + 0, q[2] + 0), or(p[3] + 0, q[3] + 0))
    return num_make(p[1] || q[1], xor(p[2] + 0, q[2] + 0), xor(p[3] + 0, q[3] + 0))
}
function num_divmod(a, b, mod,    p, q, u, na, nb, quo, rem, i, pa) {
    split(a, p, " "); split(b, q, " ")
    u = p[1] || q[1]
    if (num_iszero(b)) { DIVZERO = 1; return num_make(u, 0, 0) }
    na = !u && p[2] >= 2147483648
    nb = !u && q[2] >= 2147483648
    if (na) a = num_neg(a)
    if (nb) b = num_neg(b)
    quo = "1 0 0"
    rem = "1 0 0"
    split(a, pa, " ")
    for (i = 63; i >= 0; i--) {
        rem = num_shl1(rem)
        if (int((i >= 32 ? pa[2] : pa[3]) / 2 ^ (i % 32)) % 2) rem = num_add(rem, "1 0 1")
        quo = num_shl1(quo)
        if (num_ucmp(rem, b) >= 0) { rem = num_sub_(rem, num_keep(b, 1)); quo = num_add(quo, "1 0 1") }
    }
    if (mod) return num_keep(na ? num_neg(rem) : rem, u)
    return num_keep(na != nb ? num_neg(quo) : quo, u)
}


function pp_init() {
    HSS[0] = "|"
    NHS = 0
    NBP = 500000000
}

function pp_reset() {
    delete MAC; delete MFN; delete MNP; delete MVA; delete MB; delete ME
    delete ONCE
    delete TH; delete TM; delete TE
    NB = 0
    IFD = 0
    ON = 1
    SP = 0
    FL = 0
    SRCOK = 1
    COUNTER = 0
    BRSEEN = 0
    BRDEPTH = 0
}

function pp_newtok(text, kind, sp, line, fid, hs, mac,    id) {
    id = ++NP
    TT[id] = text; TK[id] = kind; TS[id] = sp; TL[id] = line; TF[id] = fid; TH[id] = hs; TM[id] = mac
    return id
}
function pp_copy(t,    id) {
    id = ++NP
    TT[id] = TT[t]
    TK[id] = TK[t]
    TS[id] = TS[t]
    TL[id] = TL[t]
    TF[id] = TF[t]
    if (t in TH) TH[id] = TH[t]
    if (t in TM) TM[id] = TM[t]
    if (t in TE) TE[id] = TE[t]
    return id
}

function pp_hsid(s) {
    if (!(s in HSN)) { HSS[++NHS] = s; HSN[s] = NHS }
    return HSN[s]
}
function pp_hsadd(h, name,    k) {
    h += 0
    if (index(HSS[h], "|" name "|")) return h
    k = h SUBSEP name
    if (!(k in HSA)) HSA[k] = pp_hsid(HSS[h] name "|")
    return HSA[k]
}
function pp_hsunion(a, b,    k, n, p, i, r) {
    if (a == b || !b) return a
    if (!a) return b
    k = a SUBSEP b
    if (!(k in HSU)) {
        n = split(HSS[b], p, "|")
        r = a
        for (i = 2; i < n; i++) r = pp_hsadd(r, p[i])
        HSU[k] = r
    }
    return HSU[k]
}
function pp_hsinter(a, b,    k, n, p, i, r) {
    if (a == b) return a
    if (!a || !b) return 0
    k = a SUBSEP b
    if (!(k in HSI)) {
        n = split(HSS[a], p, "|")
        r = 0
        for (i = 2; i < n; i++) if (index(HSS[b], "|" p[i] "|")) r = pp_hsadd(r, p[i])
        HSI[k] = r
    }
    return HSI[k]
}

function pp_diag(t, msg) {
    NDIAG++
    DIAG[NDIAG] = FNAME[TF[t]] ":" TL[t] ": " msg
}

function pp_define(lo, hi,    name, s) {
    if (lo in DCN) {
        name = DCN[lo]
        if (name in MAC && FNAME[TF[lo]] == "<predefine>") return
        MAC[name] = 1
        MFN[name] = DCF[lo]
        MNP[name] = DCP[lo]
        MVA[name] = DCV[lo]
        MB[name] = DCB[lo]
        ME[name] = DCE[lo]
        return
    }
    if (lo < 500000000 || lo > hi || TK[lo] != 1) { pp_compile(lo, hi); return }
    name = TT[lo]
    if (name in MAC && FNAME[TF[lo]] == "<predefine>") return
    s = NB
    NB = NBP
    pp_compile(lo, hi)
    NBP = NB
    NB = s
    DCN[lo] = name
    DCF[lo] = MFN[name]
    DCP[lo] = MNP[name]
    DCV[lo] = MVA[name]
    DCB[lo] = MB[name]
    DCE[lo] = ME[name]
}
function pp_compile(lo, hi,    name, i, p, np, fn, va, param, t, n, depth, start, k, vaopt, q) {
    if (lo > hi || TK[lo] != 1) { pp_diag(lo, "macro name missing"); return }
    name = TT[lo]
    i = lo + 1
    fn = 0
    np = 0
    va = 0
    if (i <= hi && TT[i] == "(" && !TS[i]) {
        fn = 1
        for (i++; i <= hi && TT[i] != ")"; i++) {
            t = TT[i]
            if (t == ",") continue
            if (t == "...") {
                va = 1
                if (TT[i - 1] == "(" || TT[i - 1] == ",") param["__VA_ARGS__"] = ++np
            } else param[t] = ++np
        }
        i++
    }
    if (name in MAC && FNAME[TF[lo]] == "<predefine>") return
    MAC[name] = 1
    MFN[name] = fn
    MNP[name] = np
    MVA[name] = va
    MB[name] = NB + 1
    start = i
    for (; i <= hi; i++) {
        t = TT[i]
        k = ++NB
        BTK[k] = i
        if (fn && (t == "#" || t == "%:") && i < hi && (TT[i + 1] in param)) {
            BOP[k] = 1
            BARG[k] = param[TT[++i]]
            BTK[k] = i - 1
        } else if (fn && (t == "#" || t == "%:") && i < hi && TT[i + 1] == "__VA_OPT__") {
            BOP[k] = 5
        } else if ((t == "##" || t == "%:%:") && i > start && i < hi) {
            BOP[k] = 2
        } else if (t in param) {
            BOP[k] = 3
            BARG[k] = param[t]
        } else if (va && t == "__VA_OPT__" && i < hi && TT[i + 1] == "(") {
            BOP[k] = 4
            vaopt[++q] = k
            i++
            depth = 1
            for (i++; i <= hi; i++) {
                t = TT[i]
                if (t == "(") depth++
                else if (t == ")" && --depth == 0) break
                n = ++NB
                BTK[n] = i
                if ((t == "#" || t == "%:") && i < hi && (TT[i + 1] in param)) { BOP[n] = 1; BARG[n] = param[TT[++i]] }
                else if ((t == "##" || t == "%:%:") && n > k + 1) BOP[n] = 2
                else if (t in param) { BOP[n] = 3; BARG[n] = param[t] }
                else BOP[n] = 0
            }
            BARG[k] = NB + 1
        } else BOP[k] = 0
    }
    ME[name] = NB + 1
}

function pp_undef(name) { delete MAC[name] }

function pp_nexttok(    t) {
    if (SP > FL) return ST[SP--]
    if (!SRCOK) return 0
    while (CP > CE) {
        if (++CL > NL[CF]) return 0
        t = LLO[CF][CL]
        if (TT[t] == "#" || TT[t] == "%:") { pp_directive(t, LHI[CF][CL]); continue }
        if (!ON) continue
        CP = t
        CE = LHI[CF][CL]
    }
    return CP++
}

function pp_peek(    j, t) {
    if (SP > FL) return ST[SP]
    if (!SRCOK) return 0
    if (CP <= CE) return CP
    for (j = CL + 1; j <= NL[CF]; j++) {
        t = LLO[CF][j]
        if (TT[t] == "#" || TT[t] == "%:") return 0
        return t
    }
    return 0
}

function pp_run(res,    t, name, h, x) {
    while (1) {
        if (SP > FL) t = ST[SP--]
        else if (SRCOK && CP <= CE) t = CP++
        else break
        if (TK[t] != 1) { res[++res[0]] = t; continue }
        name = TT[t]
        if (INCOND && (name == "defined" || ((name in HASOP) && TT[pp_peek()] == "("))) { pp_condop(name, t, res); continue }
        if (!(name in MAC)) {
            if (name == "__LINE__") t = pp_newtok((t in TE ? TE[t] : TL[t]) + LINEADJ, 2, TS[t], TL[t], TF[t], 0, TM[t])
            else if (name == "__FILE__") t = pp_newtok("\"" FNAME[TF[t]] "\"", 3, TS[t], TL[t], TF[t], 0, TM[t])
            else if (name == "__COUNTER__") t = pp_newtok(COUNTER++, 2, TS[t], TL[t], TF[t], 0, TM[t])
            else if (name == "_Pragma" && TT[pp_peek()] == "(") {
                for (x = pp_nexttok(); x && TT[x] != ")"; x = pp_nexttok());
                continue
            }
            res[++res[0]] = t
            continue
        }
        h = TH[t]
        if (h && index(HSS[h], "|" name "|")) { res[++res[0]] = t; continue }
        if (!MFN[name]) pp_substitute(name, t, pp_hsadd(h, name))
        else if (TT[pp_peek()] != "(") res[++res[0]] = t
        else pp_invoke(name, t)
    }
}

function pp_invoke(name, t,    x, depth, na, lo, hi, a, n, np, va, rh) {
    pp_nexttok()
    np = MNP[name]
    va = MVA[name]
    depth = 0
    na = 1
    lo[1] = 1
    n = 0
    while (1) {
        x = pp_nexttok()
        if (!x) { pp_diag(t, "unterminated invocation of " name); return }
        if (TK[x] == 5) {
            if (TT[x] == "(") depth++
            else if (TT[x] == ")") {
                if (!depth) break
                depth--
            } else if (TT[x] == "," && !depth && !(va && na >= np)) {
                hi[na] = n
                lo[++na] = n + 1
                continue
            }
        }
        a[++n] = x
    }
    hi[na] = n
    if (na == 1 && np == 0 && n == 0) na = 0
    if (na < np) {
        if (!(va && na == np - 1)) pp_diag(t, "too few arguments for " name)
        while (na < np) { lo[++na] = n + 1; hi[na] = n }
    } else if (na > np) pp_diag(t, "too many arguments for " name)
    rh = pp_hsadd(pp_hsinter(TH[t], TH[x]), name)
    pp_substitute(name, t, rh, a, lo, hi, (x in TE) ? TE[x] : TL[x])
}

function pp_substitute(name, t, hs, a, lo, hi, end,    res, xp, done, i, x, k, mac, first, line, fid, h) {
    if (!end) end = (t in TE) ? TE[t] : TL[t]
    pp_body(MB[name], ME[name], name, t, a, lo, hi, xp, done, res)
    mac = TM[t] != "" ? TM[t] : name
    line = TL[t]
    fid = TF[t]
    k = 0
    for (i = 1; i <= res[0]; i++) {
        x = res[i]
        if (TK[x] == 8) continue
        h = (x in TH) ? TH[x] : 0
        TH[x] = h ? pp_hsunion(h, hs) : hs
        TL[x] = line
        TF[x] = fid
        TM[x] = mac
        if (end != line) TE[x] = end
        res[++k] = x
    }
    if (k) TS[res[1]] = TS[t]
    for (; k >= 1; k--) ST[++SP] = res[k]
}

function pp_expandarg(p, a, lo, hi, xp, done,    out, i, fl, ok) {
    if (p in done) return
    done[p] = 1
    xp[p][0] = 0
    if (hi[p] < lo[p]) return
    fl = FL
    ok = SRCOK
    FL = SP
    SRCOK = 0
    for (i = hi[p]; i >= lo[p]; i--) ST[++SP] = pp_copy(a[i])
    pp_run(xp[p])
    FL = fl
    SRCOK = ok
}

function pp_stringize(p, a, lo, hi, t,    s, i, x, v) {
    s = ""
    for (i = lo[p]; i <= hi[p]; i++) {
        x = a[i]
        v = TT[x]
        if (TK[x] == 3 || TK[x] == 4) { gsub(/\\/, "\\\\", v); gsub(/"/, "\\\"", v) }
        if (i > lo[p] && (TS[x] || TL[x] != TL[a[i - 1]])) s = s " "
        s = s v
    }
    return pp_newtok("\"" s "\"", 3, TS[t], TL[t], TF[t], 0, "")
}

function pp_classify(s) {
    if (s ~ /^(u8|[uUL])?"/) return 3
    if (s ~ /^(u8|[uUL])?'/) return 4
    if (s ~ "^[A-Za-z_$\200-\377][A-Za-z0-9_$\200-\377]*$") return 1
    if (s ~ /^\.?[0-9]([eEpP][+-]|'?[A-Za-z0-9_]|\.)*$/) return 2
    return 5
}

function pp_paste(res, r, nr, t,    i, n, x, s) {
    if (!nr) return
    n = res[0]
    if (!n) { for (i = 1; i <= nr; i++) res[++res[0]] = r[i]; return }
    x = res[n]
    if (TK[x] == 8) res[n] = r[1]
    else if (TK[r[1]] != 8) {
        s = TT[x] TT[r[1]]
        if (pp_classify(s) == 5 && s !~ /^(\+\+|--|<<|>>|<=|>=|==|!=|&&|\|\||->|##|::|<<=|>>=|\.\.\.|[*\/%+&^|-]=|<:|:>|<%|%>|%:|%:%:)$/) {
            pp_diag(t, "pasting forms invalid token " s)
            res[++res[0]] = r[1]
        } else res[n] = pp_newtok(s, pp_classify(s), TS[x], TL[x], TF[x], pp_hsinter(TH[x], TH[r[1]]), TM[x])
    }
    for (i = 2; i <= nr; i++) res[++res[0]] = r[i]
}

function pp_operand(i, end, name, t, a, lo, hi, xp, done, r,    op, p, k, sub_, j, m) {
    op = BOP[i]
    r[0] = 0
    if (op == 1) { r[++r[0]] = pp_stringize(BARG[i], a, lo, hi, t); return i + 1 }
    if (op == 3) {
        p = BARG[i]
        for (k = lo[p]; k <= hi[p]; k++) r[++r[0]] = pp_copy(a[k])
        if (r[0]) TS[r[1]] = TS[BTK[i]]
        if (!r[0]) r[++r[0]] = pp_newtok("", 8, 0, TL[t], TF[t], 0, "")
        return i + 1
    }
    if (op == 4) {
        m = pp_vaopt(i, name, t, a, lo, hi, xp, done, r)
        if (!r[0]) r[++r[0]] = pp_newtok("", 8, 0, TL[t], TF[t], 0, "")
        return m
    }
    if (op == 5) {
        m = pp_vaopt(i + 1, name, t, a, lo, hi, xp, done, sub_)
        k = 0
        for (j = 1; j <= sub_[0]; j++) if (TK[sub_[j]] != 8) { p = ++k; sub_[p] = sub_[j] }
        j = ""
        for (p = 1; p <= k; p++) {
            op = TT[sub_[p]]
            if (TK[sub_[p]] == 3 || TK[sub_[p]] == 4) { gsub(/\\/, "\\\\", op); gsub(/"/, "\\\"", op) }
            j = j (p > 1 && TS[sub_[p]] ? " " : "") op
        }
        r[++r[0]] = pp_newtok("\"" j "\"", 3, TS[BTK[i]], TL[t], TF[t], 0, "")
        return m
    }
    r[++r[0]] = pp_copy(BTK[i])
    return i + 1
}

function pp_vaopt(i, name, t, a, lo, hi, xp, done, r,    p, end) {
    end = BARG[i]
    p = MNP[name]
    r[0] = 0
    if (p) {
        pp_expandarg(p, a, lo, hi, xp, done)
        if (xp[p][0]) pp_body(i + 1, end, name, t, a, lo, hi, xp, done, r)
    }
    return end
}

function pp_body(i, end, name, t, a, lo, hi, xp, done, res,    op, p, k, r, j, n, next_, rop) {
    res[0] = 0
    while (i < end) {
        op = BOP[i]
        if (op == 0) { res[++res[0]] = pp_copy(BTK[i]); i++; continue }
        if (op == 2) {
            rop = BOP[i + 1]
            if (rop == 3 && MVA[name] && BARG[i + 1] == MNP[name] && res[0] && TT[res[res[0]]] == ",") {
                p = BARG[i + 1]
                if (hi[p] < lo[p]) res[0]--
                else for (k = lo[p]; k <= hi[p]; k++) res[++res[0]] = pp_copy(a[k])
                i += 2
                continue
            }
            delete r
            i = pp_operand(i + 1, end, name, t, a, lo, hi, xp, done, r)
            pp_paste(res, r, r[0], t)
            continue
        }
        next_ = op == 4 ? BARG[i] : i + 1
        if (next_ < end && BOP[next_] == 2) {
            delete r
            i = pp_operand(i, end, name, t, a, lo, hi, xp, done, r)
            for (j = 1; j <= r[0]; j++) res[++res[0]] = r[j]
            continue
        }
        if (op == 3) {
            p = BARG[i]
            pp_expandarg(p, a, lo, hi, xp, done)
            n = xp[p][0]
            for (k = 1; k <= n; k++) {
                j = pp_copy(xp[p][k])
                if (k == 1) TS[j] = TS[BTK[i]]
                res[++res[0]] = j
            }
            i++
            continue
        }
        delete r
        i = pp_operand(i, end, name, t, a, lo, hi, xp, done, r)
        for (j = 1; j <= r[0]; j++) res[++res[0]] = r[j]
    }
}

function pp_headername(i, hi,    s, k) {
    if (i > hi) return ""
    if (TK[i] == 3) return TT[i]
    if (TT[i] != "<") return ""
    s = "<"
    for (k = i + 1; k <= hi; k++) {
        s = s TT[k]
        if (TT[k] == ">") return s
    }
    return ""
}

function pp_expandline(lo, hi, res,    fl, ok, i) {
    fl = FL
    ok = SRCOK
    FL = SP
    SRCOK = 0
    res[0] = 0
    for (i = hi; i >= lo; i--) ST[++SP] = pp_copy(i)
    pp_run(res)
    FL = fl
    SRCOK = ok
}

function pp_resolve(name, from, nxt,    k) {
    k = name SUBSEP from SUBSEP nxt
    if (!(k in RES)) RES[k] = pp_search(name, from, nxt)
    return RES[k]
}
function pp_search(name, from, nxt,    q, base, rel, i, p, start) {
    if (name == "") return ""
    q = substr(name, 1, 1) == "\""
    rel = substr(name, 2, length(name) - 2)
    if (substr(rel, 1, 1) == "/") return pp_exists(rel) ? rel : ""
    if (q && !nxt) {
        base = FNAME[from]
        if (!sub(/\/[^\/]*$/, "", base)) base = "."
        p = pp_norm(base "/" rel)
        if (pp_exists(p)) return p
    }
    start = 1
    if (nxt) for (i = 1; i <= NINC; i++) if (index(FNAME[from], INCDIR[i] "/") == 1) start = i + 1
    for (i = start; i <= NINC; i++) {
        p = pp_norm(INCDIR[i] "/" rel)
        if (pp_exists(p)) return p
    }
    return ""
}
function pp_norm(p,    n, a, i, k, o, lead) {
    if (!index(p, "./") && !index(p, "//")) return p
    lead = substr(p, 1, 1) == "/" ? "/" : ""
    n = split(p, a, "/")
    k = 0
    for (i = 1; i <= n; i++) {
        if (a[i] == "" || a[i] == ".") continue
        if (a[i] == ".." && k && o[k] != "..") { k--; continue }
        o[++k] = a[i]
    }
    p = lead
    for (i = 1; i <= k; i++) p = p (i > 1 ? "/" : "") o[i]
    return p
}
function pp_exists(p,    st) {
    if (!(p in EX)) EX[p] = stat(p, st) == 0 && st["type"] == "file"
    return EX[p]
}

function pp_release(fid) {
    if (FNAME[fid] in FID) return
    delete LLO[fid]; delete LHI[fid]; delete DLINE[fid]; delete DIDX[fid]
    delete NL[fid]; delete DN[fid]
}
function pp_load(path, perm,    fid, lo, hi, n, i) {
    if (path in FID) return FID[path]
    fid = ++NF_
    FNAME[fid] = path
    n = lex_file(path, fid, perm, lo, hi)
    if (n < 0) return 0
    NL[fid] = n
    LLO[fid][0] = 0
    LHI[fid][0] = 0
    for (i = 1; i <= n; i++) { LLO[fid][i] = lo[i]; LHI[fid][i] = hi[i] }
    pp_index(fid)
    if (perm) {
        FID[path] = fid
        pp_guard(fid)
        cc_scantypedefs(fid)
    }
    return fid
}

function pp_guard(fid,    n, a, b, z, d, i, t, w) {
    n = NL[fid]
    if (n < 3) return
    a = LLO[fid][1]
    b = LLO[fid][2]
    z = LLO[fid][n]
    if (!(TT[a] == "#" && TT[a + 1] == "ifndef" && TT[b] == "#" && TT[b + 1] == "define" && TT[b + 2] == TT[a + 2] && TT[z] == "#" && TT[z + 1] == "endif")) return
    d = 1
    for (i = 2; i < n; i++) {
        t = LLO[fid][i]
        if (TT[t] != "#" || t == LHI[fid][i]) continue
        w = TT[t + 1]
        if (w == "if" || w == "ifdef" || w == "ifndef") d++
        else if (w == "endif") { if (--d == 0) return }
        else if (d == 1 && (w == "else" || w == "elif" || w == "elifdef" || w == "elifndef")) return
    }
    if (d == 1) GUARD[fid] = TT[a + 2]
}

function pp_process(fid, emit,    sf, sl, sp, se, se2, t, e, p, ifd, on, n, d, last) {
    sf = CF; sl = CL; sp = CP; se = CE; se2 = EMIT
    CF = fid
    EMIT = emit
    ifd = IFD
    on = ON
    if (emit) {
        last = NL[fid]
        for (CL = 1; CL <= last; CL++) {
            t = LLO[fid][CL]
            e = LHI[fid][CL]
            if (TT[t] == "#" || TT[t] == "%:") {
                CP = 1; CE = 0
                pp_directive(t, e)
                if (!ON && (t in JMP)) CL = JMP[t] - 1
                continue
            }
            if (!ON) continue
            n = OUT[0]
            for (p = t; p <= e; p++) {
                if (TK[p] == 1 && ((TT[p] in MAC) || (TT[p] in DYNAMIC))) break
                OUT[++n] = p
            }
            OUT[0] = n
            if (p > e) continue
            CP = p
            CE = e
            pp_run(OUT)
            CP = 1
            CE = 0
        }
    } else {
        last = DN[fid]
        for (d = 1; d <= last; d++) {
            CL = DLINE[fid][d]
            t = LLO[fid][CL]
            CP = 1; CE = 0
            pp_directive(t, LHI[fid][CL])
            if (!ON && (t in JMP)) d = DIDX[fid][JMP[t]] - 1
        }
    }
    if (IFD != ifd) { pp_diag(LLO[fid][NL[fid]], "unterminated conditional"); IFD = ifd; ON = on }
    CF = sf; CL = sl; CP = sp; CE = se; EMIT = se2
}

function pp_depth(    i, t) {
    for (i = BRSEEN + 1; i <= OUT[0]; i++) {
        t = TT[OUT[i]]
        if (t == "{") BRDEPTH++
        else if (t == "}") BRDEPTH--
    }
    BRSEEN = OUT[0]
    return BRDEPTH
}

function pp_include(i, hi, nxt, t,    name, path, fid, r, emit) {
    if (INCFATAL) return
    name = pp_headername(i, hi)
    if (name == "") {
        pp_expandline(i, hi, r)
        name = ""
        if (r[0] && TK[r[1]] == 3) name = TT[r[1]]
        else if (r[0] && TT[r[1]] == "<") for (i = 1; i <= r[0]; i++) name = name TT[r[i]]
    }
    path = pp_resolve(name, TF[t], nxt)
    if (path == "") { NMISS++; return }
    if (path in ONCE) return
    fid = pp_load(path, 1)
    if (!fid) return
    INCLUDES[fid] = 1
    if ((fid in GUARD) && (GUARD[fid] in MAC)) return
    if (++INCDEPTH > 200) { pp_diag(t, "include nested too deeply"); INCDEPTH--; INCFATAL = 1; return }
    emit = TUMODE || path ~ /\.(inc|def|tbl)(\.[ch])?$/ || (EMIT && (pp_depth() > 0 || (OUT[0] && (TT[OUT[OUT[0]]] in MIDDLE))))
    if (MODE == "events" && path ~ /\.inc\.[ch]$/) emit = 0
    pp_process(fid, emit)
    INCDEPTH--
}

function pp_embed(i, hi, t,    name, path, s, n, k, r, lim, pre, suf, empty, d, key, j, lst) {
    name = pp_headername(i, hi)
    if (name == "") { pp_diag(t, "bad #embed"); return }
    i += substr(name, 1, 1) == "\"" ? 1 : 0
    if (substr(name, 1, 1) == "<") { while (i <= hi && TT[i] != ">") i++; i++ }
    lim = -1
    while (i <= hi) {
        key = TT[i]
        gsub(/^__|__$/, "", key)
        i++
        if (TT[i] != "(") continue
        d = 1
        j = i + 1
        for (i++; i <= hi; i++) {
            if (TT[i] == "(") d++
            else if (TT[i] == ")" && --d == 0) break
        }
        if (key == "limit") { pp_expandline(j, i - 1, r); lim = r[0] ? pp_ifvalue(r) : 0; sub(/^[01] 0 /, "", lim) }
        else if (key == "prefix") for (; j < i; j++) pre[++pre[0]] = j
        else if (key == "suffix") for (; j < i; j++) suf[++suf[0]] = j
        else if (key == "if_empty") for (; j < i; j++) empty[++empty[0]] = j
        i++
    }
    path = pp_resolve(name, TF[t], 0)
    if (path == "") { pp_diag(t, "#embed file not found " name); return }
    if (!EMIT) return
    s = readfile(path)
    n = length(s)
    if (lim >= 0 && lim + 0 < n) n = lim + 0
    if (!n) { for (k = 1; k <= empty[0]; k++) OUT[++OUT[0]] = pp_copy(empty[k]); return }
    if (!("a" in ORD)) for (k = 0; k < 256; k++) ORD[sprintf("%c", k)] = k
    for (k = 1; k <= pre[0]; k++) OUT[++OUT[0]] = pp_copy(pre[k])
    for (k = 1; k <= n; k++) {
        if (k > 1) OUT[++OUT[0]] = pp_newtok(",", 5, 0, TL[t], TF[t], 0, "")
        OUT[++OUT[0]] = pp_newtok(ORD[substr(s, k, 1)], 2, 0, TL[t], TF[t], 0, "")
    }
    for (k = 1; k <= suf[0]; k++) OUT[++OUT[0]] = pp_copy(suf[k])
}


function pp_has(name, t,    x, d, s, key, first) {
    pp_nexttok()
    d = 1
    key = ""
    while ((x = pp_nexttok())) {
        if (TT[x] == "(") d++
        else if (TT[x] == ")" && --d == 0) break
        if (first == "") first = TT[x]
        key = key TT[x]
    }
    if (name == "__has_include" || name == "__has_include_next" || name == "__has_embed") {
        s = substr(first, 1, 1) == "\"" ? first : substr(key, 1, index(key, ">"))
        return pp_resolve(s, TF[t], name == "__has_include_next") != ""
    }
    return (name " " key) in HAS ? HAS[name " " key] : 0
}
function pp_condop(name, t, res,    x, paren, v) {
    if (name == "defined") {
        x = pp_nexttok()
        paren = TT[x] == "("
        if (paren) x = pp_nexttok()
        v = (TT[x] in MAC) || (TT[x] in HASOP) || (TT[x] in DYNAMIC)
        if (paren) pp_nexttok()
    } else v = pp_has(name, t)
    res[++res[0]] = pp_newtok(v + 0, 2, 1, TL[t], TF[t], 0, "")
}
function pp_condition(lo, hi,    r, fl, ok, i) {
    if (lo > hi) { pp_diag(lo - 2, "#if with no expression"); return 0 }
    fl = FL
    ok = SRCOK
    FL = SP
    SRCOK = 0
    for (i = hi; i >= lo; i--) ST[++SP] = pp_copy(i)
    r[0] = 0
    INCOND = 1
    pp_run(r)
    INCOND = 0
    FL = fl
    SRCOK = ok
    return !num_iszero(pp_ifvalue(r))
}

function pp_ifvalue(r) {
    IP = 1
    IN = r[0]
    return pp_ternary(r, 1)
}

function pp_ternary(r, live,    c, a, b) {
    c = pp_binary(r, 1, live)
    if (IP <= IN && TT[r[IP]] == "?") {
        IP++
        a = pp_ternary(r, live && !num_iszero(c))
        if (TT[r[IP]] == ":") IP++
        b = pp_ternary(r, live && num_iszero(c))
        return num_keep(num_iszero(c) ? b : a, substr(a, 1, 1) == "1" || substr(b, 1, 1) == "1")
    }
    return c
}

function pp_binary(r, minp, live,    a, b, op, p, u) {
    a = pp_unary(r, live)
    while (IP <= IN) {
        op = TT[r[IP]]
        if (!(op in BINPREC) || BINPREC[op] < minp) break
        p = BINPREC[op]
        IP++
        if (op == "&&") { b = pp_binary(r, p + 1, live && !num_iszero(a)); a = num_bool(!num_iszero(a) && !num_iszero(b)); continue }
        if (op == "||") { b = pp_binary(r, p + 1, live && num_iszero(a)); a = num_bool(!num_iszero(a) || !num_iszero(b)); continue }
        b = pp_binary(r, p + 1, live)
        if (op == "+") a = num_add(a, b)
        else if (op == "-") a = num_keep(num_sub_(a, b), substr(a, 1, 1) == "1" || substr(b, 1, 1) == "1")
        else if (op == "*") a = num_mul(a, b)
        else if (op == "/" || op == "%") {
            if (num_iszero(b)) { if (live) pp_diag(r[1], "division by zero in #if"); a = num_bool(0) }
            else a = num_divmod(a, b, op == "%")
        } else if (op == "<<" || op == ">>") a = num_shift(a, b, op == "<<")
        else if (op == "<") a = num_bool(num_cmp(a, b) < 0)
        else if (op == ">") a = num_bool(num_cmp(a, b) > 0)
        else if (op == "<=") a = num_bool(num_cmp(a, b) <= 0)
        else if (op == ">=") a = num_bool(num_cmp(a, b) >= 0)
        else if (op == "==") a = num_bool(num_ucmp(a, b) == 0)
        else if (op == "!=") a = num_bool(num_ucmp(a, b) != 0)
        else a = num_bits(a, b, op)
    }
    return a
}

function pp_unary(r, live,    t, k, v, s, c, i, n) {
    if (IP > IN) { pp_diag(r[1], "bad #if expression"); return "0 0 0" }
    t = TT[r[IP]]
    k = TK[r[IP]]
    IP++
    if (k == 2) return num_parse(t)
    if (k == 1) return t == "true" ? "0 0 1" : "0 0 0"
    if (k == 4) {
        s = t
        sub(/^[^']*'/, "", s)
        sub(/'$/, "", s)
        return pp_charvalue(s, substr(t, 1, 1) == "'")
    }
    if (t == "(") { v = pp_ternary(r, live); if (TT[r[IP]] == ")") IP++; return v }
    if (t == "!") return num_bool(num_iszero(pp_unary(r, live)))
    if (t == "~") { v = pp_unary(r, live); return num_inv(v) }
    if (t == "-") return num_neg(pp_unary(r, live))
    if (t == "+") return pp_unary(r, live)
    pp_diag(r[1], "bad token in #if: " t)
    return "0 0 0"
}

function pp_charvalue(s, plain,    v, c, n, i, k, e) {
    if (!("a" in ORD)) for (k = 0; k < 256; k++) ORD[sprintf("%c", k)] = k
    n = length(s)
    v = 0
    k = 0
    for (i = 1; i <= n; i++) {
        c = substr(s, i, 1)
        if (c == "\\") {
            c = substr(s, ++i, 1)
            if (c == "x") { for (e = 0; i < n && substr(s, i + 1, 1) ~ /[0-9A-Fa-f]/; ) e = e * 16 + index("0123456789abcdef", tolower(substr(s, ++i, 1))) - 1 }
            else if (c ~ /[0-7]/) { e = c + 0; while (i < n && substr(s, i + 1, 1) ~ /[0-7]/) e = e * 8 + substr(s, ++i, 1) }
            else if (c in ESC) e = ESC[c]
            else e = ORD[c]
        } else e = ORD[c]
        v = v * 256 + e
        k++
    }
    if (plain && k == 1 && v > 127) return num_fromint(v - 256)
    return num_fromint(v % 4294967296)
}

function pp_directive(t, e,    name, a, v, d, r, i, s) {
    if (t == e) return
    a = t + 1
    name = TT[a++]
    if (name == "if" || name == "ifdef" || name == "ifndef") {
        ++IFD
        IFP[IFD] = ON
        if (!ON) v = 0
        else if (name == "if") v = pp_condition(a, e)
        else v = ((TT[a] in MAC) || (TT[a] in HASOP) || (TT[a] in DYNAMIC)) == (name == "ifdef")
        if (ON && EMIT) pp_condrow(t, name, a, e)
        ON = IFP[IFD] && v
        IFT[IFD] = v
        return
    }
    if (name == "elif" || name == "elifdef" || name == "elifndef" || name == "else") {
        if (!IFD) { pp_diag(t, "#" name " without #if"); return }
        if (!IFP[IFD] || IFT[IFD]) { ON = 0; return }
        ON = 1
        if (name == "else") v = 1
        else if (name == "elif") v = pp_condition(a, e)
        else v = (TT[a] in MAC) == (name == "elifdef")
        ON = v
        IFT[IFD] = v
        return
    }
    if (name == "endif") {
        if (!IFD) { pp_diag(t, "#endif without #if"); return }
        ON = IFP[IFD--]
        return
    }
    if (!ON) return
    if (name == "define") {
        pp_define(a, e)
        if (EMIT) cc_macrorow(a, e)
    } else if (name == "undef") pp_undef(TT[a])
    else if (name == "include" || name == "include_next" || name == "import") {
        if (EMIT) cc_includerow(pp_headername(a, e), t)
        pp_include(a, e, name == "include_next", t)
    } else if (name == "embed") pp_embed(a, e, t)
    else if (name == "error" || name == "warning") {
        s = ""
        for (i = a; i <= e; i++) s = s " " TT[i]
        pp_diag(t, "#" name s)
    } else if (name == "pragma") {
        if (TT[a] == "once") ONCE[FNAME[TF[t]]] = 1
    } else if (name == "line") {
        pp_expandline(a, e, r)
        if (r[0]) LINEADJ = TT[r[1]] - TL[t] - 1
    } else if (name != "ident" && name != "sccs" && TK[t + 1] != 2) pp_diag(t, "unknown directive #" name)
}

function pp_condrow(t, name, a, e,    s, i) {
    s = ""
    for (i = a; i <= e && length(s) < 160; i++) s = s (i > a && TS[i] ? " " : "") TT[i]
    cc_row("I", name "\t" s "\t" FNAME[TF[t]] "\t" TL[t])
}


function cc_init(    n, a, i) {
    DIG["<:"] = "["; DIG[":>"] = "]"; DIG["<%"] = "{"; DIG["%>"] = "}"
    split("( [ { ) ] } <: :> <% %>", a, " ")
    for (i in a) BRKT[a[i]] = 1
    n = split("void char short int long float double signed unsigned _Bool bool _Complex _Imaginary __int128 __int128_t __uint128_t __signed__ __signed __builtin_va_list _Float16 __fp16 _Float32 _Float64 __float128 _Decimal32 _Decimal64 _Decimal128", a, " ")
    for (i = 1; i <= n; i++) SPEC[a[i]] = 1
    n = split("const volatile restrict __const __const__ __volatile__ __volatile __restrict __restrict__ _Nonnull _Nullable _Null_unspecified __unused __single __unsafe_indexable", a, " ")
    for (i = 1; i <= n; i++) QUAL[a[i]] = 1
    n = split("typedef extern static auto register _Thread_local thread_local __thread inline __inline __inline__ __forceinline _Noreturn noreturn constexpr __extension__", a, " ")
    for (i = 1; i <= n; i++) STOR[a[i]] = 1
    split("= , ( +", a, " ")
    for (i in a) MIDDLE[a[i]] = 1
    split(") , ; ] : }", a, " ")
    for (i in a) CLOSER[a[i]] = 1
    split("__attribute__ __declspec __attribute _Alignas alignas __asm__ __asm asm [", a, " ")
    for (i in a) ATTR[a[i]] = 1
    split("size_t ssize_t ptrdiff_t intptr_t uintptr_t charptr_t nullptr_t max_align_t int8_t int16_t int32_t int64_t uint8_t uint16_t uint32_t uint64_t char8_t char16_t char32_t char64_t", a, " ")
    for (i in a) PRIM[a[i]] = 1
    split("expression_statement declaration return_statement break_statement continue_statement goto_statement do_statement field_declaration type_definition", a, " ")
    for (i in a) SEMI[a[i]] = 1
    n = split("= *= /= %= += -= <<= >>= &= ^= |=", a, " ")
    for (i = 1; i <= n; i++) ASSIGN[a[i]] = 1
    n = split("if else while for do switch case default return break continue goto sizeof struct union enum typeof __typeof__ typeof_unqual __typeof _Atomic _Alignas alignas _Alignof alignof __alignof__ _Static_assert static_assert _Generic asm __asm__ __asm __attribute__ __declspec _BitInt true false nullptr", a, " ")
    for (i = 1; i <= n; i++) KEYW[a[i]] = 1
}

function cc_row(kind, text) { ROW[++NROW] = kind "\t" text }

function cc_macrorow(a, e,    f, i, s, d) {
    f = a < e && TT[a + 1] == "(" && !TS[a + 1]
    if (MODE == "events") {
        i = a + 1
        if (f) for (d = 0; i <= e; i++) { if (TT[i] == "(") d++; else if (TT[i] == ")" && --d == 0) { i++; break } }
        for (; i <= e && length(s) < 4000; i++) s = s (s != "" && TS[i] ? " " : "") TT[i]
        gsub(/[\t\r\n]/, " ", s)
    }
    cc_row("M", TT[a] "\t" FNAME[TF[a]] "\t" TL[a] "\t" f (MODE == "events" ? "\t" s : ""))
}
function cc_includerow(name, t) { if (name != "") cc_row("N", name "\t" FNAME[TF[t]] "\t" TL[t]) }

function cc_scantypedefs(fid,    j, n, i, e, d, t, prev, found, last) {
    n = NL[fid]
    if (!n) return
    i = LLO[fid][1]
    e = LHI[fid][n]
    for (; i <= e; i++) {
        if (TT[i] != "typedef" || TT[i - 1] == "define") continue
        d = 0
        found = 0
        for (i++; i <= e; i++) {
            t = TT[i]
            if (t == "{" || t == "[" || t == "(") {
                if (t == "(" && !d && TT[i + 1] == "*" && TK[i + 2] == 1 && TT[i + 3] == ")") { GT[TT[i + 2]] = 1; found = 1 }
                if (t == "[" && !d && TK[i - 1] == 1 && !found) GT[TT[i - 1]] = 1
                if (t == "(" && !d && TK[i - 1] == 1 && !found && !(TT[i - 1] in KEYW)) { GT[TT[i - 1]] = 1; found = 1 }
                d++
            } else if (t == "}" || t == "]" || t == ")") d--
            else if (!d && (t == "," || t == ";")) {
                if (!found && TK[i - 1] == 1) GT[TT[i - 1]] = 1
                if (t == ";") break
            }
        }
    }
}

function cc_start(n,    i, t, s, sp, st, ev) {
    delete PT; delete PK; delete MATCH
    ev = MODE == "events"
    for (i = 1; i <= n; i++) {
        t = OUT[i]
        PT[i] = s = TT[t]
        PK[i] = TK[t]
        if (s in BRKT) {
            switch (s) {
            case "(": case "[": case "{": if (ev) st[++sp] = i; break
            case ")": case "]": case "}": if (sp) MATCH[st[sp--]] = i; break
            default:
                PT[i] = s = DIG[s]
                if (s == "[" || s == "{") { if (ev) st[++sp] = i }
                else if (sp) MATCH[st[sp--]] = i
            }
        }
    }
    for (i = n + 1; i <= n + 4; i++) { PT[i] = ""; PK[i] = 0 }
    N = n
    P = 1
    NN = 0
    delete NK; delete NBEG; delete NC; delete NZ; delete NX; delete NV
    delete TD; delete VAR; delete UNDO
    NU = 0
    CURFN = ""
    NERR = 0
}

function cc_node(kind, at,    n) {
    n = ++NN
    NK[n] = kind
    NBEG[n] = at
    return n
}
function cc_add(p, c) {
    if (!c) return
    if (p in NZ) NX[NZ[p]] = c
    else NC[p] = c
    NZ[p] = c
}

function cc_err(msg,    t) {
    NERR++
    if (NERR <= 20) {
        t = OUT[P <= N ? P : N]
        pp_diag(t, "parse: " msg " near '" PT[P] "'")
    }
}
function cc_expect(s) {
    if (PT[P] == s) { P++; return 1 }
    cc_err("expected '" s "'")
    return 0
}
function cc_balanced(    d, t) {
    d = 0
    for (; P <= N; P++) {
        t = PT[P]
        if (t == "(" || t == "[" || t == "{") d++
        else if (t == ")" || t == "]" || t == "}") {
            if (--d <= 0) { P++; return }
        }
    }
}
function cc_recover(    d, t) {
    d = 0
    for (; P <= N; P++) {
        t = PT[P]
        if (t == "(" || t == "[" || t == "{") d++
        else if (t == ")" || t == "]") d--
        else if (t == "}") {
            if (d <= 0) return
            if (--d == 0) { P++; return }
        } else if (t == ";" && d <= 0) { P++; return }
    }
}

function cc_attrs(    t) {
    while (1) {
        t = PT[P]
        if (t == "__attribute__" || t == "__declspec" || t == "__attribute" || t == "_Alignas" || t == "alignas" || t == "__asm__" || t == "__asm" || (t == "asm" && PT[P + 1] == "(")) {
            P++
            if (PT[P] == "(") cc_balanced()
        } else if (t == "[" && PT[P + 1] == "[") cc_balanced()
        else return
    }
}

function cc_istypename(name) { return ((name in TD) && TD[name]) || ((name in GT) && !((name in VAR) && VAR[name])) || (name ~ /_t$/ && !((name in VAR) && VAR[name])) }

function cc_shadow(name, kind) {
    if (name == "") return
    UNDO[++NU] = name SUBSEP ((name in VAR) ? VAR[name] : 0) SUBSEP ((name in TD) ? TD[name] : 0)
    if (kind) { VAR[name] = kind; TD[name] = 0 }
    else { TD[name] = 1; VAR[name] = 0 }
}
function cc_unwind(mark,    a) {
    while (NU > mark) {
        split(UNDO[NU--], a, SUBSEP)
        VAR[a[1]] = a[2] + 0
        TD[a[1]] = a[3] + 0
    }
}

function cc_typestart(i,    t) {
    t = PT[i]
    if (PK[i] != 1) return 0
    return (t in SPEC) || (t in QUAL) || t == "struct" || t == "union" || t == "enum" || t == "typeof" || t == "__typeof__" || t == "__typeof" || t == "typeof_unqual" || t == "_Atomic" || t == "_BitInt" || t == "__extension__" && cc_typestart(i + 1) || cc_istypename(t)
}

function cc_declstart(    t, i, n) {
    t = PT[P]
    if (PK[P] != 1) return t == "[" && PT[P + 1] == "["
    if ((t in SPEC) || (t in QUAL) || (t in STOR) || t == "struct" || t == "union" || t == "enum" || t == "typeof" || t == "__typeof__" || t == "typeof_unqual" || t == "__typeof" || t == "_Atomic" || t == "_Alignas" || t == "alignas" || t == "_Static_assert" || t == "static_assert" || t == "__attribute__" || t == "_BitInt") return t != "__extension__" || cc_typestart(P + 1) || PT[P + 1] in STOR
    if (t in KEYW) return 0
    if ((t in VAR) && VAR[t]) return 0
    if (PK[P + 1] == 1 && !(PT[P + 1] in KEYW)) return 1
    if (cc_istypename(t)) return PT[P + 1] != "(" && PT[P + 1] != "." && PT[P + 1] != "->" && PT[P + 1] != "[" && !(PT[P + 1] in ASSIGN) || (PT[P + 1] == "(" && PT[P + 2] == "*")
    if (PT[P + 1] == "*") {
        for (i = P + 1; PT[i] == "*" || (PT[i] in QUAL); i++);
        n = PT[i + 1]
        return PK[i] == 1 && (n == "=" || n == ";" || n == "," || n == "[")
    }
    return 0
}

function cc_specifiers(parent,    t, seen, n, flags, s, weak) {
    seen = 0
    flags = ""
    while (P <= N) {
        t = PT[P]
        if (t in STOR) {
            flags = flags " " t
            n = cc_node("storage_class_specifier", P)
            NV[n] = t
            P++
            cc_add(parent, n)
        } else if (t in QUAL) {
            n = cc_node("type_qualifier", P)
            NV[n] = t
            P++
            cc_add(parent, n)
        } else if (t == "_Atomic") {
            P++
            if (PT[P] == "(") { P++; cc_add(parent, cc_typename()); cc_expect(")"); seen = 1 }
        } else if (t in SPEC) {
            n = cc_node("primitive_type", P)
            NV[n] = t
            P++
            cc_add(parent, n)
            seen = 1
        } else if (t == "struct" || t == "union" || t == "enum") {
            cc_add(parent, cc_tag())
            seen = 1
        } else if (t == "typeof" || t == "__typeof__" || t == "__typeof" || t == "typeof_unqual") {
            n = cc_node("typeof_specifier", P++)
            if (cc_expect("(")) {
                cc_add(n, cc_typestart(P) ? cc_typename() : cc_expression())
                cc_expect(")")
            }
            cc_add(parent, n)
            seen = 1
        } else if (t == "_BitInt") {
            P++
            if (PT[P] == "(") cc_balanced()
            seen = 1
        } else if (t == "__attribute__" || t == "__declspec" || t == "_Alignas" || t == "alignas" || (t == "[" && PT[P + 1] == "[") || t == "__asm__") cc_attrs()
        else if (!seen && PK[P] == 1 && !(t in KEYW)) {
            if (!(TYPECTX && PT[P + 1] == ")") && !cc_istypename(t) && !(PK[P + 1] == 1 && !(PT[P + 1] in KEYW)) && PT[P + 1] != "*" && !(PT[P + 1] in QUAL) && PT[P + 1] != "__attribute__") break
            TYPECTX = 0
            weak = !cc_istypename(t)
            n = cc_node("type_identifier", P)
            NV[n] = t
            P++
            cc_add(parent, n)
            seen = 1
        } else if (weak && PK[P] == 1 && !(t in KEYW) && PT[P + 1] == "*" && !((t in VAR) && VAR[t])) {
            n = cc_node("type_identifier", P)
            NV[n] = t
            P++
            cc_add(parent, n)
            weak = 0
        } else if (seen && PK[P] == 1 && !(t in KEYW) && PK[P + 1] == 1 && !(PT[P + 1] in KEYW)) {
            P++
        } else break
    }
    TYPECTX = 0
    FLAGS = flags
    return seen
}

function cc_tag(    kind, n, name, body, m, v) {
    kind = PT[P]
    n = cc_node(kind "_specifier", P++)
    if (PT[P] in ATTR) cc_attrs()
    name = ""
    if (PK[P] == 1 && !(PT[P] in KEYW)) { name = PT[P]; NV[n] = name; P++ }
    if (PT[P] in ATTR) cc_attrs()
    if (kind == "enum" && PT[P] == ":") { P++; cc_specifiers(n) }
    if (PT[P] != "{") return n
    if (name != "") cc_row("T", kind "\t" name "\t" FNAME[TF[OUT[NBEG[n]]]] "\t" TL[OUT[NBEG[n]]])
    P++
    if (kind == "enum") {
        body = cc_node("enumerator_list", P - 1)
        while (P <= N && PT[P] != "}") {
            if (PK[P] != 1) { cc_err("expected enumerator"); cc_recover(); break }
            m = cc_node("enumerator", P)
            NV[m] = PT[P]
            cc_shadow(PT[P], 2)
            P++
            cc_attrs()
            if (PT[P] == "=") { P++; cc_add(m, cc_conditional()) }
            cc_add(body, m)
            if (PT[P] != ",") break
            P++
        }
    } else {
        body = cc_node("field_declaration_list", P - 1)
        while (P <= N && PT[P] != "}") {
            if (PT[P] == ";") { P++; continue }
            if (PT[P] == "_Static_assert" || PT[P] == "static_assert") { cc_add(body, cc_staticassert()); continue }
            m = cc_node("field_declaration", P)
            v = P
            cc_specifiers(m)
            while (P <= N && PT[P] != ";" && PT[P] != "}") {
                if (PT[P] != ":") cc_add(m, cc_declarator())
                if (PT[P] == ":") { P++; cc_add(m, cc_conditional()) }
                cc_attrs()
                if (PT[P] != ",") break
                P++
            }
            if (PT[P] == ";") P++
            else if (P == v) { cc_err("bad member"); cc_recover() }
            else if (PT[P] != "}") { cc_err("expected ';' after member"); cc_recover() }
            cc_add(body, m)
        }
    }
    cc_expect("}")
    cc_add(n, body)
    if (PT[P] in ATTR) cc_attrs()
    return n
}

function cc_declarator(    n, p, d, at, name, isfn, plist, t) {
    if (PT[P] in ATTR) cc_attrs()
    if (PT[P] == "*" || PT[P] == "^") {
        n = cc_node("pointer_declarator", P++)
        while ((PT[P] in QUAL) || PT[P] == "_Atomic" || PT[P] == "__attribute__") { if (PT[P] == "__attribute__") cc_attrs(); else P++ }
        cc_add(n, cc_declarator())
        return n
    }
    at = P
    d = 0
    DNAME = ""
    DTOK = 0
    DFN = 0
    if (PK[P] == 1 && !(PT[P] in KEYW)) {
        d = cc_node("identifier", P)
        NV[d] = PT[P]
        name = PT[P]
        t = P
        P++
    } else if (PT[P] == "(" && (PT[P + 1] == "*" || PT[P + 1] == "(" || PT[P + 1] == "^" || PT[P + 1] == "__attribute__" || (PK[P + 1] == 1 && !cc_typestart(P + 1) && !(PT[P + 1] in STOR) && (PT[P + 2] == ")" || PT[P + 2] == "(" || PT[P + 2] == "[")))) {
        n = cc_node("parenthesized_declarator", P++)
        cc_add(n, cc_declarator())
        name = DNAME
        t = DTOK
        isfn = DFN
        cc_expect(")")
        d = n
    }
    while (1) {
        if (PT[P] in ATTR) cc_attrs()
        if (PT[P] == "[") {
            n = cc_node("array_declarator", at)
            cc_add(n, d)
            P++
            while ((PT[P] in QUAL) || PT[P] == "static") P++
            if (PT[P] == "*" && PT[P + 1] == "]") P++
            if (PT[P] != "]") cc_add(n, cc_assignment())
            cc_expect("]")
            d = n
        } else if (PT[P] == "(") {
            n = cc_node("function_declarator", at)
            cc_add(n, d)
            plist = cc_parameters()
            cc_add(n, plist)
            if (!isfn && d && NK[d] == "identifier") { isfn = 1; PLIST = plist }
            d = n
        } else break
    }
    DNAME = name
    DTOK = t
    DFN = isfn
    return d
}

function cc_parameters(    n, m, v) {
    n = cc_node("parameter_list", P++)
    while (P <= N && PT[P] != ")") {
        if (PT[P] == "...") {
            cc_add(n, cc_node("variadic_parameter", P++))
        } else {
            m = cc_node("parameter_declaration", P)
            v = P
            cc_specifiers(m)
            if (PT[P] != "," && PT[P] != ")") cc_add(m, cc_declarator())
            else DNAME = ""
            cc_attrs()
            if (P == v) { cc_err("bad parameter"); break }
            cc_add(n, m)
        }
        if (PT[P] != ",") break
        P++
    }
    if (PT[P] != ")") { cc_err("expected ')' after parameters"); while (P <= N && PT[P] != ")" && PT[P] != "{" && PT[P] != ";") P++ }
    if (PT[P] == ")") P++
    return n
}

function cc_paramnames(plist,    m, c, x) {
    for (m = (plist in NC) ? NC[plist] : 0; m; m = (m in NX) ? NX[m] : 0) {
        for (c = (m in NC) ? NC[m] : 0; c; c = (c in NX) ? NX[c] : 0) {
            for (x = c; x && NK[x] != "identifier" && NK[x] ~ /declarator$/; x = (x in NC) ? NC[x] : 0);
            if (x && NK[x] == "identifier") cc_shadow(NV[x], 2)
        }
    }
}

function cc_typename(    n) {
    n = cc_node("type_descriptor", P)
    TYPECTX = 1
    cc_specifiers(n)
    if (PT[P] == "*" || PT[P] == "(" || PT[P] == "[") cc_add(n, cc_declarator())
    return n
}

function cc_initializer(    n, m, v) {
    if (PT[P] != "{") return cc_assignment()
    n = cc_node("initializer_list", P++)
    while (P <= N && PT[P] != "}") {
        v = P
        if ((PT[P] == "." && PK[P + 1] == 1) || PT[P] == "[") {
            m = cc_node("initializer_pair", P)
            while (PT[P] == "." || PT[P] == "[") {
                if (PT[P] == ".") P += 2
                else {
                    P++
                    cc_add(m, cc_conditional())
                    if (PT[P] == "...") { P++; cc_add(m, cc_conditional()) }
                    cc_expect("]")
                }
            }
            if (PT[P] == "=") P++
            cc_add(m, cc_initializer())
            cc_add(n, m)
        } else if (PK[P] == 1 && PT[P + 1] == ":") {
            P += 2
            cc_add(n, cc_initializer())
        } else cc_add(n, cc_initializer())
        if (PT[P] != ",") break
        P++
    }
    if (PT[P] != "}") { cc_err("expected '}' in initializer"); while (P <= N && PT[P] != "}" && PT[P] != ";") P++ }
    if (PT[P] == "}") P++
    return n
}

function cc_staticassert(    n) {
    n = cc_node("static_assert_declaration", P++)
    if (PT[P] == "(") cc_balanced()
    if (PT[P] == ";") P++
    return n
}

function cc_declaration(top,    n, d, name, t, isfn, flags, m, q, v, k, mark, i, plist, o) {
    if (PT[P] == "_Static_assert" || PT[P] == "static_assert") return cc_staticassert()
    if (top && PK[P] == 1 && PT[P + 1] == "(" && !(PT[P] in KEYW) && !(PT[P] in SPEC) && !(PT[P] in QUAL) && !(PT[P] in STOR) && !cc_istypename(PT[P])) { n = cc_macrocall(); if (n) return n }
    v = P
    n = cc_node("declaration", P)
    cc_specifiers(n)
    flags = FLAGS
    if (PT[P] == ";") { P++; return n }
    while (P <= N) {
        k = P
        d = cc_declarator()
        name = DNAME
        t = DTOK
        isfn = DFN
        plist = PLIST
        while (isfn && PK[P] == 1 && PT[P + 1] == "(" && !(PT[P] in KEYW) && !cc_istypename(PT[P])) { P++; cc_balanced() }
        if (PT[P] in ATTR) cc_attrs()
        if (top && isfn && PT[P] != ";" && PT[P] != "," && PT[P] != "=") {
            NK[n] = "function_definition"
            cc_add(n, d)
            o = OUT[t]
            cc_shadow(name, 1)
            mark = NU
            CURFN = name
            cc_paramnames(plist)
            while (P <= N && PT[P] != "{" && cc_declstart()) cc_add(n, cc_declaration(0))
            if (PT[P] == "{") cc_add(n, cc_compound())
            else { cc_err("expected function body"); cc_recover() }
            cc_row("F", name "\t" FNAME[TF[o]] "\t" TL[o] "\t" TL[OUT[P - 1 <= N ? P - 1 : N]] "\t" (flags ~ / static/) "\t" (TM[o] != "" ? TM[o] : "-"))
            CURFN = ""
            cc_unwind(mark)
            return n
        }
        if (PT[P] == "=") {
            m = cc_node("init_declarator", k)
            cc_add(m, d)
            P++
            if (name != "") cc_shadow(name, flags ~ / typedef/ ? 0 : isfn ? 1 : 2)
            cc_add(m, cc_initializer())
            cc_add(n, m)
        } else {
            cc_add(n, d)
            if (name != "") cc_shadow(name, flags ~ / typedef/ ? 0 : isfn ? 1 : 2)
        }
        if (name != "" && top) {
            o = OUT[t]
            q = flags ~ / typedef/ ? "T\ttypedef" : isfn ? "P" : "G"
            cc_row(q, name "\t" FNAME[TF[o]] "\t" TL[o])
            if (flags ~ / typedef/) GT[name] = 1
        }
        if (PT[P] != ",") break
        P++
    }
    if (PT[P] == ";") P++
    else {
        cc_err("expected ';' after declaration")
        if (P == v) P++
        cc_recover()
    }
    return n
}

function cc_macrocall(    j, d, t, n, at) {
    d = 0
    for (j = P + 1; j <= N; j++) {
        t = PT[j]
        if (t == "(") d++
        else if (t == ")" && --d == 0) break
    }
    t = PT[j + 1]
    if (t != ";" && !(t == "{" && PT[P + 2] != "*" && !cc_typestart(P + 2))) return 0
    n = cc_node("expression_statement", P)
    P = j + 1
    if (t == ";") P++
    else cc_add(n, cc_compound())
    return n
}
function cc_unit(    n, v) {
    n = cc_node("translation_unit", 1)
    while (P <= N) {
        v = P
        if (PT[P] == ";" || PT[P] == "}") P++
        else if (PT[P] == "asm" || PT[P] == "__asm__" || PT[P] == "__asm") { cc_attrs(); if (PT[P] == ";") P++ }
        else cc_add(n, cc_declaration(1))
        if (P == v) P++
    }
    return n
}

function cc_compound(    n, mark, v) {
    n = cc_node("compound_statement", P++)
    mark = NU
    while (P <= N && PT[P] != "}") {
        v = P
        cc_add(n, cc_statement())
        if (P == v) { cc_err("unexpected token"); P++ }
    }
    cc_expect("}")
    cc_unwind(mark)
    return n
}

function cc_paren(n) {
    if (cc_expect("(")) {
        cc_add(n, cc_expression())
        if (!cc_expect(")")) cc_recover()
    }
}

function cc_semi() {
    if (PT[P] == ";") { P++; return }
    cc_err("expected ';'")
    cc_recover()
}

function cc_statement(    t, n, mark, m) {
    t = PT[P]
    if (t == "__attribute__") { s = P; cc_attrs(); if (PT[P] == "return" || PT[P] == ";" || PT[P] == "goto") return cc_statement(); P = s }
    if (t == "{") return cc_compound()
    if (t == ";") { if (MODE == "events") return cc_node("expression_statement", P++); P++; return 0 }
    if (t == "[" && PT[P + 1] == "[") { cc_attrs(); return cc_statement() }
    if (PK[P] == 1) {
        if (PT[P + 1] == ":" && !(t in KEYW)) {
            n = cc_node("labeled_statement", P)
            NV[n] = t
            P += 2
            cc_attrs()
            if (PT[P] != "}") cc_add(n, cc_statement())
            return n
        }
        if (t == "if") {
            n = cc_node("if_statement", P++)
            cc_paren(n)
            cc_add(n, cc_statement())
            if (PT[P] == "else") {
                m = cc_node("else_clause", P++)
                cc_add(m, cc_statement())
                cc_add(n, m)
            }
            return n
        }
        if (t == "while" || t == "switch") {
            n = cc_node(t "_statement", P++)
            cc_paren(n)
            cc_add(n, cc_statement())
            return n
        }
        if (t == "for") {
            n = cc_node("for_statement", P++)
            mark = NU
            cc_expect("(")
            if (cc_declstart()) cc_add(n, cc_declaration(0))
            else { if (PT[P] != ";") cc_add(n, cc_expression()); cc_semi() }
            if (PT[P] != ";") cc_add(n, cc_expression())
            cc_semi()
            if (PT[P] != ")") cc_add(n, cc_expression())
            cc_expect(")")
            cc_add(n, cc_statement())
            cc_unwind(mark)
            return n
        }
        if (t == "do") {
            n = cc_node("do_statement", P++)
            cc_add(n, cc_statement())
            cc_expect("while")
            cc_paren(n)
            cc_semi()
            return n
        }
        if (t == "return") {
            n = cc_node("return_statement", P++)
            if (PT[P] != ";") cc_add(n, cc_expression())
            cc_semi()
            return n
        }
        if (t == "case" || t == "default") {
            n = cc_node("case_statement", P++)
            NV[n] = t
            if (t == "case") {
                cc_add(n, cc_conditional())
                if (PT[P] == "...") { P++; cc_add(n, cc_conditional()) }
            }
            cc_expect(":")
            while (PT[P] != "}" && PT[P] != "case" && PT[P] != "default" && P <= N) {
                m = cc_statement()
                cc_add(n, m)
            }
            return n
        }
        if (t == "break" || t == "continue") {
            n = cc_node(t "_statement", P++)
            cc_semi()
            return n
        }
        if (t == "goto") {
            n = cc_node("goto_statement", P++)
            if (PT[P] == "*") { P++; cc_add(n, cc_expression()) }
            else { NV[n] = PT[P]; P++ }
            cc_semi()
            return n
        }
        if (t == "asm" || t == "__asm__" || t == "__asm") {
            n = cc_node("gnu_asm_expression", P++)
            while (PT[P] == "volatile" || PT[P] == "__volatile__" || PT[P] == "goto" || PT[P] == "inline") P++
            if (PT[P] == "(") cc_balanced()
            cc_semi()
            return n
        }
    }
    if (cc_declstart()) return cc_declaration(0)
    n = cc_node("expression_statement", P)
    cc_add(n, cc_expression())
    if (PT[P] == ";") P++
    else if (PT[P] != "{") { cc_err("expected ';' after expression"); cc_recover() }
    return n
}

function cc_expression(    n, a) {
    a = cc_assignment()
    while (PT[P] == ",") {
        n = cc_node("comma_expression", (a ? NBEG[a] : P))
        P++
        cc_add(n, a)
        cc_add(n, cc_assignment())
        a = n
    }
    return a
}

function cc_assignment(    a, n, t) {
    if (PT[P + 1] in CLOSER) {
        t = PT[P]
        if (PK[P] == 1 && !(t in KEYW) && !(t in SPEC) && !(t in QUAL)) { n = cc_node("identifier", P++); NV[n] = t; return n }
        if (PK[P] == 2) { n = cc_node("number_literal", P++); NV[n] = t; return n }
    }
    a = cc_conditional()
    if (PT[P] in ASSIGN) {
        n = cc_node("assignment_expression", (a ? NBEG[a] : P))
        NV[n] = PT[P++]
        cc_add(n, a)
        cc_add(n, cc_initializer())
        return n
    }
    return a
}

function cc_conditional(    a, n) {
    a = cc_binary(1)
    if (PT[P] == "?") {
        n = cc_node("conditional_expression", (a ? NBEG[a] : P))
        P++
        cc_add(n, a)
        if (PT[P] != ":") cc_add(n, cc_expression())
        cc_expect(":")
        cc_add(n, cc_conditional())
        return n
    }
    return a
}

function cc_binary(minp,    a, n, op, p) {
    a = cc_castexpr()
    while ((PT[P] in BINPREC) && (p = BINPREC[PT[P]]) >= minp) {
        op = PT[P]
        n = cc_node("binary_expression", (a ? NBEG[a] : P))
        P++
        NV[n] = op
        cc_add(n, a)
        cc_add(n, cc_binary(p + 1))
        a = n
    }
    return a
}

function cc_castexpr(    n, at, ty, j) {
    if (PT[P] == "(" && cc_iscast()) {
        at = P++
        ty = cc_typename()
        cc_expect(")")
        if (PT[P] == "{") {
            n = cc_node("compound_literal_expression", at)
            cc_add(n, ty)
            cc_add(n, cc_initializer())
            return cc_postfix(n)
        }
        n = cc_node("cast_expression", at)
        cc_add(n, ty)
        cc_add(n, cc_castexpr())
        return n
    }
    return cc_unary()
}

function cc_iscast(    i, t, j) {
    i = P + 1
    if (cc_typestart(i)) {
        if (PT[i] in VAR && VAR[PT[i]]) return 0
        return 1
    }
    if (PK[i] != 1 || (PT[i] in KEYW) || ((PT[i] in VAR) && VAR[PT[i]])) return 0
    for (j = i + 1; PT[j] == "*" || (PT[j] in QUAL); j++);
    if (PT[j] != ")") return 0
    if (j > i + 1) return 1
    return PK[j + 1] == 1 || PK[j + 1] == 2 || PK[j + 1] == 3 || PK[j + 1] == 4 || PT[j + 1] == "{"
}

function cc_unary(    t, n) {
    t = PT[P]
    if (t == "++" || t == "--") {
        n = cc_node("update_expression", P++)
        NV[n] = t
        cc_add(n, cc_unary())
        return n
    }
    if (t == "&" || t == "*") {
        n = cc_node("pointer_expression", P++)
        NV[n] = t
        cc_add(n, cc_castexpr())
        return n
    }
    if (t == "-" || t == "+" || t == "!" || t == "~" || t == "__real__" || t == "__imag__") {
        n = cc_node("unary_expression", P++)
        NV[n] = t
        cc_add(n, cc_castexpr())
        return n
    }
    if (t == "&&" && PK[P + 1] == 1) {
        n = cc_node("label_address_expression", P++)
        NV[n] = PT[P++]
        return n
    }
    if (t == "sizeof" || t == "_Alignof" || t == "alignof" || t == "__alignof__" || t == "__alignof") {
        n = cc_node(t == "sizeof" ? "sizeof_expression" : "alignof_expression", P++)
        if (PT[P] == "(" && cc_typestart(P + 1)) {
            P++
            cc_add(n, cc_typename())
            cc_expect(")")
            if (PT[P] == "{") cc_add(n, cc_postfix(cc_initializer()))
        } else cc_add(n, cc_unary())
        return n
    }
    if (t == "__extension__") { P++; return cc_castexpr() }
    return cc_postfix(cc_primary())
}

function cc_strtail() {
    while (PK[P] == 3 || (PK[P] == 1 && PT[P] ~ /^([A-Z_][A-Z0-9_]+|(PRI|SCN)[A-Za-z0-9]+)$/)) P++
}
function cc_primary(    t, k, n, v) {
    t = PT[P]
    k = PK[P]
    if (k == 1) {
        if (t == "_Generic") {
            n = cc_node("generic_expression", P++)
            cc_expect("(")
            cc_add(n, cc_assignment())
            while (PT[P] == ",") {
                P++
                if (PT[P] == "default") P++
                else cc_add(n, cc_typename())
                cc_expect(":")
                cc_add(n, cc_assignment())
            }
            cc_expect(")")
            return n
        }
        if (t == "true" || t == "false" || t == "nullptr") {
            n = cc_node(t == "nullptr" ? "null" : t, P++)
            NV[n] = t
            return n
        }
        if (PK[P + 1] == 3 && t ~ /^[A-Z_][A-Z0-9_]+$/) { n = cc_node("string_literal", P++); NV[n] = t; cc_strtail(); return n }
        if (t in KEYW || t in SPEC || t in QUAL) {
            if (t in SPEC || t in QUAL || t == "struct" || t == "union" || t == "enum" || t == "typeof" || t == "__typeof__") return cc_typename()
            cc_err("unexpected keyword")
            return 0
        }
        n = cc_node("identifier", P++)
        NV[n] = t
        return n
    }
    if (k == 2) { n = cc_node("number_literal", P++); NV[n] = t; return n }
    if (k == 4) { n = cc_node("char_literal", P++); NV[n] = t; return n }
    if (k == 3) {
        n = cc_node("string_literal", P++)
        NV[n] = t
        cc_strtail()
        return n
    }
    if (t == "(") {
        if (PT[P + 1] == "{") {
            n = cc_node("statement_expression", P++)
            cc_add(n, cc_compound())
            cc_expect(")")
            return n
        }
        n = cc_node("parenthesized_expression", P++)
        cc_add(n, cc_expression())
        cc_expect(")")
        return n
    }
    if (t == "{") return cc_initializer()
    cc_err("expected expression")
    return 0
}

function cc_postfix(a,    t, n, args, callee, o) {
    while (a) {
        t = PT[P]
        if (t == "(") {
            n = cc_node("call_expression", NBEG[a])
            cc_add(n, a)
            callee = NK[a] == "identifier" ? NV[a] : ""
            o = OUT[NBEG[a]]
            if (callee != "") cc_row("C", callee "\t" FNAME[TF[o]] "\t" TL[o] "\t" (CURFN == "" ? "-" : CURFN) "\t" ((callee in VAR) && VAR[callee] == 2 && CURFN != "" ? 1 : 0) "\t" (TM[o] != "" ? TM[o] : "-"))
            args = cc_node("argument_list", P++)
            while (P <= N && PT[P] != ")") {
                if (cc_typestart(P) && !((PT[P] in VAR) && VAR[PT[P]])) cc_add(args, cc_typename())
                else cc_add(args, cc_assignment())
                if (PT[P] != ",") break
                P++
            }
            if (PT[P] != ")") { cc_err("expected ')' after arguments"); while (P <= N && PT[P] != ")" && PT[P] != ";" && PT[P] != "}") P++ }
            if (PT[P] == ")") P++
            cc_add(n, args)
            a = n
        } else if (t == "[") {
            n = cc_node("subscript_expression", NBEG[a])
            P++
            cc_add(n, a)
            cc_add(n, cc_expression())
            cc_expect("]")
            a = n
        } else if (t == "." || t == "->") {
            n = cc_node("field_expression", NBEG[a])
            P++
            NV[n] = t PT[P]
            P++
            cc_add(n, a)
            a = n
        } else if (t == "++" || t == "--") {
            n = cc_node("update_expression", NBEG[a])
            NV[n] = t
            P++
            cc_add(n, a)
            a = n
        } else break
    }
    return a
}

function cc_dump(n, d, out,    c, s) {
    s = sprintf("%*s%s", d * 2, "", NK[n])
    if (n in NV) s = s " " NV[n]
    s = s " @" TL[OUT[NBEG[n]]]
    print s > out
    for (c = (n in NC) ? NC[n] : 0; c; c = (c in NX) ? NX[c] : 0) cc_dump(c, d + 1, out)
}


function ev_init(    a, i, n) {
    n = split("while_statement condition body switch_statement condition body do_statement body condition assignment_expression left right binary_expression left right init_declarator declarator value call_expression function arguments subscript_expression argument index field_expression argument argument unary_expression argument argument pointer_expression argument argument update_expression argument argument cast_expression type value compound_literal_expression type value pointer_declarator declarator declarator enumerator value value initializer_pair value value", a, " ")
    for (i = 1; i < n; i += 3) { R1[a[i]] = a[i + 1]; R2[a[i]] = a[i + 2] }
    n = split("if_statement 1 for_statement 2 conditional_expression 3 sizeof_expression 4 array_declarator 5 function_declarator 6 case_statement 7 struct_specifier 8 union_specifier 8 enum_specifier 8 declaration 9 type_definition 9 function_definition 9 parameter_declaration 9 field_declaration 9 type_descriptor 9", a, " ")
    for (i = 1; i < n; i += 2) RCLS[a[i]] = a[i + 1] + 0
    n = split("pointer_declarator abstract_pointer_declarator array_declarator abstract_array_declarator function_declarator abstract_function_declarator parenthesized_declarator abstract_parenthesized_declarator init_declarator attributed_declarator", a, " ")
    for (i = 1; i <= n; i++) ISDECL[a[i]] = 1
    split("pointer_declarator array_declarator function_declarator parenthesized_declarator", a, " ")
    for (i in a) ABSK[a[i]] = 1
    split("parameter_list compound_statement initializer_list argument_list", a, " ")
    for (i in a) NOIDS[a[i]] = 1
    split("number_literal primitive_type null identifier type_identifier char_literal string_literal", a, " ")
    for (i in a) LEAFK[a[i]] = 1
    split("field_expression update_expression array_declarator abstract_array_declarator struct_specifier union_specifier enum_specifier goto_statement", a, " ")
    for (i in a) TAILK[a[i]] = 1
    split("( ) ; ? : [ { __attribute__", a, " ")
    for (i in a) GAPOP[a[i]] = 1
    split("initializer_pair field_expression labeled_statement goto_statement struct_specifier union_specifier enum_specifier enumerator", a, " ")
    for (i in a) GAPK[a[i]] = 1
}
function ev_text(s) { gsub(/[\t\r\n]/, " ", s); return s }
function ev_line(i) { return TL[OUT[i > N ? N : i < 1 ? 1 : i]] }
function ev_leaf(kind, role, i, text) { print "V\t" kind "\t" role "\t" TL[OUT[i]] "\t" text > EVOUT }
function ev_open(kind, role, i) { print "O\t" kind "\t" role "\t" ev_line(i) > EVOUT }
function ev_tok(i) { print "T\t" PT[i] > EVOUT }
function ev_close(i) { print "C\t" ev_line(i) > EVOUT }
function ev_gap(n, kind, i,    t) {
    t = PT[i]
    if (kind in GAPK) {
        if (kind == "initializer_pair") {
            if (t == ".") { ev_open("field_designator", "designator", i); ev_tok(i); return }
            if (PK[i] == 1 && PT[i - 1] == ".") { ev_leaf("field_identifier", "", i, t); ev_close(i); return }
        } else if (PK[i] == 1 && !(t in KEYW)) {
            if (kind == "field_expression") { if (i > NBEG[n]) { ev_leaf("field_identifier", "field", i, t); return } }
            else if (kind == "labeled_statement" || kind == "goto_statement") { ev_leaf("statement_identifier", "label", i, t); return }
            else if (kind == "enumerator") { if (i == NBEG[n]) { ev_leaf("identifier", "name", i, t); return } }
            else { ev_leaf("type_identifier", "name", i, t); return }
        }
    }
    if (PK[i] == 1) {
        if (t == "_Atomic" || (t in QUAL) && (kind in ISDECL)) { ev_open("type_qualifier", "", i); ev_tok(i); ev_close(i); return }
    } else if (PK[i] == 3 && t ~ /[\t\r\n]/) t = ev_text(t)
    print "T\t" t > EVOUT
}
function ev_role(cls, ck, k, semis, quest, colon, closed) {
    switch (cls) {
    case 1: return k == 1 ? "condition" : ck == "else_clause" ? "alternative" : "consequence"
    case 2: return closed ? "body" : semis == 0 ? "initializer" : semis == 1 ? "condition" : "update"
    case 3: return colon ? "alternative" : quest ? "consequence" : "condition"
    case 4: return ck == "type_descriptor" ? "type" : "value"
    case 5: return k == 1 && (ck == "identifier" || (ck in ISDECL)) ? "declarator" : "size"
    case 6: return ck == "parameter_list" ? "parameters" : "declarator"
    case 7: return k == 1 && !colon ? "value" : ""
    case 8: return ck == "field_declaration_list" || ck == "enumerator_list" ? "body" : ""
    case 9:
        if (ck == "compound_statement") return "body"
        if (ck == "identifier" || (ck in ISDECL)) return "declarator"
        if (ck == "struct_specifier" || ck == "union_specifier" || ck == "enum_specifier" || ck == "typeof_specifier" || ck == "primitive_type" || ck == "type_identifier") return "type"
    }
    return ""
}
function ev_named(n,    c) {
    if (NK[n] == "identifier") return 1
    for (c = (n in NC) ? NC[n] : 0; c; c = (c in NX) ? NX[c] : 0) if ((NK[c] == "identifier" || (NK[c] in ISDECL)) && ev_named(c)) return 1
    return 0
}
function ev_string(kind, role, i,    v, q) {
    v = PT[i]
    q = kind == "char_literal" ? "'" : "\""
    ev_open(kind, role, i)
    if (match(v, /["'].*["']/)) {
        print "T\t" q > EVOUT
        ev_leaf(kind == "char_literal" ? "character" : "string_content", "", i, ev_text(substr(v, RSTART + 1, RLENGTH - 2)))
        print "T\t" q > EVOUT
    } else ev_tok(i)
    ev_close(i)
}
function ev_walk(n, role, idrole,    kind, i, c, k, e, semis, quest, colon, closed, depth, ck, r, ids, v, end, cls, decl, simple) {
    kind = NK[n]
    i = NBEG[n]
    if ((kind in LEAFK) && !(n in NC) && (n in NV)) {
        v = NV[n]
        switch (kind) {
        case "identifier":
            if (v == "NULL") { ev_open("null", role, i); ev_tok(i); ev_close(i); return i }
            print "V\t" (idrole != "" ? idrole : kind) "\t" role "\t" TL[OUT[i]] "\t" v > EVOUT
            return i
        case "type_identifier":
            ev_leaf((v in PRIM) ? "primitive_type" : kind, role, i, v)
            return i
        case "char_literal":
            ev_string(kind, role, i)
            return i
        case "string_literal":
            for (e = i; PK[e + 1] == 3; e++);
            if (e == i) { ev_string(kind, role, i); return i }
            ev_open("concatenated_string", role, i)
            for (k = i; k <= e; k++) if (PK[k] == 3) ev_string(kind, "", k); else ev_tok(k)
            ev_close(e)
            return e
        default:
            ev_leaf(kind, role, i, v)
            return i
        }
    }
    if (kind == "declaration") {
        c = (n in NC) ? NC[n] : 0
        if (c && !(c in NX) && RCLS[NK[c]] == 8) {
            e = ev_walk(c, role, "")
            while (PT[e + 1] == ";" && e < N) ev_tok(++e)
            return e
        }
        for (; c; c = (c in NX) ? NX[c] : 0) if (NK[c] == "storage_class_specifier" && NV[c] == "typedef") kind = "type_definition"
    }
    ids = idrole
    if (kind == "field_declaration") ids = "field_identifier"
    else if (kind == "type_definition") ids = "type_identifier"
    else if (kind in NOIDS) ids = ""
    if ((kind in ABSK) && !ev_named(n)) kind = "abstract_" kind
    print "O\t" kind "\t" role "\t" ev_line(i) > EVOUT
    end = i - 1
    k = 0
    if (kind in R1) simple = 1
    else if (kind in RCLS) cls = RCLS[kind]
    decl = kind in ISDECL
    for (c = (n in NC) ? NC[n] : 0; c; c = (c in NX) ? NX[c] : 0) {
        for (; i < NBEG[c]; i++) {
            v = PT[i]
            if (v in GAPOP) {
                switch (v) {
                case "(": depth++; if (MATCH[i] > end) end = MATCH[i]; break
                case ")": if (--depth == 0 && cls == 2) closed = 1; break
                case ";": if (depth == 1) semis++; break
                case "?": quest = 1; break
                case ":": colon = 1; break
                case "__attribute__": if ((i + 1) in MATCH) { i = MATCH[i + 1]; continue } break
                default: if (MATCH[i] > end) end = MATCH[i]
                }
            }
            ev_gap(n, kind, i)
        }
        ck = NK[c]
        k++
        if (simple) r = k == 1 ? R1[kind] : R2[kind]
        else if (cls) {
            if (kind == "type_definition" && ck == "storage_class_specifier" && NV[c] == "typedef") { ev_tok(NBEG[c]); i = NBEG[c] + 1; k--; continue }
            r = ev_role(cls, ck, k, semis, quest, colon, closed)
        } else r = ""
        e = ev_walk(c, r, (decl || r == "declarator") ? ids : "")
        if (cls == 2 && ck == "declaration") { semis = 1; depth = 1 }
        if (e > end) end = e
        if (e >= i) i = e + 1
    }
    for (; i <= end || i == NBEG[n]; i++) {
        v = PT[i]
        if (v in GAPOP) {
            if (v == "__attribute__") { if ((i + 1) in MATCH) { i = MATCH[i + 1]; if (i > end) end = i; continue } }
            else if ((i in MATCH) && MATCH[i] > end) end = MATCH[i]
        }
        ev_gap(n, kind, i)
        if (i > end) end = i
    }
    i--
    if (i < end) i = end
    if (kind in TAILK) {
        switch (kind) {
        case "field_expression": if (PT[i + 1] == "." || PT[i + 1] == "->") { ev_gap(n, kind, i + 1); ev_gap(n, kind, i + 2); i += 2 } break
        case "update_expression": if (PT[i + 1] == "++" || PT[i + 1] == "--") ev_tok(++i); break
        case "array_declarator":
        case "abstract_array_declarator":
            while (PT[i + 1] == "[" && ((i + 1) in MATCH)) { e = MATCH[i + 1]; while (i < e) ev_gap(n, kind, ++i) }
            break
        default: if ((n in NV) && i == NBEG[n]) ev_gap(n, kind, ++i)
        }
    }
    if ((kind in SEMI) && PT[i + 1] == ";" && i < N) ev_tok(++i)
    e = i > N ? N : i < 1 ? 1 : i
    print "C\t" TL[OUT[e]] > EVOUT
    return i
}
function ev_directives(    i, a, n, name) {
    for (i = 1; i <= NROW; i++) {
        n = split(ROW[i], a, "\t")
        if (a[1] == "N") {
            print "O\tpreproc_include\t\t" a[4] > EVOUT
            name = a[2]
            if (name ~ /^</) print "V\tsystem_lib_string\tpath\t" a[4] "\t" name > EVOUT
            else {
                gsub(/"/, "", name)
                print "O\tstring_literal\tpath\t" a[4] > EVOUT
                print "V\tstring_content\t\t" a[4] "\t" name > EVOUT
                print "C\t" a[4] > EVOUT
            }
            print "C\t" a[4] > EVOUT
        } else if (a[1] == "M") {
            name = a[5] ? "preproc_function_def" : "preproc_def"
            print "O\t" name "\t\t" a[4] > EVOUT
            print "V\tidentifier\tname\t" a[4] "\t" a[2] > EVOUT
            if (a[6] != "") print "V\tpreproc_arg\tvalue\t" a[4] "\t" a[6] > EVOUT
            print "C\t" a[4] > EVOUT
        } else if (a[1] == "I") {
            name = a[2] == "if" ? "preproc_if" : a[2] == "elif" ? "preproc_elif" : "preproc_ifdef"
            print "O\t" name "\t\t" a[5] "\nT\t#" a[2] > EVOUT
            print "V\tidentifier\t" (name == "preproc_ifdef" ? "name" : "condition") "\t" a[5] "\t" a[3] > EVOUT
            print "C\t" a[5] > EVOUT
        }
    }
}
function ev_unit(root, path, out,    c) {
    EVOUT = out
    print "S\t" path > EVOUT
    print "O\ttranslation_unit\t\t1" > EVOUT
    ev_directives()
    for (c = (root in NC) ? NC[root] : 0; c; c = (c in NX) ? NX[c] : 0) ev_walk(c, "", "")
    ev_close(N)
    print "E\t" (UNITLINES > 0 ? UNITLINES - 1 : 0) > EVOUT
}
function usage() {
    print "usage: gawk -f cparse.awk -- [-E|--ast|--symbols] [--tu] [-I DIR] [-D NAME[=V]] [-U NAME] [--predefine FILE] [-j N] [-o OUT] [--stats] FILE|DIR..." > "/dev/stderr"
    exit 2
}
function sq(s) { gsub(/'/, "'\\''", s); return "'" s "'" }
function collect(path,    st, d, n, i, flist, cmd, line) {
    if (stat(path, st) != 0) { print "cparse: no such file " path > "/dev/stderr"; FAILED = 1; return }
    if (st["type"] != "directory") { FILES[++NFILES] = path; SIZE[NFILES] = st["size"]; return }
    cmd = "find " sq(path) " -type f \\( -name '*.c' -o -name '*.h' \\) | LC_ALL=C sort"
    while ((cmd | getline line) > 0) { stat(line, st); FILES[++NFILES] = line; SIZE[NFILES] = st["size"] }
    if (close(cmd) != 0) { print "cparse: find failed for " path > "/dev/stderr"; FAILED = 1 }
}

function fragments(    i, n, s, name, base, seen, T, k, j) {
    for (i = 1; i <= NFILES; i++) {
        s = readfile(FILES[i])
        if (!index(s, ".inc")) continue
        n = split(s, T, "\n")
        for (k = 1; k <= n; k++) if (T[k] ~ /^[ \t]*#[ \t]*include[ \t]*"[^"]*\.inc(\.[ch])?"/) {
            name = T[k]
            sub(/^[^"]*"/, "", name)
            sub(/".*/, "", name)
            sub(/^.*\//, "", name)
            seen[name] = 1
        }
    }
    j = 0
    for (i = 1; i <= NFILES; i++) {
        base = FILES[i]
        sub(/^.*\//, "", base)
        if (base in seen) continue
        FILES[++j] = FILES[i]
        SIZE[j] = SIZE[i]
    }
    NFILES = j
}
function unitfile(path, out,    fid, i, n, t, line, last, lf, mark) {
    NP = 0
    pp_reset()
    delete OUT
    OUT[0] = 0
    LINEADJ = 0
    INCDEPTH = 0
    INCFATAL = 0
    NROW = 0
    NDIAG = 0
    EMIT = 0
    if (PREID) pp_process(PREID, 0)
    EMIT = 1
    LEXN = 0
    fid = pp_load(path, 0)
    if (!fid) { print "cparse: cannot read " path > "/dev/stderr"; FAILED = 1; return }
    UNITLINES = LEXN
    pp_process(fid, 1)
    pp_release(fid)
    n = OUT[0]
    TOKENS += n
    if (MODE == "E") {
        line = ""
        last = -1
        for (i = 1; i <= n; i++) {
            t = OUT[i]
            if (TL[t] != last || TF[t] != lf) {
                if (line != "") print line > out
                line = TT[t]
                last = TL[t]
                lf = TF[t]
            } else line = line " " TT[t]
        }
        if (line != "") print line > out
    } else {
        cc_start(n)
        t = cc_unit()
        if (MODE == "events") ev_unit(t, path, out)
        else if (MODE == "ast") cc_dump(t, 0, out)
        else for (i = 1; i <= NROW; i++) print ROW[i] > out
        NODES += NN
        PERRS += NERR
        if (NERR) BADFILES++
    }
    for (i = 1; i <= NDIAG; i++) print "D\t" DIAG[i] > DIAGOUT
}

function setup(    i, d, a, s, k, v, fid, id, lo, n) {
    lex_init()
    pp_init()
    cc_init()
    ev_init()
    BINPREC["*"] = BINPREC["/"] = BINPREC["%"] = 10
    BINPREC["+"] = BINPREC["-"] = 9
    BINPREC["<<"] = BINPREC[">>"] = 8
    BINPREC["<"] = BINPREC[">"] = BINPREC["<="] = BINPREC[">="] = 7
    BINPREC["=="] = BINPREC["!="] = 6
    BINPREC["&"] = 5; BINPREC["^"] = 4; BINPREC["|"] = 3; BINPREC["&&"] = 2; BINPREC["||"] = 1
    split("__has_include __has_include_next __has_embed __has_c_attribute __has_attribute __has_builtin __has_feature __has_extension __has_declspec_attribute __has_cpp_attribute __has_warning __is_identifier __is_target_arch __is_target_os __is_target_vendor __is_target_environment __has_constexpr_builtin __building_module", a, " ")
    for (i in a) HASOP[a[i]] = 1
    split("__LINE__ __FILE__ __COUNTER__ _Pragma", a, " ")
    for (i in a) DYNAMIC[a[i]] = 1
    ESC["n"] = 10; ESC["t"] = 9; ESC["r"] = 13; ESC["a"] = 7; ESC["b"] = 8; ESC["f"] = 12; ESC["v"] = 11; ESC["e"] = 27
    if (HASFILE != "") while ((getline s < HASFILE) > 0) { split(s, a, "\t"); HAS[a[1]] = a[2] }
    s = ""
    if (PREFILE != "") s = readfile(PREFILE)
    for (i = 1; i <= NDEF; i++) {
        d = DEFS[i]
        k = index(d, "=")
        s = s "\n#define " (k ? substr(d, 1, k - 1) " " substr(d, k + 1) : d " 1")
    }
    for (i = 1; i <= NUNDEF; i++) s = s "\n#undef " UNDEFS[i]
    if (s != "") {
        if (NDEF || NUNDEF) {
        d = WORK "/predefine"
        printf "%s\n", s > d
        close(d)
        } else d = PREFILE
        PREID = pp_load(d, 1)
        FNAME[PREID] = "<predefine>"
    }
}

function work(out) {
    setup()
    while ((getline F < WLIST) > 0) unitfile(F, out)
    close(WLIST)
    close(out)
    print TOKENS + 0, NODES + 0, PERRS + 0, BADFILES + 0, NMISS + 0 > (out ".stat")
}

BEGIN {
    MODE = "symbols"
    JOBS = 1
    for (i = 1; i < ARGC; i++) {
        a = ARGV[i]
        if (a == "-E") MODE = "E"
        else if (a == "--ast") MODE = "ast"
        else if (a == "--symbols") MODE = "symbols"
        else if (a == "--events") MODE = "events"
        else if (a == "--list") LISTPATH = ARGV[++i]
        else if (a == "--tu") TU = 1
        else if (a == "-I") INCDIR[++NINC] = ARGV[++i]
        else if (a ~ /^-I./) INCDIR[++NINC] = substr(a, 3)
        else if (a == "-D") DEFS[++NDEF] = ARGV[++i]
        else if (a ~ /^-D./) DEFS[++NDEF] = substr(a, 3)
        else if (a == "-U") UNDEFS[++NUNDEF] = ARGV[++i]
        else if (a == "--predefine") PREFILE = ARGV[++i]
        else if (a == "--has") HASFILE = ARGV[++i]
        else if (a == "-j") JOBS = ARGV[++i] + 0
        else if (a == "-o") OUTPATH = ARGV[++i]
        else if (a == "--stats") STATS = 1
        else if (a == "--worker") { WLIST = ARGV[++i]; WOUT = ARGV[++i]; WORK = ARGV[++i] }
        else if (a ~ /^-/) usage()
        else ARGS[++NARG] = a
    }
    ARGC = 1
    TUMODE = TU
    if (WLIST != "") {
        DIAGOUT = WOUT ".diag"
        printf "" > DIAGOUT
        printf "" > WOUT
        work(WOUT)
        exit FAILED
    }
    if (MODE == "events" && LISTPATH != "") {
        if (ENVIRON["LC_ALL"] != "C") { print "cparse: --list needs LC_ALL=C" > "/dev/stderr"; exit 2 }
        if (NDEF || NUNDEF) { print "cparse: --list takes --predefine, not -D/-U" > "/dev/stderr"; exit 2 }
        DIAGOUT = "/dev/null"
        setup()
        while ((e = (getline F < LISTPATH)) > 0) unitfile(F, "/dev/stdout")
        if (e < 0) { print "cparse: cannot read " LISTPATH > "/dev/stderr"; exit 1 }
        if (close("/dev/stdout") != 0) exit 1
        exit FAILED
    }
    if (!NARG) usage()
    for (i = 0; i < length(PROCINFO["argv"]); i++) if (PROCINFO["argv"][i] == "-f") { SELF = PROCINFO["argv"][i + 1]; first = i + 2; break }
    if (ENVIRON["LC_ALL"] != "C") {
        cmd = "LC_ALL=C gawk -f " sq(SELF)
        for (i = first; i < length(PROCINFO["argv"]); i++) cmd = cmd " " sq(PROCINFO["argv"][i])
        exit system(cmd)
    }
    t0 = gettimeofday()
    for (i = 1; i <= NARG; i++) collect(ARGS[i])
    fragments()
    if (!NFILES) exit 1
    cmd = "mktemp -d \"${TMPDIR:-.}/cparse.XXXXXX\""
    if ((cmd | getline WORK) <= 0) { print "cparse: mktemp failed" > "/dev/stderr"; exit 1 }
    close(cmd)
    if (JOBS < 1) JOBS = 1
    if (JOBS > 4) JOBS = 4
    if (JOBS > NFILES) JOBS = NFILES
    total = 0
    for (i = 1; i <= NFILES; i++) total += SIZE[i] + 4000
    k = 1
    sum = 0
    for (i = 1; i <= NFILES; i++) {
        chunk[i] = k
        print FILES[i] > (WORK "/list" k)
        sum += SIZE[i] + 4000
        if (sum > total * k / JOBS && k < JOBS && i < NFILES) k++
    }
    JOBS = k
    for (k = 1; k <= JOBS; k++) close(WORK "/list" k)
    self = SELF
    common = ""
    if (TU) common = common " --tu"
    if (MODE == "E") common = common " -E"
    else if (MODE == "ast") common = common " --ast"
    for (i = 1; i <= NINC; i++) common = common " -I " sq(INCDIR[i])
    for (i = 1; i <= NDEF; i++) common = common " -D " sq(DEFS[i])
    for (i = 1; i <= NUNDEF; i++) common = common " -U " sq(UNDEFS[i])
    if (PREFILE != "") common = common " --predefine " sq(PREFILE)
    if (HASFILE != "") common = common " --has " sq(HASFILE)
    for (k = 1; k <= JOBS; k++) {
        d = WORK "/w" k
        system("mkdir " sq(d))
        run[k] = "gawk -f " sq(self) " --" common " --worker " sq(WORK "/list" k) " " sq(WORK "/out" k) " " sq(d)
        printf "" | run[k]
        fflush(run[k])
    }
    rc = FAILED
    for (k = 1; k <= JOBS; k++) if (close(run[k]) != 0) rc = 1
    dest = OUTPATH != "" ? OUTPATH : "/dev/stdout"
    for (k = 1; k <= JOBS; k++) {
        f = WORK "/out" k
        while ((getline line < f) > 0) print line > dest
        close(f)
        f = WORK "/out" k ".diag"
        while ((getline line < f) > 0) { ndiag++; print line > (OUTPATH != "" ? OUTPATH ".diag" : "/dev/stderr") }
        close(f)
        f = WORK "/out" k ".stat"
        if ((getline line < f) > 0) { split(line, s, " "); for (j = 1; j <= 5; j++) S[j] += s[j] } else rc = 1
        close(f)
    }
    if (STATS) printf "files=%d jobs=%d tokens=%d nodes=%d parse_errors=%d files_with_errors=%d missing_includes=%d diagnostics=%d secs=%.2f\n", NFILES, JOBS, S[1], S[2], S[3], S[4], S[5], ndiag, gettimeofday() - t0 > "/dev/stderr"
    system("rm -rf " sq(WORK))
    exit rc
}
function pp_index(fid,    n, i, t, d, sp, st, w) {
    n = NL[fid]
    DLINE[fid][0] = 0
    DIDX[fid][0] = 0
    d = 0
    sp = 0
    for (i = 1; i <= n; i++) {
        t = LLO[fid][i]
        if (TT[t] != "#" && TT[t] != "%:") continue
        DLINE[fid][++d] = i
        DIDX[fid][i] = d
        delete JMP[t]
        if (t == LHI[fid][i]) continue
        w = TT[t + 1]
        if (w == "if" || w == "ifdef" || w == "ifndef") st[++sp] = t
        else if (sp && (w == "elif" || w == "else" || w == "elifdef" || w == "elifndef")) { JMP[st[sp]] = i; st[sp] = t }
        else if (sp && w == "endif") JMP[st[sp--]] = i
    }
    DN[fid] = d
}
