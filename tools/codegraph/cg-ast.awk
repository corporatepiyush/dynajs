function q(s) { gsub(/"/, "\"\"", s); return "\"" s "\"" }
function clean(s) { gsub(/[\n\r\t]/, " ", s); return s }
function nid() { return ++NID + BASE }
function m(name, row) {
    if (!(name in MF)) { MF[name] = ODIR "/m." name; MN[name] = 0 }
    MN[name]++
    print row > MF[name]
}
function fact(row) { print row > OUTF }
function lab(k,    n, a, i, s) {
    if (k in L) return L[k]
    n = split(k, a, "_"); s = ""
    for (i = 1; i <= n; i++) s = s toupper(substr(a[i], 1, 1)) substr(a[i], 2)
    if (s !~ /^[A-Za-z][A-Za-z0-9]*$/) s = "Other"
    return L[k] = s
}
function trim(s) { sub(/^[ \t]+/, "", s); sub(/[ \t]+$/, "", s); return s }
function squeeze(s) { gsub(/[ \t]+/, " ", s); return trim(s) }
function firstident(s) { return match(s, /[A-Za-z_][A-Za-z0-9_]*/) ? substr(s, RSTART, RLENGTH) : "" }
function pathtail(s,    t) {
    t = s
    if (match(t, /(\.|->)[A-Za-z_][A-Za-z0-9_]*$/)) { t = substr(t, RSTART); sub(/^(\.|->)/, "", t); return t }
    return ""
}
function isfree(n) { return n == "free" || (length(n) > 4 && tolower(substr(n, length(n) - 3)) == "free") }
function isalloc(n,    lo) {
    if (n in ALC) return ALC[n]
    if (n in LALLOC) return ALC[n] = 1
    lo = tolower(n)
    return ALC[n] = ((length(lo) > 5 && lo ~ /alloc$/) || (length(lo) > 4 && lo ~ /free$/) || (length(lo) > 6 && lo ~ /(strdup|memdup)$/)) ? 1 : 0
}
function isev(n) { return n ~ /^(epoll_|io_uring_)/ || (n in EVW) || (n in EVC) || n == "kqueue" || n == "EV_SET" }
function lockshape(name,    n, i, c, w, words, nw, start, hard, acq, rel, va, vr, r) {
    if (name in LSC) return LSC[name]
    if (tolower(name) !~ /lock|acquire|release|mutex|mtx|spin|sem|futex|lck/) return LSC[name] = 0
    nw = 0; start = 1; n = length(name)
    for (i = 1; i <= n; i++) {
        c = substr(name, i, 1)
        if (c == "_") { if (i > start && nw < 12) words[++nw] = tolower(substr(name, start, i - start)); start = i + 1 }
        else if (c ~ /[A-Z]/ && i > 1 && substr(name, i - 1, 1) ~ /[a-z]/) { if (i > start && nw < 12) words[++nw] = tolower(substr(name, start, i - start)); start = i }
    }
    if (n + 1 > start && nw < 12) words[++nw] = tolower(substr(name, start))
    hard = acq = rel = va = vr = 0
    for (i = 1; i <= nw; i++) {
        w = words[i]
        if (!(w in LW)) continue
        if (LW[w] == 1) { if (w == "acquire") va = 1; else { acq = 1; hard = 1 } }
        else if (LW[w] == 2) { if (w == "release") vr = 1; else { rel = 1; hard = 1 } }
        else hard = 1
    }
    if (!hard) r = (name ~ /^(flock|lockf|flockfile|ftrylockfile)$/) ? 1 : (name == "funlockfile") ? 2 : 0
    else if (rel || vr) r = 2
    else if (nw > 1 && words[1] == "sem" && words[nw] ~ /^(wait|trywait|timedwait)$/) r = 1
    else if (nw > 1 && words[1] == "sem" && words[nw] == "post") r = 2
    else r = (acq || va) ? 1 : 3
    return LSC[name] = r
}
function lockarg(a) {
    a = trim(a)
    while (a ~ /^[&( ]/) a = substr(a, 2)
    while (a ~ /[) ]$/ && gsub(/\(/, "(", a) < gsub(/\)/, ")", a)) a = substr(a, 1, length(a) - 1)
    if (firstident(a) == "") return ""
    gsub(/ /, "", a)
    return a
}
function mcalls(s, fnlike,    out, w) {
    if (!fnlike && s ~ /^[ \t]*[A-Za-z_][A-Za-z0-9_]*[ \t]*$/) return trim(s)
    out = ""
    while (match(s, /[A-Za-z_][A-Za-z0-9_]*[ \t]*\(/)) {
        w = substr(s, RSTART, RLENGTH - 1); sub(/[ \t]+$/, "", w)
        s = substr(s, RSTART + RLENGTH)
        if (!(w in KW) && index(" " out " ", " " w " ") == 0) out = out (out == "" ? "" : " ") w
    }
    return out
}
function declare(name, id) { NL++; LN[NL] = name; LPREV[NL] = (name in CUR) ? CUR[name] : ""; CUR[name] = id }
function unwind(mark) { while (NL > mark) { if (LPREV[NL] == "") delete CUR[LN[NL]]; else CUR[LN[NL]] = LPREV[NL]; NL-- } }
function sloc(row) { if (INBODY && row > LASTROW) { SLOC++; LASTROW = row } }
function text(s, istok,    j, cur, piece, r) {
    for (j = 1; j <= NCAP; j++) {
        if (istok && CAPA[j] && D == CAPD[j]) {
            if (s == "(" || s == ")") continue
            if (s == ",") { CAPN[j]++; CAPT[j, CAPN[j]] = ""; continue }
        }
        cur = CAPT[j, CAPN[j]]
        if (length(cur) >= 200) continue
        if (istok && s == ",") piece = ", "
        else if (istok && (K[D] in BINK) && s !~ /^[()]$/) piece = " " s " "
        else if (cur ~ /[A-Za-z0-9_]$/ && s ~ /^[A-Za-z0-9_]/) piece = " " s
        else piece = s
        CAPT[j, CAPN[j]] = cur piece
    }
    if (DECLD > 0 && s ~ /^[A-Za-z_]/ && length(TT[DECLD]) < 160) {
        r = (D == DECLD) ? (istok ? "" : LEAFROLE) : ROLE[DECLD + 1]
        if (r != "declarator" && r != "body" && r != "value" && r != "default_value")
            TT[DECLD] = TT[DECLD] (TT[DECLD] == "" ? "" : " ") s
    }
}
function attach(ep, id) {
    if (ep <= 0) { m("rel_AST@File@Ast", FILENO "," id); return }
    NC++
    print ID[ep] "," id > OUTC
    if (K[ep] in ISLOOP) {
        if (CROLE == "body") m("rel_LBODY@Ast@Ast", ID[ep] "," id)
        else if (CROLE == "condition") { m("rel_LCOND@Ast@Ast", ID[ep] "," id); if (STN[ep]) SCOND[STN[ep]] = 1 }
    } else if (K[ep] == "argument_list" && K[EP[ep]] == "call_expression") {
        m("rel_ARG@Ast@Ast", ID[EP[ep]] "," id "," NCH[ep] - 1)
        CROLE = "arg"
    }
}
function declname(name, id, row,    lv, k, ptr, arr, init, isfn, t) {
    lv = D; ptr = arr = init = 0; isfn = (K[D] == "function_declarator")
    while (lv > 0) {
        k = K[lv]
        if (k == "pointer_declarator") ptr++
        else if (k == "array_declarator") arr++
        else if (k == "init_declarator") init = 1
        else if (k != "function_declarator" && k != "parenthesized_declarator" && k != "attributed_declarator") break
        lv--
    }
    k = K[lv]
    if (k == "function_definition") {
        if (isfn && lv == FNDEPTH && FNAME == "") { FNAME = name; FDECLD = D; for (; ptr > 0; ptr--) TT[lv] = TT[lv] " *" }
    } else if (k == "declaration") {
        t = TT[lv]
        if (isfn) { if (!FN) fact("P\t" FILENO "\t" name "\t" row + 1 "\t" (t ~ /(^| )static( |$)/)) }
        else if (FN) {
            NLOCALS++
            m("node_Local", nid() ",Local," CURFID "," row + 1 "," q(name) "," (t ~ /(^| )const( |$)/) "," init "," NLOCALS - 1)
            m("rel_HAS@Symbol@Local", CURFID "," NID + BASE)
            declare(name, id)
        } else if (lv <= 1 || K[lv - 1] !~ /^(function_definition|compound_statement)$/) {
            fact("G\t" FILENO "\t" name "\t" row + 1 "\t" (t ~ /(^| )static( |$)/) "\t" (t ~ /(^| )extern( |$)/) "\t" (t ~ /(^| )const( |$)/) "\t" (t ~ /(^| )volatile( |$)/) "\t" (t ~ /(^| )_Atomic( |$)/) "\t" ptr "\t" arr "\t" init)
            GDECL[name] = id
        }
    } else if (k == "parameter_declaration") {
        if (FN && !INBODY && FDECLD > 0 && lv == FDECLD + 2) {
            for (k = ptr; k > 0; k--) TT[lv] = TT[lv] " *"
            PNAMED[lv] = 1
            m("node_Param", nid() ",Param," CURFID "," NPAR++ "," q(name) ",true," q(clean(TT[lv])) ",0," ((ptr + arr) > 0))
            m("rel_HAS@Symbol@Param", CURFID "," NID + BASE)
            declare(name, id)
        }
    } else if (k == "type_definition") fact("T\t" FILENO "\ttypedef\t" name "\t" row + 1)
}
function use(name, id, ep, row,    amp, w, lv, r) {
    if (name == "errno" && FN) C_errno++
    amp = (K[ep] == "pointer_expression" && OP[ep] == "&")
    w = 0; lv = ep; r = CROLE
    while (lv > 0 && (K[lv] == "field_expression" || K[lv] == "subscript_expression") && r == "argument") { r = ROLE[lv]; lv = EP[lv] }
    if (lv > 0 && ((K[lv] == "assignment_expression" && r == "left") || K[lv] == "update_expression")) w = 1
    if ((name in CUR) && CUR[name] != "") { m("rel_REFERS@Ast@Ast", id "," CUR[name] "," (amp ? "a" : (w && lv == ep) ? "w" : "r")); return }
    if (name in GDECL) m("rel_REFERS@Ast@Ast", id "," GDECL[name] "," (amp ? "a" : (w && lv == ep) ? "w" : "r"))
    if (w && FN) fact("W\t" CURFID "\t" name)
    if (!(K[ep] in PPK)) fact("A\t" FILENO "\t" CURFID + 0 "\t" name "\t" row + 1 "\t" amp)
}
function heur(name, d, line,    n, i, at, dst, src, sz, sb, op, dt, ls, nm) {
    n = ARGN[d]; at = ""
    for (i = 1; i <= n; i++) at = at (i > 1 ? ", " : "") ARGT[d, i]
    at = clean(at)
    if (name in MEMOP) {
        dst = src = sz = ""
        if (name == "memset") { dst = ARGT[d, 1]; if (n > 2) sz = ARGT[d, 3] }
        else if (name == "snprintf" || name == "sprintf") { dst = ARGT[d, 1]; if (n > 1) sz = ARGT[d, 2]; if (n > 2) src = ARGT[d, 3] }
        else { dst = ARGT[d, 1]; if (n > 1) src = ARGT[d, 2]; if (n > 2) sz = ARGT[d, 3] }
        if (n < 1) dst = ""
        sb = ""; op = trim(sz)
        if (op ~ /^sizeof/) {
            op = trim(substr(op, 7))
            if (op ~ /^\(/) { op = substr(op, 2); sub(/\)$/, "", op); op = trim(op); if (op ~ /(struct|union|enum) /) op = "" }
            sb = firstident(op)
        } else if (op != "" && op !~ /^[-0-9]/) sb = firstident(op)
        dt = pathtail(dst); if (dt == "") dt = dst
        m("node_Memop", nid() ",Memop," CURFID "," FILENO "," q(name) "," q(clean(substr(dst, 1, 120))) "," q(clean(substr(src, 1, 120))) "," q(clean(substr(sz, 1, 120))) "," q(clean(substr(sb, 1, 80))) "," q(clean(substr(dt, 1, 80))) "," line)
        m("rel_HAS@Symbol@Memop", CURFID "," NID + BASE)
        C_memcpy++
    }
    if (isalloc(name) && !isfree(name)) {
        m("node_Alloc", nid() ",Alloc," CURFID "," FILENO "," q(name) "," q(substr(squeeze(at), 1, 150)) "," line)
        m("rel_HAS@Symbol@Alloc", CURFID "," NID + BASE)
    }
    ls = lockshape(name)
    if (ls == 1 || ls == 2) {
        if ((name == "flock" || name == "lockf") && (index(at, "LOCK_UN") || index(at, "F_ULOCK"))) ls = 2
        if (ls == 1) C_lacq++; else C_lrel++
        if (n > 0) {
            nm = lockarg(ARGT[d, 1])
            if (nm != "") { m("node_Lock", nid() ",Lock," CURFID "," FILENO "," q(clean(substr(nm, 1, 80))) "," line); m("rel_HAS@Symbol@Lock", CURFID "," NID + BASE) }
        }
    }
    if (isev(name)) { if (name ~ /^epoll_/) C_epoll++; else if (name ~ /^io_uring_/) C_uring++; else C_kq++ }
    if ((name in NSF) && APIROWS < 12) {
        m("node_ApiUse", nid() ",ApiUse," CURFID "," FILENO "," q(NSF[name]) "," q(name) "," line)
        m("rel_HAS@Symbol@ApiUse", CURFID "," NID + BASE); APIROWS++
    }
    if (FVARIADIC && (name in PRINTF)) C_varfmt++
}
function reg(d, kind, role, par,    n) {
    n = ++NST; SK[n] = kind; SID[n] = ID[d]; SROLE[n] = role; SNC[n] = 0; SCOND[n] = 0; SNAME[n] = ""; SOP[n] = ""
    if (par) SC[par, ++SNC[par]] = n
    STN[d] = n
}
function sok(pk, role) {
    if (pk in ISLOOP) return role == "body"
    if (pk == "if_statement") return role == "consequence" || role == "alternative"
    return 1
}
function flow(a, b, when) {
    if (b == "") return
    if (b == "X") m("rel_FLOW@Ast@Exit", SID[a] "," EXITID "," when)
    else m("rel_FLOW@Ast@Ast", SID[a] "," SID[b] "," when)
}
function chain(n, nxt, brk, cnt,    i, e) {
    e = nxt
    for (i = SNC[n]; i >= 1; i--) e = cfg(SC[n, i], e, brk, cnt)
    return e
}
function cfg(n, nxt, brk, cnt,    k, e, b, i, c, t, f, hasdef, body) {
    k = SK[n]
    if (k == "compound_statement" || (k in CONTK)) return chain(n, nxt, brk, cnt)
    if (k == "if_statement") {
        t = nxt; f = nxt
        for (i = 1; i <= SNC[n]; i++) { c = SC[n, i]; if (SROLE[c] == "alternative") f = cfg(c, nxt, brk, cnt); else t = cfg(c, nxt, brk, cnt) }
        flow(n, t, "true"); flow(n, f, "false")
        return n
    }
    if (k == "while_statement" || k == "for_statement") {
        b = n
        for (i = 1; i <= SNC[n]; i++) b = cfg(SC[n, i], n, nxt, n)
        flow(n, b, "true")
        if (k == "while_statement" || SCOND[n]) flow(n, nxt, "false")
        return n
    }
    if (k == "do_statement") {
        b = n
        for (i = 1; i <= SNC[n]; i++) b = cfg(SC[n, i], n, nxt, n)
        flow(n, b, "true"); flow(n, nxt, "false")
        return b
    }
    if (k == "switch_statement") {
        hasdef = 0
        if (SNC[n] > 0) {
            body = SC[n, 1]; e = nxt
            for (i = SNC[body]; i >= 1; i--) {
                c = SC[body, i]; e = cfg(c, e, nxt, cnt)
                if (SK[c] == "case_statement") { flow(n, c, "case"); if (SOP[c] == "default") hasdef = 1 }
            }
        }
        if (!hasdef) flow(n, nxt, "default")
        return n
    }
    if (k == "case_statement") { e = chain(n, nxt, brk, cnt); flow(n, e, ""); return n }
    if (k == "labeled_statement") { LBL[SNAME[n]] = n; e = chain(n, nxt, brk, cnt); flow(n, e, ""); return n }
    if (k == "return_statement") { flow(n, "X", ""); return n }
    if (k == "break_statement") { flow(n, brk, ""); return n }
    if (k == "continue_statement") { flow(n, cnt, ""); return n }
    if (k == "goto_statement") { GT[++NGT] = n; return n }
    flow(n, nxt, "")
    return n
}
function buildcfg(    e, i) {
    EXITID = nid()
    m("node_Exit", EXITID ",Exit," CURFID)
    NGT = 0; delete LBL
    e = cfg(SBODY, "X", "", "")
    if (e != "X" && e != "") m("rel_ENTRY@Symbol@Ast", CURFID "," SID[e])
    else m("rel_ENTRY@Symbol@Exit", CURFID "," EXITID)
    for (i = 1; i <= NGT; i++) if (SNAME[GT[i]] in LBL) flow(GT[i], LBL[SNAME[GT[i]]], "")
}
function emit(id, k, xl, fid, pre, post, dep, role, i, row, col, name, op) {
    if (name != "") {
        if (length(name) > 4096) name = substr(name, 1, 4096)
        name = (name ~ /[\n\r\t"]/) ? q(clean(name)) : "\"" name "\""
    }
    if (op != "") op = q(op)
    NN++
    print id ",Ast;" ((k in L) ? L[k] : lab(k)) xl "," fid "," pre "," post "," dep "," role "," i "," row + 1 "," col "," name "," op "," ((k in PATHK) ? QPATH : "") > OUTN
}
function opennode(kind, role, srow, scol, erow,    ep) {
    D++; K[D] = kind
    ep = D - 1; while (ep > 0 && EL[ep]) ep--
    EP[D] = ep
    if (role == "" && D > 1 && EL[D - 1]) role = ROLE[D - 1]
    ROLE[D] = role
    if (kind == "parenthesized_expression") { EL[D] = 1; ID[D] = ID[ep]; return }
    EL[D] = 0
    ID[D] = ++NID + BASE; PREV[D] = ++PRE; DEP[D] = (ep > 0 ? DEP[ep] + 1 : 0); IDX[D] = NCH[ep]++; NCH[D] = 0
    ROWV[D] = srow; COLV[D] = scol; ERV[D] = erow; NAME[D] = ""; OP[D] = ""; XL[D] = ""
    CROLE = role; attach(ep, ID[D]); ROLE[D] = role = CROLE
    if (INBODY && srow > LASTROW) { SLOC++; LASTROW = srow }
    if (kind == "function_definition" && !FN) {
        FN = 1; FNDEPTH = D; CURFID = nid(); FNAME = ""; PSIG = ""; FALLBACK = ""; FDECLD = 0; NPAR = 0; FVARIADIC = 0; SLOC = 0; INBODY = 0; APIROWS = 0; NLOCALS = 0
        C_cyc = C_nbr = C_loops = C_switch = C_gotos = C_labels = C_ret = C_rnull = C_rneg = C_rzero = C_errno = C_calls = C_fnptr = C_restrict = C_varfmt = C_epoll = C_uring = C_kq = C_lacq = C_lrel = C_memcpy = 0
        NST = 0; SBODY = 0
        SMARK[D] = NL
    }
    FIDV[D] = CURFID
    if (kind in DECLK) { PDECL[D] = DECLD; DECLD = D; TT[D] = ""; PNAMED[D] = 0; PABS[D] = 0 }
    else if (DECLD > 0 && D == DECLD + 1 && index(kind, "abstract_") == 1) PABS[DECLD] = 1
    if (kind in ISSTMT) { PSTMT[D] = CURSTMT; CURSTMT = ID[D]; XL[D] = ";Stmt" }
    STN[D] = 0
    if (FN && ((kind in ISSTMT) || (kind in CONTK))) {
        if (D == FNDEPTH + 1 && role == "body") { reg(D, kind, role, 0); SBODY = STN[D] }
        else if (STN[ep] && sok(K[ep], role)) reg(D, kind, role, STN[ep])
    }
    if (kind == "compound_statement" || kind == "for_statement") {
        SMARK[D] = NL
        if (FN && D == FNDEPTH + 1 && role == "body") { INBODY = 1; LASTROW = srow - 1; sloc(srow) }
    }
    if (kind in ISLOOP) {
        if (FN) { C_loops++; C_cyc++ }
        if (NLS > 0) HASIN[LS[NLS]] = 1
        LS[++NLS] = D; HASIN[D] = 0
    } else if (FN) {
        if (kind == "if_statement") { C_cyc++; C_nbr++ }
        else if (kind == "switch_statement") C_switch++
        else if (kind == "goto_statement") C_gotos++
        else if (kind == "labeled_statement") C_labels++
        else if (kind == "return_statement") C_ret++
        else if (kind == "null" && K[ep] == "return_statement") C_rnull++
        else if (kind == "conditional_expression") C_cyc++
        else if (kind == "variadic_parameter" && !INBODY && FDECLD > 0 && D == FDECLD + 2) {
            FVARIADIC = 1
            m("node_Param", nid() ",Param," CURFID "," NPAR ",,false,...,1,0"); m("rel_HAS@Symbol@Param", CURFID "," NID + BASE)
        }
    }
    if (kind == "argument_list" && K[ep] == "call_expression") { NCAP++; CAPD[NCAP] = D; CAPA[NCAP] = 1; CAPN[NCAP] = 1; CAPT[NCAP, 1] = "" }
    else if (role == "condition" && (K[ep] == "preproc_if" || K[ep] == "preproc_elif")) { NCAP++; CAPD[NCAP] = D; CAPA[NCAP] = 0; CAPN[NCAP] = 1; CAPT[NCAP, 1] = "" }
    else if (role == "type" && K[ep] == "sizeof_expression") SZT[ep] = 1
    else if (role == "body" && (K[ep] in TAGK)) HASBODY[ep] = 1
}
function closenode(kind,    ep, name, line, n, i, v, lo, x) {
    if (K[D] != kind) { DESYNC++; if (D > 0) D--; return }
    if (EL[D]) { D--; return }
    ep = EP[D]
    if (INBODY && ERV[D] > LASTROW) { SLOC++; LASTROW = ERV[D] }
    if (NCAP > 0 && CAPD[NCAP] == D) {
        if (CAPA[NCAP]) { n = CAPN[NCAP]; if (n == 1 && CAPT[NCAP, 1] == "") n = 0; ARGN[ep] = n; for (i = 1; i <= n; i++) ARGT[ep, i] = CAPT[NCAP, i] }
        else CFGX[ep] = CAPT[NCAP, 1]
        NCAP--
    }
    if (!(kind in SPECIAL)) {
    } else if (kind == "call_expression") {
        name = CALLEE[D]; line = ROWV[D] + 1; NAME[D] = name
        if (FN) { C_calls++; if (name == "" || CALLFP[D]) C_fnptr++ }
        if (CURSTMT != "") m("rel_DOES@Ast@Ast", CURSTMT "," ID[D])
        if (name != "" && !CALLFP[D]) {
            fact("C\t" FILENO "\t" CURFID + 0 "\t" name "\t" line "\t" ID[D] "\t" (K[ep] == "expression_statement"))
            if (FN) heur(name, D, line)
        }
        delete CALLEE[D]; delete CALLFP[D]; ARGN[D] = 0
    } else if (kind in ISLOOP) {
        XL[D] = XL[D] ";Loop" (HASIN[D] ? "" : ";Inner"); NLS--
    } else if (kind == "case_statement") {
        if (FN && OP[D] == "case") { C_cyc++; C_nbr++ }
    } else if (kind == "binary_expression") {
        if (FN && (OP[D] == "&&" || OP[D] == "||")) C_cyc++
    } else if (kind == "string_literal") {
        v = NAME[D]
        if (ROLE[D] == "path" && K[ep] == "preproc_include") { INC[ep] = v; INCREL[ep] = 1 }
        else if (FN && length(v) >= 12 && index(v, " ") == 0) {
            lo = tolower(v)
            if (lo ~ /passw|secret|api_key|apikey|token|credential|private_key|auth_key|access_key/) {
                m("node_Secret", nid() ",Secret," CURFID ",true," FILENO "," q(clean(substr(v, 1, 200))) "," ROWV[D] + 1); m("rel_HAS@Symbol@Secret", CURFID "," NID + BASE)
            }
        }
    } else if (kind == "sizeof_expression") {
        if (SZT[D]) { K[D] = "sizeof_type"; SZT[D] = 0 }
    } else if (kind == "type_qualifier") {
        if (FN && !INBODY && OP[D] ~ /^(restrict|__restrict|__restrict__)$/) C_restrict++
        NAME[D] = OP[D]; OP[D] = ""
    } else if (kind == "storage_class_specifier") {
        if (FN && D == FNDEPTH + 1) { if (OP[D] == "static") F_static = 1; else if (OP[D] ~ /inline/) F_inline = 1 }
        NAME[D] = OP[D]; OP[D] = ""
    } else if (kind == "parameter_declaration") {
        if (FN && !INBODY && FDECLD > 0 && D == FDECLD + 2 && !PNAMED[D] && PABS[D]) TT[D] = TT[D] " *"
        if (FN && !INBODY && FDECLD > 0 && D == FDECLD + 2) PSIG = PSIG (PSIG == "" ? "" : ", ") TT[D]
        if (FN && !INBODY && FDECLD > 0 && D == FDECLD + 2 && !PNAMED[D] && TT[D] != "void") {
            m("node_Param", nid() ",Param," CURFID "," NPAR++ ",,false," q(clean(TT[D])) ",0,0"); m("rel_HAS@Symbol@Param", CURFID "," NID + BASE)
        }
    } else if (kind == "preproc_include") {
        if (INC[D] != "") fact("I\t" FILENO "\t" clean(INC[D]) "\t" INCREL[D] + 0 "\t" ROWV[D] + 1)
        INC[D] = ""; INCREL[D] = 0
    } else if (kind == "preproc_def" || kind == "preproc_function_def") {
        if (MNAME[D] != "") fact("M\t" FILENO "\t" MNAME[D] "\t" ROWV[D] + 1 "\t" (kind == "preproc_function_def") "\t" mcalls(MBODY[D], kind == "preproc_function_def"))
        NAME[D] = MNAME[D]; MNAME[D] = ""; MBODY[D] = ""
    } else if (kind in CFGK) {
        v = OP[D]; sub(/^#[ \t]*/, "", v); x = clean(substr(trim(CFGX[D]), 1, 160))
        m("node_Cfg", nid() ",Cfg," FILENO "," q(v) "," q(x) "," ROWV[D] + 1 "," ((x ~ /CONFIG_|HAVE_|USE_/) ? 1 : 0)); m("rel_HAS@File@Cfg", FILENO "," NID + BASE)
        CFGX[D] = ""; NAME[D] = x; OP[D] = v
    } else if (kind in TAGK) {
        if (HASBODY[D] && TAGNAME[D] != "") { v = kind; sub(/_specifier$/, "", v); fact("T\t" FILENO "\t" v "\t" TAGNAME[D] "\t" ROWV[D] + 1) }
        NAME[D] = TAGNAME[D]; HASBODY[D] = 0; TAGNAME[D] = ""
    }
    if (STN[D]) { if (kind == "goto_statement" || kind == "labeled_statement") SNAME[STN[D]] = NAME[D]; else if (kind == "case_statement") SOP[STN[D]] = OP[D] }
    if (kind == "compound_statement" || kind == "for_statement") unwind(SMARK[D])
    if (kind in ISSTMT) CURSTMT = PSTMT[D]
    if (kind in DECLK) DECLD = PDECL[D]
    if (FN && D == FNDEPTH) {
        if (FNAME == "") FNAME = (FALLBACK != "") ? FALLBACK : "(anon)"
        NAME[D] = FNAME
        if (FNAME != "") {
            fact("S\t" CURFID "\t" FNAME "\t" FILENO "\t" ROWV[D] + 1 "\t" ERV[D] + 1 "\t" SLOC "\t" F_static + 0 "\t" F_inline + 0 "\t" FVARIADIC "\t" NPAR "\t" C_cyc + 1 "\t" C_nbr "\t" C_loops "\t" C_switch "\t" C_gotos "\t" C_labels "\t" C_ret "\t" C_rnull "\t" C_rneg "\t" C_rzero "\t" C_errno "\t" C_calls "\t" C_fnptr "\t" C_restrict "\t" C_varfmt "\t" C_epoll "\t" C_uring "\t" C_kq "\t" C_lacq "\t" C_lrel "\t" C_memcpy "\t" NLOCALS "\t" clean(TT[D]) "\t" clean(TT[D] " " FNAME "(" PSIG ")"))
            m("rel_BODY@Symbol@Ast", CURFID "," ID[D])
            if (SBODY) buildcfg()
        }
        unwind(SMARK[D]); FN = 0; INBODY = 0; FDECLD = 0; F_static = F_inline = 0
        emit(ID[D], K[D], XL[D], FIDV[D], PREV[D], PRE, DEP[D], ROLE[D], IDX[D], ROWV[D], COLV[D], NAME[D], OP[D])
        CURFID = ""; D--
        return
    }
    emit(ID[D], K[D], XL[D], FIDV[D], PREV[D], PRE, DEP[D], ROLE[D], IDX[D], ROWV[D], COLV[D], NAME[D], OP[D])
    D--
}
function leaf(kind, role, srow, scol, erow, txt,    ep, id, pk, name, i) {
    ep = D; while (ep > 0 && EL[ep]) ep--
    if (role == "" && D > 0 && EL[D]) role = ROLE[D]
    id = ++NID + BASE; ++PRE; i = NCH[ep]++
    CROLE = role; attach(ep, id); role = CROLE
    if (INBODY) { if (srow > LASTROW) { SLOC++; LASTROW = srow }; if (erow > LASTROW && erow > srow) { SLOC++; LASTROW = erow } }
    pk = K[ep]; name = ""
    if (kind == "identifier") {
        if (FN && !INBODY && FALLBACK == "") FALLBACK = txt
        name = txt
        if (role == "declarator") declname(txt, id, srow)
        else if (role == "function" && pk == "call_expression") {
            CALLEE[ep] = txt
            if ((txt in CUR) && CUR[txt] != "") { CALLFP[ep] = 1; m("rel_REFERS@Ast@Ast", id "," CUR[txt] ",r") }
        } else if (role == "name" && (pk == "preproc_def" || pk == "preproc_function_def")) MNAME[ep] = txt
        else if (role == "name" && pk == "preproc_ifdef") CFGX[ep] = txt
        else if (pk == "parameter_list" && FN && !INBODY && FDECLD > 0 && ep == FDECLD + 1) {
            m("node_Param", nid() ",Param," CURFID "," NPAR++ "," q(txt) ",true,,0,0"); m("rel_HAS@Symbol@Param", CURFID "," NID + BASE)
            declare(txt, id)
        } else if (pk != "enumerator" && pk != "preproc_params") {
            if (pk == "return_statement" && (txt == "NULL" || txt == "nullptr")) C_rnull++
            if (role == "condition" && (pk == "preproc_if" || pk == "preproc_elif")) CFGX[ep] = txt
            if (role == "path" && pk == "preproc_include") { INC[ep] = txt; INCREL[ep] = 0 }
            use(txt, id, ep, srow)
        }
    } else if (kind == "number_literal") {
        name = txt
        if (FN) {
            if (pk == "return_statement") { if (txt == "0") C_rzero++; else if (txt ~ /^-[0-9]+$/) C_rneg++ }
            else if (pk == "unary_expression" && OP[ep] == "-" && K[EP[ep]] == "return_statement" && txt ~ /^[0-9]+$/) C_rneg++
        }
        if (role == "condition" && (pk == "preproc_if" || pk == "preproc_elif")) CFGX[ep] = txt
    } else if (kind == "string_content" || kind == "escape_sequence" || kind == "character") {
        if (length(NAME[ep]) < 4096) NAME[ep] = substr(NAME[ep] txt, 1, 4096)
        name = txt
    } else if (kind == "field_identifier") {
        name = txt; if (pk == "field_expression") NAME[ep] = txt
    } else if (kind == "statement_identifier") {
        name = txt; if (pk == "goto_statement" || pk == "labeled_statement") NAME[ep] = txt
    } else if (kind == "type_identifier") {
        name = txt
        if (role == "name" && (pk in TAGK)) TAGNAME[ep] = txt
        else if (role == "declarator") declname(txt, id, srow)
    } else if (kind == "primitive_type") name = txt
    else if (kind == "null") { name = txt; if (pk == "return_statement" && FN) C_rnull++ }
    else if (kind == "system_lib_string") { name = txt; if (pk == "preproc_include") { INC[ep] = substr(txt, 2, length(txt) - 2); INCREL[ep] = 0 } }
    else if (kind == "preproc_arg") { if (pk == "preproc_def" || pk == "preproc_function_def") MBODY[ep] = txt; name = substr(txt, 1, 200) }
    else if (kind == "preproc_directive") name = txt
    LEAFROLE = role
    if (NCAP || (DECLD > 0 && (D == DECLD || ROLE[DECLD + 1] != "body"))) text(txt, 0)
    emit(id, kind, "", CURFID, PRE, PRE, (ep > 0 ? DEP[ep] + 1 : 0), role, i, srow, scol, name, "")
}
function startfile() {
    NSRC++
    if (!(NSRC in LFILE)) { DESYNC++; return }
    FILENO = LFILE[NSRC]; QPATH = q(LPATH[NSRC]); PRE = 0; D = 0; NCH[0] = 0; NL = 0; NCAP = 0; NLS = 0; FN = 0; CURFID = ""; CURSTMT = ""; DECLD = 0; INBODY = 0; MAXROW = 0
    delete GDECL; delete CUR
}
function endfile() {
    if (D != 0) DESYNC++
    NEND++
    fact("F\t" FILENO "\t" MAXROW)
}
BEGIN {
    FS = "\t"
    OUTN = ODIR "/node_Ast.csv"; OUTC = ODIR "/rel_CHILD@Ast@Ast.csv"; OUTF = ODIR "/facts.tsv"
    printf "" > OUTN; printf "" > OUTC; printf "" > OUTF
    split("call_expression for_statement while_statement do_statement case_statement binary_expression string_literal sizeof_expression type_qualifier storage_class_specifier parameter_declaration preproc_include preproc_def preproc_function_def preproc_if preproc_ifdef preproc_elif preproc_else preproc_elifdef struct_specifier union_specifier enum_specifier", a, " "); for (i in a) SPECIAL[a[i]] = 1
    while ((getline line < DATA) > 0) {
        split(line, a, "\t")
        if (a[1] == "ns") NSF[a[2]] = a[3]; else if (a[1] == "evwait") EVW[a[2]] = 1; else if (a[1] == "evcreate") EVC[a[2]] = 1
        else if (a[1] == "lalloc") LALLOC[a[2]] = 1; else if (a[1] == "printf") PRINTF[a[2]] = 1
    }
    close(DATA)
    n = 0
    while ((getline line < LIST) > 0) { i = index(line, "\t"); n++; LFILE[n] = substr(line, 1, i - 1); LPATH[n] = substr(line, i + 1) }
    close(LIST); NLIST = n
    split("function_definition FuncDef call_expression Call identifier Ident field_expression Member assignment_expression Assign number_literal NumLit string_literal StrLit char_literal CharLit for_statement For while_statement While do_statement Do goto_statement Goto labeled_statement Label if_statement If switch_statement Switch case_statement Case return_statement Return break_statement Break continue_statement Continue compound_statement Block expression_statement ExprStmt declaration VarDecl parameter_declaration ParamDecl field_declaration FieldDecl binary_expression Binary unary_expression Unary update_expression Update pointer_expression Pointer subscript_expression Index conditional_expression Ternary cast_expression Cast type_identifier TypeId field_identifier FieldId primitive_type PrimType sizeof_expression Sizeof sizeof_type SizeofT translation_unit Unit statement_identifier StmtId ERROR Error", a, " ")
    for (i = 1; (i + 1) in a; i += 2) L[a[i]] = a[i + 1]
    split("for_statement while_statement do_statement", a, " "); for (i in a) ISLOOP[a[i]] = 1
    split("binary_expression assignment_expression unary_expression update_expression pointer_expression field_expression case_statement type_qualifier storage_class_specifier preproc_if preproc_ifdef preproc_elif preproc_else preproc_elifdef", a, " "); for (i in a) OPK[a[i]] = 1
    split("binary_expression assignment_expression conditional_expression", a, " "); for (i in a) BINK[a[i]] = 1
    split("preproc_if preproc_ifdef preproc_elif preproc_else preproc_elifdef", a, " "); for (i in a) CFGK[a[i]] = 1
    split("else_clause preproc_if preproc_ifdef preproc_elif preproc_else preproc_elifdef", a, " "); for (i in a) CONTK[a[i]] = 1
    split("preproc_if preproc_ifdef preproc_elif preproc_elifdef preproc_defined preproc_undef preproc_call", a, " "); for (i in a) PPK[a[i]] = 1
    split("struct_specifier union_specifier enum_specifier", a, " "); for (i in a) TAGK[a[i]] = 1
    split("declaration parameter_declaration function_definition field_declaration type_definition", a, " "); for (i in a) DECLK[a[i]] = 1
    split("declaration expression_statement if_statement for_statement while_statement do_statement switch_statement case_statement return_statement break_statement continue_statement goto_statement labeled_statement compound_statement", a, " "); for (i in a) ISSTMT[a[i]] = 1
    split("function_definition call_expression for_statement while_statement do_statement goto_statement labeled_statement", a, " "); for (i in a) PATHK[a[i]] = 1
    split("memcpy memmove strcpy strncpy strcat strncat memset sprintf snprintf", a, " "); for (i in a) MEMOP[a[i]] = 1
    split("if while for switch sizeof return defined do", a, " "); for (i in a) KW[a[i]] = 1
    split("lock trylock rdlock wrlock tryrdlock trywrlock timedlock timedrdlock timedwrlock spinlock acquire", a, " "); for (i in a) LW[a[i]] = 1
    split("unlock release", a, " "); for (i in a) LW[a[i]] = 2
    split("mutex mtx rwlock spin sem semaphore futex lck locked unlocked", a, " "); for (i in a) LW[a[i]] = 3
}
$1 == "T" {
    t = $2
    if (D > 0 && !EL[D] && (K[D] in OPK) && OP[D] == "") OP[D] = t
    if (NCAP || (DECLD > 0 && (D == DECLD || ROLE[DECLD + 1] != "body"))) text(t, 1)
    next
}
$1 == "V" { r = $4 - 1; if (r > MAXROW) MAXROW = r; leaf($2, $3, r, 0, r, $5); next }
$1 == "O" { r = $4 - 1; if (r > MAXROW) MAXROW = r; opennode($2, $3, r, 0, r); next }
$1 == "C" { if (D > 0) { r = $2 - 1; if (r > MAXROW) MAXROW = r; if (!EL[D]) ERV[D] = r; closenode(K[D]) } else DESYNC++; next }
$1 == "S" { startfile(); next }
$1 == "E" { if ($2 - 0 > MAXROW) MAXROW = $2 + 0; endfile(); next }
{ DESYNC++ }
END {
    print "node_Ast\t" NN + 0 "\nrel_CHILD@Ast@Ast\t" NC + 0 > (ODIR "/n.counts")
    for (name in MN) print name "\t" MN[name] > (ODIR "/n.counts")
    if (NSRC != NLIST || NEND != NLIST || DESYNC > 0) { printf "cg-ast: parse stream mismatch (sources=%d closed=%d expected=%d desync=%d)\n", NSRC, NEND, NLIST, DESYNC > "/dev/stderr"; exit 3 }
}
