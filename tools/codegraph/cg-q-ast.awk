function want(list,    n, A, i) {
    n = split(list, A, " ")
    for (i = 1; i <= n; i++) if (A[i] in AQ) return 1
    return 0
}

function save_node(id) {
    NLAB[id] = $2; NFID[id] = $3; NPRE[id] = $4 + 0; NPOST[id] = $5 + 0; NIDX[id] = $8; NLINE[id] = $9; NNAME[id] = $11; NOP[id] = $12
}
function is_lab(id, l) { return index(";" NLAB[id] ";", ";" l ";") > 0 }

function ast_open(tbl,    f, H) {
    f = csv_path(tbl)
    rd_header(f, H)
    return f
}
function ast_done(f, r) {
    if (r < 0) cg_die("cannot read " f)
    close(f)
}

function ast_load(ids,    T1, n, I, i, f, r, loops, lbody, lcond, divs, mods, ptr, cio, full, gotos, fd, a11, a12, loc, rea, acq, lab, name, c, k, WARG, WK, DESC, NEED, NEED2, LOCKC, REFW, x, a) {
    n = split(ids, I, " ")
    for (i = 1; i <= n; i++) AQ[I[i]]
    lbody = want("alloc-churn alloc-in-loop div-in-loop format-in-loop lock-in-loop syscall-in-loop modulo-in-loop")
    lcond = want("call-in-bound")
    ptr = want("pointer-chase")
    loops = lbody || lcond || ptr
    divs = want("div-in-loop")
    mods = want("modulo-in-loop")
    cio = want("A11 A12")
    full = want("fsync-without-fullfsync")
    gotos = want("goto-loop mM22")
    fd = want("fsync-without-fullfsync locale-number-parse lock-release-path qQ54 mM22")
    a11 = want("A11"); a12 = want("A12")
    loc = want("locale-number-parse")
    rea = want("qQ54")
    acq = want("lock-release-path")

    if (lbody) {
        f = ast_open("rel_LBODY@Ast@Ast")
        while ((r = (getline < f)) > 0) { sadd(LB, $1, $2); NEED[$2] }
        ast_done(f, r)
    }
    if (lcond) {
        f = ast_open("rel_LCOND@Ast@Ast")
        while ((r = (getline < f)) > 0) { sadd(LC, $1, $2); NEED[$2] }
        ast_done(f, r)
    }

    f = ast_open("node_Ast")
    while ((r = (getline < f)) > 0) {
        lab = $2
        if (!(lab in KINDS)) KINDS[lab] = lab ~ /^Ast;(Ident|Call|Binary|Assign|Member|FuncDef|Goto;Stmt|Label;Stmt)$|;Loop/
        if (!KINDS[lab]) {
        } else if (lab == "Ast;Ident") {
            if ($0 ~ /[Cc][Ll][Oo][Ee][Xx][Ee][Cc]|F_FULLFSYNC/) {
                if (cio && $3 != "" && index(tolower($11), "cloexec")) CLOEXEC[$3]
                if (full && $3 != "" && $11 == "F_FULLFSYNC") FULL[$3]
            }
        } else if (lab == "Ast;Call") {
            c = $1
            CNAME[c] = $11; CFID[c] = $3; CPRE[c] = $4 + 0; CLINE[c] = $9; CPATH[c] = $13
            if (lcond && $3 != "") sadd(CBYFID, $3, c)
        } else if (loops && index(lab, ";Loop")) {
            c = $1
            LPATH[c] = $13; LLINE[c] = $9; LFID[c] = $3; LPRE[c] = $4 + 0; LPOST[c] = $5 + 0
            if (index(lab, ";Inner")) LINNER[c]
            if ($3 != "") sadd(LBYFID, $3, c)
        } else if (lab == "Ast;Binary" || lab == "Ast;Assign") {
            if (divs && ($12 == "/" || $12 == "/=") && $3 != "") { sadd(DIVBY, $3, $1); DPRE[$1] = $4 + 0; WK[$1] }
            if (mods && ($12 == "%" || $12 == "%=") && $3 != "") { sadd(MODBYF, $3, $1); DPRE[$1] = $4 + 0; WK[$1] }
            if (lab == "Ast;Assign" && $3 != "" && (rea || (ptr && $12 == "="))) ASG[$1] = $3 " " $4 " " ($12 == "=")
        } else if (ptr && lab == "Ast;Member" && $12 == "->" && $8 == "1") {
            PM[$1]
        } else if (gotos && lab == "Ast;Goto;Stmt") {
            c = $1; GPATH[c] = $13; GFID[c] = $3; GNAME[c] = $11; GPRE[c] = $4 + 0
            if ($3 != "" && $4 + 0 >= 0) NGOTO[$3]++
        } else if (gotos && lab == "Ast;Label;Stmt") {
            if ($3 != "" && $11 != "") { sadd(LABELS, $3 SUBSEP $11, $1); TPRE[$1] = $4 + 0; TLINE[$1] = $9 }
        } else if (fd && lab == "Ast;FuncDef") {
            FDNAME[$1] = $11; FDPATH[$1] = $13; FDFID[$1] = $3
            if ($3 != "") sadd(FD, $3, $1)
        }
        if ($1 in NEED) save_node($1)
    }
    ast_done(f, r)

    for (c in CNAME) {
        name = CNAME[c]
        if (a11 && index(CPATH[c], "src/") == 1 && (name == "open" || name == "openat")) { WARG[c]; AWC[c] }
        if (a12 && index(CPATH[c], "src/") == 1 && index(CPATH[c], "src/fuzz/") != 1 && (name == "socket" || name == "accept" || name == "pipe" || name == "socketpair")) { WK[c]; SOCKC[c] }
        if (loc && name ~ "^(v?f?s?scanf)$") WARG[c]
        if (rea && name ~ "^([A-Za-z0-9_]*realloc[A-Za-z0-9_]*)$") { WARG[c]; RC[c] }
        if (acq && (name == "pthread_mutex_lock" || name == "dyn_mutex_lock")) LOCKC[c] = 1
        if (acq && (name == "pthread_mutex_unlock" || name == "dyn_mutex_unlock")) LOCKC[c] = 2
    }
    if (a11 || loc || rea) {
        f = ast_open("rel_ARG@Ast@Ast")
        while ((r = (getline < f)) > 0) if ($1 in WARG) {
            k = $1
            sadd(ARGS, k, $2); ARGI[$2] = $3; NEED2[$2]
            if (k in AWC) DESC[$2]
        }
        ast_done(f, r)
    }
    if (acq) {
        f = ast_open("rel_DOES@Ast@Ast")
        while ((r = (getline < f)) > 0) if ($2 in LOCKC) {
            if (LOCKC[$2] == 1) { ACQ[$1]; NEED2[$1] } else REL[$1]
        }
        ast_done(f, r)
    }
    x = 0
    for (c in DESC) { x = 1; break }
    for (c in WK) { x = 1; break }
    if (ptr || rea) x = 1
    if (x) {
        f = ast_open("rel_CHILD@Ast@Ast")
        for (c in ASG) PAR[c]
        for (c in WK) PAR[c]
        for (c in PM) PAR[c]
        for (c in DESC) PAR[c]
        while ((r = (getline < f)) > 0) {
            if (!($1 in PAR)) continue
            if ($1 in ASG) {
                if (!($1 in FIRST)) FIRST[$1] = $2
                if ($2 in PM) CANDP[$1] = $2
                if ($2 in RC) CANDR[$1] = $2
            }
            if ($1 in WK || $1 in PM) { sadd(KIDS, $1, $2); if ($1 in WK) NEED2[$2] }
            if ($1 in DESC) { sadd(DKIDS, $1, $2); DESC[$2]; PAR[$2]; NEED2[$2] }
        }
        ast_done(f, r)
        delete PAR
    }
    delete KINDS
    for (a in CANDP) { NEED2[FIRST[a]]; NEED2[CANDP[a]]; n = list(KIDS, CANDP[a], T1); for (i = 1; i <= n; i++) NEED2[T1[i]] }
    for (a in CANDR) { NEED2[FIRST[a]]; NEED2[CANDR[a]] }
    x = 0
    for (c in NEED2) { x = 1; break }
    if (x) {
        f = ast_open("node_Ast")
        while ((r = (getline < f)) > 0) if ($1 in NEED2) save_node($1)
        ast_done(f, r)
    }
    if (a12) for (c in SOCKC) { n = list(KIDS, c, T1); for (i = 1; i <= n; i++) if (NIDX[T1[i]] == "0") REFW[T1[i]] }
    if (rea) {
        for (a in CANDR) if (NIDX[FIRST[a]] == "0" && is_lab(FIRST[a], "Ident")) REFW[FIRST[a]]
        for (c in RC) { n = list(ARGS, c, T1); for (i = 1; i <= n; i++) if (ARGI[T1[i]] == "0" && is_lab(T1[i], "Ident")) REFW[T1[i]] }
    }
    x = 0
    for (c in REFW) { x = 1; break }
    if (x) {
        f = ast_open("rel_REFERS@Ast@Ast")
        while ((r = (getline < f)) > 0) if ($1 in REFW) sadd(REFERS, $1, $2)
        ast_done(f, r)
    }
    if (acq) {
        x = 0
        for (c in ACQ) { x = 1; break }
        if (x) {
            f = ast_open("rel_FLOW@Ast@Ast")
            while ((r = (getline < f)) > 0) sadd(FLOW, $1, $2)
            ast_done(f, r)
            f = ast_open("rel_FLOW@Ast@Exit")
            while ((r = (getline < f)) > 0) { sadd(FLOW, $1, $2); EXITS[$2] }
            ast_done(f, r)
        }
    }
}

function sadd(A, k, v) { A[k] = A[k] " " v }
function list(A, k, T) { split("", T); return (k in A) ? split(A[k], T, " ") : 0 }

function site(path, line) { SITES[path ":" line] }
function emit_sites(    k) { for (k in SITES) row(qs(k)); split("", SITES) }

function call_sites(namesre,    c) {
    split("", SITES)
    for (c in CNAME) if (index(CPATH[c], "src/") == 1 && CNAME[c] ~ namesre) site(CPATH[c], CLINE[c])
    emit_sites()
}
function q_A01() { call_sites("^(alloca|__builtin_alloca)$") }
function q_A13() { call_sites("^(localtime|gmtime|ctime|asctime|getpwnam|getpwuid|getgrnam|getgrgid|gethostbyname|gethostbyaddr|inet_ntoa|ttyname|getlogin)$") }
function q_sort_call() { call_sites("^([A-Za-z0-9_]*qsort[A-Za-z0-9_]*)$") }

function sub_has(x, prefix, exact,    i, n, T) {
    if (prefix != "" && index(NNAME[x], prefix) == 1) return 1
    if (exact != "" && NNAME[x] "" == exact) return 1
    n = list(DKIDS, x, T)
    for (i = 1; i <= n; i++) if (sub_has(T[i], prefix, exact)) return 1
    return 0
}
function no_cloexec(c) { return CFID[c] == "" || !(CFID[c] in CLOEXEC) }

function q_A11(    c, i, any, clo, n, T) {
    split("", SITES)
    for (c in AWC) {
        any = 0; clo = 0
        n = list(ARGS, c, T)
        for (i = 1; i <= n; i++) {
            if (sub_has(T[i], "O_", "")) any = 1
            if (sub_has(T[i], "", "O_CLOEXEC")) clo = 1
        }
        if (any && !clo && no_cloexec(c)) site(CPATH[c], CLINE[c])
    }
    emit_sites()
}

function q_A12(    c, i, k, bound, n, T) {
    split("", SITES)
    for (c in SOCKC) {
        bound = 0
        n = list(KIDS, c, T)
        for (i = 1; i <= n; i++) { k = T[i]; if (NIDX[k] == "0" && (k in REFERS)) bound = 1 }
        if (!bound && no_cloexec(c)) site(CPATH[c], CLINE[c])
    }
    emit_sites()
}

function match_calls(re, M,    c, nm, R) {
    split("", M)
    for (c in CNAME) {
        nm = CNAME[c]
        if (!(nm in R)) R[nm] = nm ~ re
        if (R[nm] && CFID[c] != "") sadd(M, CFID[c], c)
    }
}

function range_has(b, M,    fid, i, c, n, T) {
    fid = NFID[b]
    if (!(fid in M)) return 0
    n = split(M[fid], T, " ")
    for (i = 1; i <= n; i++) {
        c = T[i]
        if (CPRE[c] >= NPRE[b] && CPRE[c] <= NPOST[b]) return 1
    }
    return 0
}

function loop_call(B, inner, re, re2,    l, i, b, n, T, M1, M2) {
    split("", SITES)
    match_calls(re, M1)
    if (re2 != "") match_calls(re2, M2)
    for (l in B) {
        if (index(LPATH[l], "src/") != 1 || (inner && !(l in LINNER))) continue
        n = list(B, l, T)
        for (i = 1; i <= n; i++) {
            b = T[i]
            if (range_has(b, M1) && (re2 == "" || range_has(b, M2))) site(LPATH[l], LLINE[l])
        }
    }
    emit_sites()
}
function q_alloc_churn() { loop_call(LB, 0, "^([A-Za-z0-9_]*(malloc|calloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*)$", "^([A-Za-z0-9_]*free[A-Za-z0-9_]*)$") }
function q_alloc_in_loop() { loop_call(LB, 1, "^([A-Za-z0-9_]*(malloc|calloc|realloc|mallocz|strdup|strndup|_alloc)[A-Za-z0-9_]*)$", "") }
function q_format_in_loop() { loop_call(LB, 0, "^([A-Za-z0-9_]*printf)$", "") }
function q_lock_in_loop() { loop_call(LB, 0, "^([A-Za-z0-9_]*mutex_lock|[A-Za-z0-9_]*rwlock_[A-Za-z0-9_]*lock|[A-Za-z0-9_]*spin_lock|[A-Za-z0-9_]*Lock[A-Za-z0-9_]*Mutex|[A-Za-z0-9_]+_lock|atomic_fetch_[A-Za-z0-9_]+|atomic_exchange[A-Za-z0-9_]*|atomic_compare_exchange[A-Za-z0-9_]*|__atomic_fetch_[A-Za-z0-9_]+|__atomic_[A-Za-z0-9_]*exchange[A-Za-z0-9_]*|__sync_[A-Za-z0-9_]+|__c11_atomic_(fetch|exchange|compare)[A-Za-z0-9_]*)$", "") }
function q_syscall_in_loop() { loop_call(LB, 0, "^(read|write|pread|pwrite|readv|writev|send|recv|sendto|recvfrom|sendmsg|recvmsg|sendmmsg|clock_gettime|gettimeofday|time|getpid|gettid|stat|fstat|lstat|lseek|fsync|fdatasync|fcntl|ioctl|epoll_ctl|kevent|poll|select|open|openat|close|access|mmap|munmap|mprotect|getrusage|sched_yield|nanosleep|usleep|getenv|sysconf|mach_absolute_time)$", "") }

function q_call_in_bound(    l, i, b, fid, j, c, nm, n, T, m, U) {
    split("", SITES)
    for (l in LC) {
        if (index(LPATH[l], "src/") != 1) continue
        n = list(LC, l, T)
        for (i = 1; i <= n; i++) {
            b = T[i]
            fid = NFID[b]
            if (fid == "") continue
            m = list(CBYFID, fid, U)
            for (j = 1; j <= m; j++) {
                c = U[j]
                nm = CNAME[c]
                if (CPRE[c] >= NPRE[b] && CPRE[c] <= NPOST[b] && nm != "" && nm !~ "^([A-Z][A-Z0-9_]+)$" && nm != "likely" && nm != "unlikely") { site(LPATH[l], LLINE[l]); break }
            }
        }
    }
    emit_sites()
}

function div_hit(d,    i, r, n, T) {
    n = list(KIDS, d, T)
    for (i = 1; i <= n; i++) {
        r = T[i]
        if (NIDX[r] == "1" && (is_lab(r, "Ident") || is_lab(r, "Member")) && NNAME[r] !~ "^([A-Z][A-Z0-9_]+)$") return 1
    }
    return 0
}
function mod_hit(d,    i, r, n, T) {
    n = list(KIDS, d, T)
    for (i = 1; i <= n; i++) {
        r = T[i]
        if (NIDX[r] == "1" && !(is_lab(r, "NumLit") && index(" 1 2 4 8 16 32 64 128 256 512 1024 4096 ", " " NNAME[r] " ") && NNAME[r] !~ / /) && !is_lab(r, "SizeofT")) return 1
    }
    return 0
}
function arith_loop(BY, inner, hit,    l, i, b, fid, j, d, n, T, m, U) {
    split("", SITES)
    for (l in LB) {
        if (index(LPATH[l], "src/") != 1 || (inner && !(l in LINNER))) continue
        n = list(LB, l, T)
        for (i = 1; i <= n; i++) {
            b = T[i]
            fid = NFID[b]
            if (fid == "") continue
            m = list(BY, fid, U)
            for (j = 1; j <= m; j++) {
                d = U[j]
                if (DPRE[d] >= NPRE[b] && DPRE[d] <= NPOST[b] && @hit(d)) { site(LPATH[l], LLINE[l]); break }
            }
        }
    }
    emit_sites()
}
function q_div_in_loop() { arith_loop(DIVBY, 1, "div_hit") }
function q_modulo_in_loop() { arith_loop(MODBYF, 0, "mod_hit") }

function q_goto_loop(    g, i, t, key, n, T) {
    split("", SITES)
    for (g in GPATH) {
        if (index(GPATH[g], "src/") != 1 || GFID[g] == "" || GNAME[g] == "") continue
        key = GFID[g] SUBSEP GNAME[g]
        n = list(LABELS, key, T)
        for (i = 1; i <= n; i++) { t = T[i]; if (TPRE[t] < GPRE[g]) site(GPATH[g], TLINE[t]) }
    }
    emit_sites()
}

function q_mM22(    s, i, f) {
    for (s in BODY) for (i in BODY[s]) {
        f = BODY[s][i]
        if ((f in FDNAME) && S["NGotos"][s] + 0 > 3) r2(qs(S["Name"][s]), (FDFID[f] in NGOTO) ? NGOTO[FDFID[f]] : 0)
    }
}

function q_fsync_without_fullfsync(    c, N, fid, i, n, T) {
    for (c in CNAME) if ((CNAME[c] == "fsync" || CNAME[c] == "fdatasync") && CFID[c] != "") N[CFID[c]]++
    for (fid in N) {
        if (fid in FULL) continue
        n = list(FD, fid, T)
        for (i = 1; i <= n; i++) r2(qs(FDNAME[T[i]]), N[fid])
    }
}

function fmt_arg(c,    i, s, n, T) {
    n = list(ARGS, c, T)
    for (i = 1; i <= n; i++) { s = T[i]; if (is_lab(s, "StrLit") && NNAME[s] ~ "%[0-9*]*l?L?[fFeEgGaA]") return 1 }
    return 0
}
function q_locale_number_parse(    c, nm, i, N, f, n, T) {
    for (c in CNAME) {
        nm = CNAME[c]
        if (CFID[c] == "" || !(CFID[c] in FD)) continue
        if (nm == "strtod" || nm == "strtof" || nm == "strtold" || nm == "atof" || (nm ~ "^(v?f?s?scanf)$" && fmt_arg(c))) {
            n = list(FD, CFID[c], T)
            for (i = 1; i <= n; i++) N[T[i]]++
        }
    }
    for (f in N) r2(qs(FDNAME[f]), N[f])
}

function reaches_exit(a,    Q, SEEN, head, tail, x, i, y, n, T) {
    Q[1] = a; tail = 1
    for (head = 1; head <= tail; head++) {
        x = Q[head]
        n = list(FLOW, x, T)
        for (i = 1; i <= n; i++) {
            y = T[i]
            if (y in REL) continue
            if (y in EXITS) return 1
            if (!(y in SEEN)) { SEEN[y]; Q[++tail] = y }
        }
    }
    return 0
}
function q_lock_release_path(    a, i, f, OUT_, k, n, T) {
    for (a in ACQ) {
        if (NFID[a] == "" || !(NFID[a] in FD) || !reaches_exit(a)) continue
        n = list(FD, NFID[a], T)
        for (i = 1; i <= n; i++) { f = T[i]; OUT_["[" qs(FDNAME[f]) ", " qs(FDPATH[f]) ", " NLINE[a] "]"] }
    }
    for (k in OUT_) row(k)
}

function q_pointer_chase(    a, k, x, m, y, l, fid, hit, n, T, nk, U, P) {
    split("", SITES)
    for (a in CANDP) {
        split(ASG[a], P, " ")
        x = FIRST[a]; m = CANDP[a]
        if (P[3] != 1 || !(NIDX[x] == "0" && is_lab(x, "Ident")) || NNAME[x] == "") continue
        hit = 0
        nk = list(KIDS, m, U)
        for (k = 1; k <= nk; k++) { y = U[k]; if (is_lab(y, "Ident") && NNAME[y] "" == NNAME[x] "") hit = 1 }
        fid = P[1]
        if (!hit) continue
        n = list(LBYFID, fid, T)
        for (k = 1; k <= n; k++) {
            l = T[k]
            if (LPRE[l] < P[2] + 0 && LPOST[l] >= P[2] + 0 && index(LPATH[l], "src/") == 1) site(LPATH[l], LLINE[l])
        }
    }
    emit_sites()
}

function q_qQ54(    a, k, x, c, y, dx, dy, N, f, na, A, nx, X, ny, Y, nf, F_, P) {
    for (a in CANDR) {
        split(ASG[a], P, " ")
        nf = list(FD, P[1], F_)
        x = FIRST[a]; c = CANDR[a]
        if (!nf || !(NIDX[x] == "0" && is_lab(x, "Ident") && (x in REFERS)) || NIDX[c] != "1") continue
        na = list(ARGS, c, A)
        for (k = 1; k <= na; k++) {
            y = A[k]
            if (!(ARGI[y] == "0" && is_lab(y, "Ident") && (y in REFERS))) continue
            nx = list(REFERS, x, X); ny = list(REFERS, y, Y)
            for (dx = 1; dx <= nx; dx++) for (dy = 1; dy <= ny; dy++) if (X[dx] == Y[dy]) for (f = 1; f <= nf; f++) N[F_[f]]++
        }
    }
    for (f in N) r2(qs(FDNAME[f]), N[f])
}
