function q_mM6(    h, k, d, i, j, x, FRONT, NEXT_, SEEN, n, md) {
    for (h in INCBY) {
        split("", SEEN); split("", FRONT)
        SEEN[h]
        FRONT[h]
        n = 0; md = 0
        for (d = 1; d <= 4; d++) {
            split("", NEXT_)
            for (x in FRONT) if (x in INCBY) for (i in INCBY[x]) {
                j = INCBY[x][i]
                if (!(j in SEEN)) { SEEN[j]; NEXT_[j]; n++; if (!md) md = d }
            }
            split("", FRONT)
            for (x in NEXT_) FRONT[x]
        }
        r3(qs(srel(h)), n, n ? md : "NULL")
    }
}

function q_qQ29(    a, i, b, j) {
    for (a in CALLEE) for (i in CALLEE[a]) {
        b = CALLEE[a][i]
        if (!(S["ID"][a] + 0 < S["ID"][b] + 0) || !(b in CALLEE)) continue
        for (j in CALLEE[b]) if (CALLEE[b][j] == a) { r2(qs(S["Name"][a]), qs(S["Name"][b])); break }
    }
}

function q_qQ31(    h, i, by, s, X, hasfn, called) {
    for (h in INCBY) {
        split("", X)
        for (i in INCBY[h]) X[INCBY[h][i]]
        by = length(X)
        hasfn = 0; called = 0
        if (h in DEF) for (i in DEF[h]) { s = DEF[h][i]; if (isfn(s)) hasfn = 1; if (s in CALLER) called = 1 }
        if (hasfn && !called) r2(qs(srel(h)), by)
    }
}

function q_qQ32(    f, i, s, j, relevant, SEEN, Q, head, tail, x, y, m, e, IB, IE, IL, DX, nd, NM, ST, st) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s)) continue
            relevant = 0
            if (s in CALLER) for (j in CALLER[s]) if (CALLER[s][j] != s) { relevant = 1; break }
            if (!relevant && (s in CALLEE)) for (j in CALLEE[s]) if (CALLEE[s][j] != s) { relevant = 1; break }
            if (!relevant) continue
            if (!(s in DX)) DX[s] = ++nd
            ST[++st] = DX[s]; NM[st] = qs(S["Name"][s])
        }
    }
    for (x in CALLER) {
        if (!(x in DX)) DX[x] = ++nd
        y = DX[x]
        IB[y] = m + 1
        for (j in CALLER[x]) { s = CALLER[x][j]; if (!(s in DX)) DX[s] = ++nd; IL[++m] = DX[s] }
        IE[y] = m
    }
    for (i = 1; i <= nd; i++) if (!(i in IB)) { IB[i] = 1; IE[i] = 0 }
    for (i = 1; i <= st; i++) {
        s = ST[i]
        SEEN[s] = i
        Q[1] = s; tail = 1
        for (head = 1; head <= tail; head++) {
            x = Q[head]
            e = IE[x]
            for (j = IB[x]; j <= e; j++) {
                y = IL[j]
                if (SEEN[y] != i) { SEEN[y] = i; Q[++tail] = y }
            }
        }
        r2(NM[i], tail - 1)
    }
}

function q_qQ36(    k, s, i, FIDS) {
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s) || S["IsStatic"][s] + 0 != 0 || S["IsGenerated"][s] + 0 != 0 || S["FanIn"][s] + 0 <= 0) continue
        split("", FIDS)
        if (s in CALLER) for (i in CALLER[s]) FIDS[S["FileID"][CALLER[s][i]]]
        if (length(FIDS) <= 1) r2(qs(S["Name"][s]), length(FIDS))
    }
}

function inc_walk(a, x, len,    i, y, e) {
    for (i in INC[x]) {
        if (NLENS == 7) return
        y = INC[x][i]
        e = x SUBSEP i
        if (e in USED) continue
        if (y == a && len + 1 >= 2 && !((len + 1) in LENS)) { LENS[len + 1]; NLENS++ }
        if (len + 1 < 8 && (y in BACK) && len + 1 + BACK[y] <= 8 && (y in INC)) {
            USED[e]
            inc_walk(a, y, len + 1)
            delete USED[e]
        }
    }
}

function q_qQ39(    a, d, x, i, y, FRONT, NEXT_, l) {
    split("", LENS)
    NLENS = 0
    for (a in INC) {
        if (NLENS == 7) break
        if (F["ext"][a] != "h" || !(a in INCBY)) continue
        split("", BACK); split("", FRONT); split("", USED)
        BACK[a] = 0; FRONT[a]
        for (d = 1; d <= 8; d++) {
            split("", NEXT_)
            for (x in FRONT) if (x in INCBY) for (i in INCBY[x]) { y = INCBY[x][i]; if (!(y in BACK)) { BACK[y] = d; NEXT_[y] } }
            split("", FRONT)
            for (x in NEXT_) FRONT[x]
        }
        for (i in INC[a]) if (INC[a][i] in BACK) { inc_walk(a, a, 0); break }
    }
    for (l = 2; l <= 8; l++) if (l in LENS) r1(l)
}

function mod_dist(a, maxd, DIST,    Q, head, tail, x, y) {
    split("", DIST); split("", Q)
    Q[1] = a; head = 1; tail = 1
    SEEND[a] = 0
    while (head <= tail) {
        x = Q[head++]
        if (SEEND[x] >= maxd || !(x in MODCALL)) continue
        for (y in MODCALL[x]) if (!(y in SEEND)) { SEEND[y] = SEEND[x] + 1; Q[++tail] = y }
    }
    for (x in SEEND) if (x != a) DIST[x] = SEEND[x]
    split("", SEEND)
}

function module_pairs(maxd,    k, l, a, b, D, d) {
    derive_modcalls()
    split("", SEEND)
    for (k in M["#"]) { a = M["#"][k]; mod_dist(a, maxd, d); for (b in d) D[a, b] = d[b] }
    for (k in M["#"]) {
        a = M["#"][k]
        if (M["cgid"][a] + 0 <= 0) continue
        for (l in M["#"]) {
            b = M["#"][l]
            if (!(M["cgid"][a] + 0 < M["cgid"][b] + 0) || !((a, b) in D) || !((b, a) in D)) continue
            if (maxd > 4) r1(qs(M["name"][a] " <-> " M["name"][b]))
            else r4(qs(M["name"][a]), qs(M["name"][b]), D[a, b], D[b, a])
        }
    }
}
function q_dynModuleCycles() { module_pairs(1000000) }
function q_qQ72() { module_pairs(4) }

function mod_count(A, m,    x, n) {
    n = 0
    if (m in A) for (x in A[m]) if (M["cgid"][x] + 0 > 0) n++
    return n
}
function q_dynInstability(    k, m) {
    derive_modcalls()
    for (k in M["#"]) {
        m = M["#"][k]
        if (M["cgid"][m] + 0 > 0) r3(qs(M["name"][m]), mod_count(MODCALLBY, m), mod_count(MODCALL, m))
    }
}

function q_dynFeatureEnvy(    i, s, key, OWN, CROSS, P, mid, n) {
    module_index()
    for (i = 1; i <= NCALLS; i++) {
        s = CS[i]
        if (!isfn(s) || S["ModuleID"][s] + 0 <= 0) continue
        if (CSM[i] + 0 == 1) OWN[s]++
        if (CSM[i] + 0 == 0) CROSS[s SUBSEP (S["ModuleID"][CT[i]] + 0)]++
    }
    for (key in CROSS) {
        split(key, P, SUBSEP)
        s = P[1]; mid = P[2] + 0; n = CROSS[key]
        if (mid > 0 && n >= 4 && n >= 2 * OWN[s] + 2 && (mid in MODBY)) r4(qs(S["Name"][s]), qs(M["name"][MODBY[mid]]), n, OWN[s] + 0)
    }
}

function by_num(i1, v1, i2, v2) { return v1 - v2 }
function q_dynHiddenCoupling(    a, b, c, i, k, m, n, nc, e, p, j, ma, nd, KEY, ORD, MD, NM, CIDX, DEG, AB, AE, AC, FILL, PF, CL, N) {
    for (c in CALLER) for (i in CALLER[c]) { b = CALLER[c][i]; if (S["ModuleID"][b] + 0 > 0) KEY[b] = S["ID"][b] + 0 }
    n = asorti(KEY, ORD, "by_num")
    m = 0
    for (k = 1; k <= n; k++) {
        a = ORD[k]
        if (length(CALLEE[a]) < 4) { AB[k] = 1; AE[k] = 0; continue }
        MD[k] = S["ModuleID"][a] + 0
        NM[k] = qs(S["Name"][a])
        AB[k] = m + 1
        for (i in CALLEE[a]) {
            c = CALLEE[a][i]
            if (!(c in CIDX)) CIDX[c] = ++nc
            c = CIDX[c]
            AC[++m] = c
            DEG[c] += 1
        }
        AE[k] = m
    }
    p = 1
    for (c = 1; c <= nc; c++) { FILL[c] = p; p += DEG[c] }
    for (k = 1; k <= n; k++) {
        e = AE[k]
        for (m = AB[k]; m <= e; m++) { c = AC[m]; CL[FILL[c]] = k; PF[m] = ++FILL[c] }
    }
    for (k = 1; k <= n; k++) {
        split("", N)
        nh = 0
        e = AE[k]
        for (m = AB[k]; m <= e; m++) {
            p = FILL[AC[m]]
            for (j = PF[m]; j < p; j++) if (++N[CL[j]] == 4) HIT[++nh] = CL[j]
        }
        ma = MD[k]
        for (i = 1; i <= nh; i++) { b = HIT[i]; if (MD[b] != ma) row("[" NM[k] ", " NM[b] ", " N[b] "]") }
    }
}

function q_dynShotgun(    s, i, FIDS) {
    for (s in CALLER) {
        split("", FIDS)
        for (i in CALLER[s]) FIDS[S["FileID"][CALLER[s][i]]]
        if (length(FIDS) >= 8) r2(qs(S["Name"][s]), length(FIDS))
    }
}

function q_dynUntrustedReach(    k, s, SEEN, Q, head, tail, i, y) {
    tail = 0
    for (k in S["#"]) { s = S["#"][k]; if (isfn(s) && S["NIO"][s] + 0 > 0) { SEEN[s]; Q[++tail] = s } }
    for (head = 1; head <= tail; head++) {
        s = Q[head]
        if (s in CALLEE) for (i in CALLEE[s]) { y = CALLEE[s][i]; if (!(y in SEEN)) { SEEN[y]; Q[++tail] = y } }
    }
    for (head = 1; head <= tail; head++) row("[" qs(S["Name"][Q[head]]) "], " S["ID"][Q[head]])
}
