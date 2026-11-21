@load "time"
@load "filefuncs"

function cg_die(msg) { print "cg-query: " msg > "/dev/stderr"; CG_FAILED = 1; exit 1 }

function csv_path(name,    f, st) {
    f = CG_IN "/" name ".csv"
    return stat(f, st) < 0 ? "/dev/null" : f
}

function rd_header(f, H,    r, i, h) {
    split("", H)
    if (f == "/dev/null") return
    r = (getline < f)
    if (r <= 0) cg_die("cannot read " f)
    for (i = 1; i <= NF; i++) { h = $i; sub(/:[^:]*$/, "", h); if (h != "") H[h] = i; if ($i == ":START_ID") H["s"] = i; if ($i == ":END_ID") H["t"] = i }
}

function rd_node(tbl, cols, T,    f, H, r, n, C, nc, i, K, N, id) {
    f = csv_path("node_" tbl)
    rd_header(f, H)
    nc = split(cols, C, " ")
    for (i = 1; i <= nc; i++) {
        if (f != "/dev/null" && !(C[i] in H)) cg_die("no column " C[i] " in " f)
        K[i] = H[C[i]]
        T[C[i]][""] = ""
        delete T[C[i]][""]
    }
    n = 0
    T["#"][0] = ""
    delete T["#"][0]
    while ((r = (getline < f)) > 0) {
        id = $1
        T["#"][++n] = id
        for (i = 1; i <= nc; i++) T[C[i]][id] = $(K[i])
    }
    if (r < 0) cg_die("cannot read " f)
    close(f)
}

function adj_add(A, k, v) { if (k in A) A[k][length(A[k]) + 1] = v; else A[k][1] = v }

function rel_file(alias) {
    if (!(alias in RELF)) cg_die("unknown relation " alias)
    return csv_path("rel_" RELF[alias])
}

function rd_rel(alias, A, rev,    f, H, r) {
    f = rel_file(alias)
    rd_header(f, H)
    while ((r = (getline < f)) > 0) {
        if (rev) adj_add(A, $2, $1)
        else adj_add(A, $1, $2)
    }
    if (r < 0) cg_die("cannot read " f)
    close(f)
}

function rd_callp(    f, H, r, n, cn, cs, cm) {
    f = rel_file("calls")
    rd_header(f, H)
    cn = H["n"]; cs = H["ns"]; cm = H["sameModule"]
    n = 0
    while ((r = (getline < f)) > 0) {
        n++
        CS[n] = $1; CT[n] = $2; CN[n] = $cn; CNS[n] = $cs; CSM[n] = $cm
    }
    if (r < 0) cg_die("cannot read " f)
    close(f)
    NCALLS = n
}

function load_needs(ids,    I, n, i, k, N, nn, tok, t, c, j, C, nc, WANT, tbl, cols, s) {
    n = split(ids, I, " ")
    for (i = 1; i <= n; i++) {
        if (!(I[i] in QNEED)) cg_die("unknown query " I[i])
        nn = split(QNEED[I[i]], N, " ")
        for (j = 1; j <= nn; j++) {
            tok = N[j]
            if (index(tok, ":")) {
                t = substr(tok, 1, index(tok, ":") - 1)
                nc = split(substr(tok, index(tok, ":") + 1), C, ",")
                for (k = 1; k <= nc; k++) WANT[t][C[k]]
            } else WREL[tok]
        }
    }
    for (tbl in WANT) {
        cols = ""
        for (c in WANT[tbl]) cols = cols " " c
        load_table(tbl, cols)
    }
    for (s in WREL) load_rel(s)
}

function load_table(t, cols) {
    if (t == "Symbol") rd_node(t, cols, S)
    else if (t == "File") rd_node(t, cols, F)
    else if (t == "Module") rd_node(t, cols, M)
    else if (t == "Global") rd_node(t, cols, G)
    else if (t == "Hazard") rd_node(t, cols, HZ)
    else if (t == "Decl") rd_node(t, cols, DC)
    else if (t == "Import") rd_node(t, cols, IM)
    else if (t == "AddrTaken") rd_node(t, cols, AT)
    else if (t == "Alloc") rd_node(t, cols, AL)
    else if (t == "ApiUse") rd_node(t, cols, AP)
    else if (t == "Local") rd_node(t, cols, LO)
    else if (t == "Lock") rd_node(t, cols, LK)
    else if (t == "Memop") rd_node(t, cols, MO)
    else if (t == "Param") rd_node(t, cols, PA)
    else if (t == "Secret") rd_node(t, cols, SE)
    else if (t == "Cfg") rd_node(t, cols, CF)
    else cg_die("unknown table " t)
}

function load_rel(s) {
    if (s == "callp") rd_callp()
    else if (s == "calls") rd_rel(s, CALLEE, 0)
    else if (s == "<calls") rd_rel("calls", CALLER, 1)
    else if (s == "def") rd_rel(s, DEF, 0)
    else if (s == "inc") rd_rel(s, INC, 0)
    else if (s == "<inc") rd_rel("inc", INCBY, 1)
    else if (s == "hGlobal") rd_rel(s, HGLOBAL, 0)
    else if (s == "hDecl") rd_rel(s, HDECL, 0)
    else if (s == "hImport") rd_rel(s, HIMPORT, 0)
    else if (s == "hCfg") rd_rel(s, HCFG, 0)
    else if (s == "hHazard") rd_rel(s, HHAZ, 0)
    else if (s == "hAddr") rd_rel(s, HADDR, 0)
    else if (s == "hAlloc") rd_rel(s, HALLOC, 0)
    else if (s == "hApi") rd_rel(s, HAPI, 0)
    else if (s == "hLocal") rd_rel(s, HLOCAL, 0)
    else if (s == "hLock") rd_rel(s, HLOCK, 0)
    else if (s == "hMemop") rd_rel(s, HMEMOP, 0)
    else if (s == "hParam") rd_rel(s, HPARAM, 0)
    else if (s == "hSecret") rd_rel(s, HSECRET, 0)
    else if (s == "body") rd_rel(s, BODY, 0)
    else if (s != "ast") cg_die("unknown relation " s)
}

function qs(s) { gsub(/"/, "\\\"", s); return "\"" s "\"" }
function row(s) {
    if (!NROWS++) print QHDR > QOUT
    print s > QOUT
}
function r1(a) { row("[" a "]") }
function r2(a, b) { row("[" a ", " b "]") }
function r3(a, b, c) { row("[" a ", " b ", " c "]") }
function r4(a, b, c, d) { row("[" a ", " b ", " c ", " d "]") }

function cmpv(a, b) { return a < b ? -1 : a > b ? 1 : 0 }
function ob_cmp(i1, v1, i2, v2,    r) {
    r = cmpv(OB1[i1], OB1[i2]) * OBD1
    if (!r) r = cmpv(OB2[i1], OB2[i2]) * OBD2
    if (!r) r = cmpv(i1 + 0, i2 + 0)
    return r
}
function order_by(K1, d1, K2, d2, limit, RES,    i, n, T) {
    split("", OB1); split("", OB2)
    for (i in K1) { OB1[i] = K1[i]; OB2[i] = (i in K2) ? K2[i] : 0 }
    OBD1 = d1; OBD2 = d2
    split("", RES)
    n = asorti(OB1, T, "ob_cmp")
    if (limit >= 0 && n > limit) n = limit
    for (i = 1; i <= n; i++) RES[i] = T[i]
    return n
}

function derive_modcalls(    i, s, t, a, b, k, m) {
    if (HAVE_MOD) return
    HAVE_MOD = 1
    for (k in M["#"]) { m = M["#"][k]; MODBY[M["cgid"][m] + 0] = m }
    for (s in CALLEE) {
        if (!((S["ModuleID"][s] + 0) in MODBY)) continue
        a = MODBY[S["ModuleID"][s] + 0]
        for (k in CALLEE[s]) {
            t = CALLEE[s][k]
            if (!((S["ModuleID"][t] + 0) in MODBY)) continue
            b = MODBY[S["ModuleID"][t] + 0]
            if (a != b) { MODCALL[a][b]; MODCALLBY[b][a] }
        }
    }
}

function derive_x(    k, i, s, h) {
    for (k in S["#"]) {
        s = S["#"][k]
        DIRECT[s] = 0
        if (s in HHAZ) for (i in HHAZ[s]) {
            h = HHAZ[s][i]
            if (HZ["Category"][h] == "alloc" && HZ["Pattern"][h] != "free" && tolower(HZ["Pattern"][h]) !~ /free$/) DIRECT[s] += HZ["N"][h]
        }
        X1[s] = 0; X2[s] = 0; X3[s] = 0
    }
    for (i = 1; i <= NCALLS; i++) X1[CS[i]] += CNS[i] * DIRECT[CT[i]]
    for (i = 1; i <= NCALLS; i++) X2[CS[i]] += CNS[i] * X1[CT[i]]
    for (i = 1; i <= NCALLS; i++) X3[CS[i]] += CNS[i] * X2[CT[i]]
}

function cg_register(    f, l, r, P, n) {
    f = CG_QUERIES
    while ((r = (getline l < f)) > 0) {
        n = split(l, P, "\t")
        if (P[1] != "query") { QGROUP[P[1]] = P[2]; QNEED[P[1]] = P[3]; QORDER[++NQ] = P[1] }
    }
    if (r < 0) cg_die("cannot read " f)
    close(f)
}

function cg_worker(    ids, I, n, i, id, fn, t0, hdr) {
    CG_IN = ENVIRON["CG_IN"]; CG_OUT = ENVIRON["CG_OUT"]; CG_STAT = ENVIRON["CG_STAT"]; CG_QUERIES = ENVIRON["CG_QUERIES"]
    ids = ENVIRON["CG_IDS"]
    RELF["calls"] = "CALLS@Symbol@Symbol"; RELF["def"] = "DEFINES@File@Symbol"; RELF["inc"] = "INCLUDES@File@File"
    RELF["hGlobal"] = "HAS@File@Global"; RELF["hDecl"] = "HAS@File@Decl"; RELF["hImport"] = "HAS@File@Import"; RELF["hCfg"] = "HAS@File@Cfg"
    RELF["hHazard"] = "HAS@Symbol@Hazard"; RELF["hAddr"] = "HAS@Symbol@AddrTaken"; RELF["hAlloc"] = "HAS@Symbol@Alloc"
    RELF["hApi"] = "HAS@Symbol@ApiUse"; RELF["hLocal"] = "HAS@Symbol@Local"; RELF["hLock"] = "HAS@Symbol@Lock"
    RELF["hMemop"] = "HAS@Symbol@Memop"; RELF["hParam"] = "HAS@Symbol@Param"; RELF["hSecret"] = "HAS@Symbol@Secret"
    RELF["body"] = "BODY@Symbol@Ast"
    cg_register()
    print "@pid\t" PROCINFO["pid"] > CG_STAT
    fflush(CG_STAT)
    n = split(ids, I, " ")
    t0 = gettimeofday()
    load_needs(ids)
    if ("ast" in WREL) ast_load(ids)
    print "@load\t0\t0\t" int((gettimeofday() - t0) * 1000) > CG_STAT
    fflush(CG_STAT)
    for (i = 1; i <= n; i++) {
        id = I[i]
        fn = "q_" id
        gsub(/-/, "_", fn)
        if (!(fn in FUNCTAB)) cg_die("no function for query " id)
        QOUT = CG_OUT "/" id ".out"
        QHDR = id == "dynCloneDensity" ? "k, m" : id == "dynUntrustedReach" ? "k, id" : "k"
        NROWS = 0
        printf "" > QOUT
        t0 = gettimeofday()
        @fn()
        if (close(QOUT) != 0) cg_die("cannot write " QOUT)
        print id "\t0\t" NROWS "\t" int((gettimeofday() - t0) * 1000) > CG_STAT
        fflush(CG_STAT)
    }
    if (close(CG_STAT) != 0) cg_die("cannot write " CG_STAT)
}

function cg_watch(    base, limit, U, n, i, u, left, f, st, l, pid) {
    base = ENVIRON["CG_WATCH"]; limit = ENVIRON["CG_TIMEOUT"] + 0
    n = split(ENVIRON["CG_UNITS"], U, " ")
    left = n
    while (left > 0) {
        for (i = 1; i <= n; i++) {
            u = U[i]
            if (u == "") continue
            f = base u ".stat"
            if (stat(base u ".rc", st) != 0) {
                if (stat(f, st) != 0 || systime() - st["mtime"] <= limit) continue
                pid = ""
                while ((getline l < f) > 0) if (index(l, "@pid\t") == 1) pid = substr(l, 6)
                close(f)
                if (pid !~ /^[0-9]+$/) continue
                print limit > (base u ".timeout")
                close(base u ".timeout")
                system("kill -9 " pid " 2> /dev/null")
            }
            U[i] = ""
            left--
        }
        if (left) sleep(0.1)
    }
}

BEGIN {
    if (ENVIRON["CG_WATCH"] != "") { cg_watch(); exit 0 }
    if (ENVIRON["CG_IDS"] != "") { cg_worker(); exit 0 }
}
