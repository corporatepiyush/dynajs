function isfn(s) { return S["Kind"][s] == "function" }
function istest(f) { return F["isTest"][f] == "true" }
function srel(f) { return substr(F["path"][f], 5) }
function has(A, k) { return k in A }
function module_index(    k, m) { for (k in M["#"]) { m = M["#"][k]; MODBY[M["cgid"][m] + 0] = m } }
function addr_index(    k, a) { if (HAVE_ADDR) return; HAVE_ADDR = 1; for (k in AT["#"]) { a = AT["#"][k]; adj_add(ADDRN, AT["Name"][a], a) } }
function in_words(w, words) { return index(" " words " ", " " w " ") && w != "" && index(w, " ") == 0 }

function q_mM1(    k, s, m, N, FP, U) {
    module_index()
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s) || !((S["ModuleID"][s] + 0) in MODBY)) continue
        m = MODBY[S["ModuleID"][s] + 0]
        N[m]++; FP[m] += S["NFnptrCalls"][s]; U[m] += S["NUnresolvedCalls"][s]
    }
    for (m in N) r4(qs(M["name"][m]), N[m], FP[m], U[m])
}

function q_mM4(    k, s, t) {
    derive_x()
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s)) continue
        t = DIRECT[s] + X1[s] + X2[s] + X3[s]
        if (t >= 8) r3(qs(S["Name"][s]), t, DIRECT[s])
    }
}

function q_mM5(    i, a, b, x, y, E, N, key, P) {
    module_index()
    for (i = 1; i <= NCALLS; i++) {
        if (CSM[i] + 0 != 0) continue
        a = CS[i]; b = CT[i]
        if (!((S["ModuleID"][a] + 0) in MODBY) || !((S["ModuleID"][b] + 0) in MODBY)) continue
        key = MODBY[S["ModuleID"][a] + 0] SUBSEP MODBY[S["ModuleID"][b] + 0]
        E[key]++; N[key] += CN[i]
    }
    for (key in E) { split(key, P, SUBSEP); r4(qs(M["name"][P[1]]), qs(M["name"][P[2]]), E[key], N[key]) }
}

function q_mM10() {}
function q_mM11() {}
function q_mM12() {}
function q_mM33() {}
function q_qQ33() {}
function q_qQ66() {}
function q_qQ68() {}

function q_mM16(    f, i, c, e, N, FS_, SEEN) {
    for (f in HCFG) for (i in HCFG[f]) {
        c = HCFG[f][i]
        if (CF["IsConfig"][c] + 0 != 1) continue
        e = CF["Expr"][c]
        N[e]++
        if (!((e, f) in SEEN)) { SEEN[e, f]; FS_[e]++ }
    }
    for (e in N) r3(qs(e), N[e], FS_[e])
}

function q_mM25(    f, i, s, j, a, N, SEEN, m) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || !(s in CALLER)) continue
            for (j in CALLER[s]) {
                a = CALLER[s][j]
                m = S["ModuleID"][a]
                if (a != s && !((s, m) in SEEN)) { SEEN[s, m]; N[s]++ }
            }
        }
    }
    for (s in N) if (N[s] > 5) r2(qs(S["Name"][s]), N[s])
}

function q_mM28(    k, m, f, i, g, s, A, W, WS) {
    for (f in HGLOBAL) {
        if (istest(f)) continue
        for (i in HGLOBAL[f]) { g = HGLOBAL[f][i]; if (G["IsConst"][g] + 0 == 0) A[G["ModuleID"][g] + 0]++ }
    }
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (isfn(s) && S["NGlobalWrite"][s] + 0 > 0) { W[S["ModuleID"][s] + 0]++; WS[S["ModuleID"][s] + 0] += S["NGlobalWrite"][s] }
        }
    }
    for (k in M["#"]) {
        m = M["cgid"][M["#"][k]] + 0
        if (A[m] + W[m] > 0) r4(qs(M["name"][M["#"][k]]), A[m] + 0, W[m] + 0, WS[m] + 0)
    }
}

function q_mM30(    s, i, a, fn, N, W, C, SEEN) {
    for (s in HALLOC) for (i in HALLOC[s]) {
        a = HALLOC[s][i]
        fn = AL["Fn"][a]
        N[fn]++
        W[fn] += index(AL["SizeExpr"][a], "sizeof") ? 1 : 0
        if (!((fn, S["Name"][s]) in SEEN)) { SEEN[fn, S["Name"][s]]; C[fn]++ }
    }
    for (fn in N) r4(qs(fn), N[fn], W[fn], C[fn])
}

function q_mM35(    f, i, s, sig, N) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (isfn(s) && S["Sloc"][s] + 0 >= 10 && S["Cyclomatic"][s] + 0 >= 3) N[S["Sloc"][s] "/" S["Cyclomatic"][s] "/" S["NParams"][s] "/" S["NCalls"][s]]++
        }
    }
    for (sig in N) if (N[sig] > 1) r2(qs(sig), N[sig])
}

function q_mM36(    f, i, s, j, a, t, N, CNT) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || S["NRestrict"][s] + 0 != 0 || !(s in HPARAM)) continue
            split("", CNT)
            for (j in HPARAM[s]) { a = HPARAM[s][j]; if (PA["IsRef"][a] + 0 == 1) CNT["" PA["Type"][a]]++ }
            for (t in CNT) if (t != "" && CNT[t] > 1) N[s] += CNT[t]
        }
    }
    for (s in N) r2(qs(S["Name"][s]), N[s])
}

function q_mM38(    f, i, s, k, d, INH, ALLN) {
    for (k in DC["#"]) ALLN[DC["Name"][DC["#"][k]]]++
    for (f in HDECL) if (F["ext"][f] == "h") for (i in HDECL[f]) INH[DC["Name"][HDECL[f][i]]]
    for (f in DEF) {
        if (F["ext"][f] != "c") continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            d = S["Name"][s]
            if (isfn(s) && S["IsStatic"][s] + 0 == 0 && S["IsInline"][s] + 0 == 0 && (d in INH)) r3(qs(d), S["FanIn"][s], ALLN[d] + 0)
        }
    }
}

function q_mM40(    f, i, s, j, N, U) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || !(s in HLOCAL)) continue
            for (j in HLOCAL[s]) { N[s]++; if (LO["HasInit"][HLOCAL[s][j]] + 0 == 0) U[s]++ }
        }
    }
    for (s in N) if (U[s] >= 3) r3(qs(S["Name"][s]), N[s], U[s])
}

function q_mM41(    s, i, n, C, FN, FF, A, B) {
    for (s in HLOCK) for (i in HLOCK[s]) {
        n = LK["Name"][HLOCK[s][i]]
        C[n]++
        if (!((n, s) in A)) { A[n, s]; FN[n]++ }
        if (!((n, S["FileID"][s]) in B)) { B[n, S["FileID"][s]]; FF[n]++ }
    }
    for (n in C) r4(qs(n), FN[n], C[n], FF[n])
}

function q_mM43(    f, i, s, N, FAN) {
    for (f in DEF) {
        if (F["ext"][f] != "h") continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (isfn(s) && S["IsStatic"][s] + 0 == 1 && S["IsInline"][s] + 0 == 1) { N[f]++; FAN[f] += S["FanIn"][s] }
        }
    }
    for (f in N) r3(qs(srel(f)), N[f], FAN[f])
}

function q_mM44(    f, i, s, m, N, MX) {
    module_index()
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || S["NReturns"][s] + 0 <= 0 || !((S["ModuleID"][s] + 0) in MODBY)) continue
            m = MODBY[S["ModuleID"][s] + 0]
            N[m]++
            if ((S["RetNull"][s] + 0 > 0) + (S["RetNeg"][s] + 0 > 0) + (S["RetZero"][s] + 0 > 0) >= 2) MX[m]++
        }
    }
    for (m in N) if (N[m] >= 8) r3(qs(M["name"][m]), N[m], MX[m] + 0)
}

function q_mM45(    f, i, nm, n, c, INH, SEEN) {
    for (f in HDECL) if (F["ext"][f] == "h") for (i in HDECL[f]) INH[DC["Name"][HDECL[f][i]]]
    for (f in HDECL) {
        if (F["ext"][f] != "c") continue
        n = length(HDECL[f])
        if (n < 3) continue
        c = 0
        split("", SEEN)
        for (i in HDECL[f]) {
            nm = DC["Name"][HDECL[f][i]]
            if ((nm in INH) && !(nm in SEEN)) { SEEN[nm]; c++ }
        }
        r3(qs(srel(f)), n, c)
    }
}

function q_mM48(    k, s, m, N) {
    module_index()
    for (k in S["#"]) {
        s = S["#"][k]
        if (S["NEpoll"][s] + S["NUring"][s] + S["NKqueue"][s] > 0 && ((S["ModuleID"][s] + 0) in MODBY)) N[MODBY[S["ModuleID"][s] + 0]]++
    }
    for (m in N) r2(qs(M["name"][m]), N[m])
}

function q_mM49(    f, i, s, j, key, N, P) {
    for (f in DEF) for (i in DEF[f]) {
        s = DEF[f][i]
        if (s in HAPI) for (j in HAPI[s]) N[f SUBSEP AP["NS"][HAPI[s][j]]]++
    }
    for (key in N) { split(key, P, SUBSEP); r3(qs(srel(P[1])), qs(P[2]), N[key]) }
}

function addr_visible(s, f,    j, a) {
    if (!(S["Name"][s] in ADDRN)) return 0
    if (S["IsStatic"][s] + 0 == 0 || index(F["ext"][f], "h") == 1) return 1
    for (j in ADDRN[S["Name"][s]]) if (AT["FileID"][ADDRN[S["Name"][s]][j]] == S["FileID"][s]) return 1
    return 0
}

function q_qQ11(    f, i, s) {
    addr_index()
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (isfn(s) && S["FanIn"][s] + 0 == 0 && S["IsPublic"][s] + 0 == 0 && S["IsTest"][s] + 0 == 0 && S["IsEntrypoint"][s] + 0 == 0 && S["IsGenerated"][s] + 0 == 0 && !addr_visible(s, f)) r2(qs(S["Name"][s]), S["Sloc"][s])
        }
    }
}

function q_qQ12(    f, i, s, j) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (S["NConcurrency"][s] + 0 <= 0 || !(s in HHAZ)) continue
            for (j in HHAZ[s]) if (HZ["Category"][HHAZ[s][j]] == "reentrancy") { r1(qs(S["Name"][s])); break }
        }
    }
}

function hazard_sum(words, needio,    f, i, s, j, h, N) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (needio && !(S["NIO"][s] + 0 > 0 || S["NStdio"][s] + 0 > 0)) continue
            if (s in HHAZ) for (j in HHAZ[s]) { h = HHAZ[s][j]; if (in_words(HZ["Pattern"][h], words)) N[s] += HZ["N"][h] }
        }
    }
    for (s in N) r2(qs(S["Name"][s]), N[s])
}
function q_qQ13() { hazard_sum("atoi atol atoll atof strtol strtoll strtoul strtoull strtod strtof strtoimax strtoumax", 1) }
function q_qQ15() { hazard_sum("printf fprintf sprintf snprintf vprintf vfprintf vsprintf vsnprintf syslog", 0) }

function q_qQ16(    f, i, s) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) { s = DEF[f][i]; if (S["NAlloc"][s] + 0 > 0 && S["NFree"][s] + 0 == 0) r2(qs(S["Name"][s]), S["NAlloc"][s]) }
    }
}

function trimws(s) { gsub(/^[ \t\r\n\f\v]+|[ \t\r\n\f\v]+$/, "", s); return s }

function q_qQ25(    k, h, N, f, i, s, nm, t, NF_) {
    for (k in HZ["#"]) { h = HZ["#"][k]; if (HZ["Category"][h] == "discard") N[HZ["Pattern"][h]] += HZ["N"][h] }
    for (k in S["#"]) { s = S["#"][k]; if (isfn(s)) NF_[S["Name"][s]]++ }
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            nm = S["Name"][s]
            if (!isfn(s) || !(nm in N) || N[nm] <= 0 || NF_[nm] != 1) continue
            t = trimws(S["ReturnType"][s])
            if (t != "" && t != "void" && t !~ / void$/) r2(qs(nm), N[nm])
        }
    }
}

function q_qQ28(    f, i, x, n, u) {
    for (f in HIMPORT) {
        n = 0; u = 0
        for (i in HIMPORT[f]) {
            x = HIMPORT[f][i]
            if (IM["Kind"][x] != "include") continue
            n++
            if (IM["IsRelative"][x] + 0 == 1) u++
        }
        if (n) r3(qs(srel(f)), u, n - u)
    }
}

function q_qQ30(    f, i, g) {
    for (f in HGLOBAL) for (i in HGLOBAL[f]) {
        g = HGLOBAL[f][i]
        if (G["IsStatic"][g] + 0 == 0 && G["IsConst"][g] + 0 == 0) r1(qs(G["Name"][g]))
    }
}

function q_qQ34(    f, i, s, g, ec, eg) {
    for (f in DEF) {
        ec = 0; eg = 0
        for (i in DEF[f]) { s = DEF[f][i]; if (isfn(s)) ec += S["NExternalCalls"][s] }
        if (f in HGLOBAL) for (i in HGLOBAL[f]) { g = HGLOBAL[f][i]; if (G["IsStatic"][g] + 0 == 0 && G["IsConst"][g] + 0 == 0) eg++ }
        if (ec > 0 || eg > 0) r3(qs(srel(f)), eg, ec)
    }
}

function q_qQ35(    f, i, s, n, A, B, NS_, NF_) {
    for (f in DEF) for (i in DEF[f]) {
        s = DEF[f][i]
        if (!isfn(s) || S["Signature"][s] "" == "" || S["IsGenerated"][s] + 0 != 0) continue
        n = S["Name"][s]
        if (!((n, S["Signature"][s]) in A)) { A[n, S["Signature"][s]]; NS_[n]++ }
        if (!((n, f) in B)) { B[n, f]; NF_[n]++ }
    }
    for (n in NS_) if (NS_[n] > 1) r3(qs(n), NS_[n], NF_[n])
}

function q_qQ37(    s, i, h) {
    for (s in HHAZ) {
        if (S["IsGenerated"][s] + 0 != 0) continue
        for (i in HHAZ[s]) {
            h = HHAZ[s][i]
            if (in_words(HZ["Pattern"][h], "system popen execve execl execlp execvp execv fork posix_spawn posix_spawnp vfork wordexp dlopen dlmopen mktemp tmpnam tempnam access")) r3(qs(S["Name"][s]), qs(HZ["Pattern"][h]), HZ["N"][h])
        }
    }
}

function q_qQ38(    f, i, s, j, x, v) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (S["IsGenerated"][s] + 0 != 0 || !(s in HSECRET)) continue
            for (j in HSECRET[s]) {
                x = HSECRET[s][j]
                v = SE["Value"][x]
                if (index(v, "/") != 1 && !index(v, "|") && !index(v, "%")) r2(qs(S["Name"][s]), SE["Line"][x])
            }
        }
    }
}

function q_qQ4(    f, i, s, j, h, libc, total) {
    for (f in DEF) {
        libc = 0; total = 0
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (s in HHAZ) for (j in HHAZ[s]) {
                h = HHAZ[s][j]
                if (HZ["Category"][h] != "alloc") continue
                total += HZ["N"][h]
                if (in_words(HZ["Pattern"][h], "malloc calloc realloc free aligned_alloc posix_memalign memalign valloc reallocarray strdup strndup")) libc += HZ["N"][h]
            }
        }
        if (libc > 0 && total - libc > 0) r3(qs(srel(f)), libc, total - libc)
    }
}

function q_qQ41(    k, s, j, a, n) {
    addr_index()
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s) || S["FanIn"][s] + 0 != 0 || S["IsTest"][s] + 0 != 0 || !(S["Name"][s] in ADDRN)) continue
        n = 0
        for (j in ADDRN[S["Name"][s]]) {
            a = ADDRN[S["Name"][s]][j]
            if (AT["HasSym"][a] == "true" && (S["IsStatic"][s] + 0 == 0 || AT["FileID"][a] == S["FileID"][s])) n++
        }
        if (n) r2(qs(S["Name"][s]), n)
    }
}

function q_qQ42(    k, s, f, i, d, n, ANY, INF) {
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s)) continue
        if (S["IsStatic"][s] + 0 == 0) ANY[S["Name"][s]]
        INF[S["Name"][s], S["FileID"][s]]
    }
    for (f in HDECL) for (i in HDECL[f]) {
        d = HDECL[f][i]
        n = DC["Name"][d]
        if (!(n in ANY) && !((n, DC["FileID"][d]) in INF)) r2(qs(n), DC["Line"][d])
    }
}

function q_qQ46(    f, i, s, j, m, b, a) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (s in HMEMOP) for (j in HMEMOP[s]) {
                m = HMEMOP[s][j]
                if (!in_words(MO["Fn"][m], "memcpy memmove strncpy strncat snprintf")) continue
                b = MO["SizeBuf"][m] ""
                a = MO["SizeArg"][m]
                if (b == "" || b == MO["DstTail"][m] "" || index(MO["Src"][m], b) || index(a, "*") || index(a, "+")) continue
                r4(qs(MO["Fn"][m]), qs(MO["Dst"][m]), qs(a), qs(S["Name"][s]))
            }
        }
    }
}

function q_qQ47(    f, i, s, j, e) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (s in HALLOC) for (j in HALLOC[s]) {
                e = AL["SizeExpr"][HALLOC[s][j]]
                if (e "" != "" && !index(e, "sizeof")) r2(qs(e), qs(S["Name"][s]))
            }
        }
    }
}

function q_qQ48(    f, i, s, n) {
    for (f in DEF) {
        if (istest(f)) continue
        n = 0
        if (f in HGLOBAL) for (i in HGLOBAL[f]) if (G["IsConst"][HGLOBAL[f][i]] + 0 == 0) n++
        for (i in DEF[f]) { s = DEF[f][i]; if (isfn(s) && S["NGlobalWrite"][s] + 0 > 0) r3(qs(S["Name"][s]), S["NGlobalWrite"][s], n) }
    }
}

function q_qQ51(    f, i, s) {
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) { s = DEF[f][i]; if (isfn(s) && S["IsVariadic"][s] + 0 == 1 && S["NVariadicFmt"][s] + 0 > 0) r2(qs(S["Name"][s]), S["NVariadicFmt"][s]) }
    }
}

function q_qQ52(    f, i, s, j, a, n, plain, withsym) {
    addr_index()
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || S["FanIn"][s] + 0 != 0 || !(S["Name"][s] in ADDRN)) continue
            n = 0; plain = 0; withsym = 0
            for (j in ADDRN[S["Name"][s]]) {
                a = ADDRN[S["Name"][s]][j]
                if (S["IsStatic"][s] + 0 != 0 && AT["FileID"][a] != S["FileID"][s]) continue
                if (AT["HasSym"][a] == "true") withsym = 1
                else if (AT["HasSym"][a] == "false") { n++; if (AT["Kind"][a] == "ref") plain++ }
            }
            if (n && !withsym) r3(qs(S["Name"][s]), n, plain)
        }
    }
}

function q_qQ55(    s, i, e) {
    for (s in HALLOC) for (i in HALLOC[s]) {
        e = AL["SizeExpr"][HALLOC[s][i]]
        if (index(e, "strlen") && !index(e, "+")) r2(qs(S["Name"][s]), qs(e))
    }
}

function q_qQ56(    s, i, h, o, c, p) {
    for (s in HHAZ) {
        o = 0; c = 0
        for (i in HHAZ[s]) {
            h = HHAZ[s][i]
            if (HZ["Category"][h] != "io" && HZ["Category"][h] != "stdio") continue
            p = HZ["Pattern"][h]
            if (in_words(p, "open openat creat fopen fdopen opendir socket accept accept4 mmap popen tmpfile")) o += HZ["N"][h]
            if (in_words(p, "close fclose closedir munmap pclose shutdown")) c += HZ["N"][h]
        }
        if (o > c) r3(qs(S["Name"][s]), o, c)
    }
}

function q_qQ62(    k, s, i, h, n) {
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s) || S["NErrno"][s] + 0 <= 0) continue
        n = 0
        if (s in HHAZ) for (i in HHAZ[s]) { h = HHAZ[s][i]; if (in_words(HZ["Category"][h], "io stdio alloc memory")) n += HZ["N"][h] }
        r3(qs(S["Name"][s]), S["NErrno"][s], n)
    }
}

function q_qQ65(    s, i, j, a, b, x, y, lo, hi, fwd, key, SEEN, AF, BF, KEYS, P) {
    for (s in HLOCK) for (i in HLOCK[s]) for (j in HLOCK[s]) {
        if (i == j) continue
        a = HLOCK[s][i]; b = HLOCK[s][j]
        x = LK["Name"][a] ""; y = LK["Name"][b] ""
        if (x == y || !(LK["Line"][a] + 0 < LK["Line"][b] + 0)) continue
        fwd = x < y
        lo = fwd ? x : y; hi = fwd ? y : x
        key = lo SUBSEP hi
        KEYS[key]
        if (!((key, s, fwd) in SEEN)) { SEEN[key, s, fwd]; if (fwd) AF[key]++; else BF[key]++ }
    }
    for (key in KEYS) if (AF[key] > 0 && BF[key] > 0) { split(key, P, SUBSEP); r4(qs(P[1]), qs(P[2]), AF[key], BF[key]) }
}

function q_qQ67(    s, i, m) {
    for (s in HMEMOP) for (i in HMEMOP[s]) {
        m = HMEMOP[s][i]
        if ((MO["Fn"][m] == "strncpy" || MO["Fn"][m] == "strncat") && index(MO["SizeArg"][m], "sizeof")) r3(qs(S["Name"][s]), qs(MO["Dst"][m]), qs(MO["SizeArg"][m]))
    }
}

function q_qQ69(    f, i, s, j, seen) {
    addr_index()
    for (f in DEF) for (i in DEF[f]) {
        s = DEF[f][i]
        if (!isfn(s) || S["IsStatic"][s] + 0 != 1 || S["FanIn"][s] + 0 != 0) continue
        seen = 0
        if (S["Name"][s] in ADDRN) {
            if (index(F["ext"][f], "h") == 1) seen = 1
            else for (j in ADDRN[S["Name"][s]]) if (AT["FileID"][ADDRN[S["Name"][s]][j]] == S["FileID"][s]) seen = 1
        }
        if (!seen) r1(qs(S["Name"][s]))
    }
}

function q_qQ7(    f, i, g) {
    for (f in HGLOBAL) {
        if (istest(f)) continue
        for (i in HGLOBAL[f]) {
            g = HGLOBAL[f][i]
            if (G["IsConst"][g] + 0 == 0 && G["IsAtomic"][g] + 0 == 0 && G["IsVolatile"][g] + 0 == 0) r2(qs(G["Name"][g]), G["PtrDepth"][g])
        }
    }
}

function q_qQ70(    f, i, s, k, D) {
    for (k in DC["#"]) D[DC["Name"][DC["#"][k]]]
    for (f in DEF) {
        if (F["ext"][f] != "c") continue
        for (i in DEF[f]) { s = DEF[f][i]; if (isfn(s) && S["IsStatic"][s] + 0 == 0 && S["IsInline"][s] + 0 == 0 && !(S["Name"][s] in D)) r2(qs(S["Name"][s]), S["FanIn"][s]) }
    }
}

function q_qQ71(    k, f, i, c, ok) {
    for (k in F["#"]) {
        f = F["#"][k]
        if (F["ext"][f] != "h" || index(F["path"][f], "src/") != 1) continue
        ok = 1
        if (f in HCFG) for (i in HCFG[f]) { c = HCFG[f][i]; if (CF["Directive"][c] == "ifndef" && CF["Line"][c] + 0 <= 12) ok = 0 }
        if (ok) r3(qs(srel(f)), (f in HIMPORT) ? length(HIMPORT[f]) : 0, (f in INCBY) ? length(INCBY[f]) : 0)
    }
}

function q_qQ73(    k, s, nm, pr, fid, i, N, SYMS, FILEPR, K1, K2, RES, n, best, bn, j, x) {
    for (k in S["#"]) {
        s = S["#"][k]
        nm = S["Name"][s]
        if (!isfn(s) || !index(nm, "_") || index(nm, "_") == 1) continue
        pr = substr(nm, 1, index(nm, "_"))
        fid = S["FileID"][s]
        if (!((fid, pr) in N)) FILEPR[fid][pr]
        N[fid, pr]++
        adj_add(SYMS, fid SUBSEP pr, s)
    }
    for (fid in FILEPR) {
        split("", K1); split("", K2); split("", x)
        n = 0
        for (pr in FILEPR[fid]) { x[++n] = pr; K1[n] = N[fid, pr]; K2[n] = pr }
        order_by(K1, -1, K2, -1, -1, RES)
        best = x[RES[1]]; bn = N[fid, best]
        if (bn < 3) continue
        for (i = 2; i <= n; i++) for (j in SYMS[fid SUBSEP x[RES[i]]]) r3(qs(S["Name"][SYMS[fid SUBSEP x[RES[i]]][j]]), qs(best), bn)
    }
}

function q_qQ74(    f, i, s, j, c, bad, TESTDEF, DEFINED) {
    for (f in DEF) for (i in DEF[f]) DEFINED[DEF[f][i]]
    for (f in DEF) if (istest(f)) for (i in DEF[f]) TESTDEF[DEF[f][i]]
    for (f in DEF) {
        if (istest(f)) continue
        for (i in DEF[f]) {
            s = DEF[f][i]
            if (!isfn(s) || S["FanIn"][s] + 0 < 3 || S["IsTest"][s] + 0 != 0) continue
            bad = 0
            if (s in CALLER) for (j in CALLER[s]) {
                c = CALLER[s][j]
                if ((c in TESTDEF) || (S["IsTest"][c] + 0 == 1 && (c in DEFINED))) bad = 1
            }
            if (!bad) r2(qs(S["Name"][s]), S["FanIn"][s])
        }
    }
}

function clone_pairs(emit,    k, s, key, i, j, a, b, n, GRP, m, CNT, DA, SEEN) {
    for (k in S["#"]) {
        s = S["#"][k]
        if (!isfn(s) || S["Sloc"][s] + 0 < 20) continue
        adj_add(GRP, S["Sloc"][s] "," S["Cyclomatic"][s] "," S["NParams"][s] "," S["NReturns"][s] "," S["NBranches"][s], s)
    }
    for (key in GRP) {
        n = length(GRP[key])
        for (i = 1; i <= n; i++) for (j = 1; j <= n; j++) {
            a = GRP[key][i]; b = GRP[key][j]
            if (!(S["ID"][a] + 0 < S["ID"][b] + 0) || S["FileID"][a] == S["FileID"][b]) continue
            if (emit) r2(qs(S["Name"][a]), qs(S["Name"][b]))
            else {
                m = S["ModuleID"][a]
                CNT[m]++
                if (!(a in SEEN)) { SEEN[a]; DA[m]++ }
            }
        }
    }
    if (!emit) for (m in CNT) row("[" CNT[m] ", " DA[m] "], " m)
}
function q_dynCloneDensity() { clone_pairs(0) }
function q_dynDivergentClones() { clone_pairs(1) }

function q_dynDeadExported(    f, i, s, k, NAMES) {
    for (k in AT["#"]) NAMES[AT["Name"][AT["#"][k]]]
    for (f in DEF) for (i in DEF[f]) {
        s = DEF[f][i]
        if (isfn(s) && S["IsStatic"][s] + 0 == 0 && S["FanIn"][s] + 0 == 0 && !(s in HADDR) && !(S["Name"][s] in NAMES)) r1(qs(S["Name"][s]))
    }
}

function q_dynGodFunctions(    k, s) {
    for (k in S["#"]) { s = S["#"][k]; if (isfn(s) && S["Sloc"][s] + 0 >= 300 && S["Cyclomatic"][s] + 0 >= 25) r3(qs(S["Name"][s]), S["Sloc"][s], S["Cyclomatic"][s]) }
}

function q_dynLazyStatic(    f, i, g) {
    for (f in HGLOBAL) for (i in HGLOBAL[f]) {
        g = HGLOBAL[f][i]
        if (G["IsConst"][g] + 0 == 0 && (G["IsStatic"][g] + 0 == 0 || G["HasInit"][g] + 0 == 0)) r1(qs(G["Name"][g]))
    }
}

function q_dynMiddleMen(    k, s) {
    for (k in S["#"]) {
        s = S["#"][k]
        if (isfn(s) && S["Sloc"][s] + 0 <= 10 && S["FanOut"][s] + 0 == 1 && S["Cyclomatic"][s] + 0 <= 2 && S["FanIn"][s] + 0 >= 2 && S["IsStatic"][s] + 0 == 0) r2(qs(S["Name"][s]), S["FanIn"][s])
    }
}
