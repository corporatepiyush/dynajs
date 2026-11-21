function q(s) { gsub(/"/, "\"\"", s); return "\"" s "\"" }
function m(name, row) { print name "\t" row }
function nid() { return ++NID }
function zeros(n,    s) { s = ""; while (n-- > 0) s = s ",0"; return s }
function dirof(p,    d) { d = p; if (!sub(/\/[^\/]*$/, "", d)) d = "."; return d }
function normpath(p,    n, parts, i, o, k, lead) {
    lead = (substr(p, 1, 1) == "/") ? "/" : ""
    n = split(p, parts, "/"); k = 0
    for (i = 1; i <= n; i++) {
        if (parts[i] == "" || parts[i] == ".") continue
        if (parts[i] == ".." && k > 0 && o[k] != "..") { k--; continue }
        o[++k] = parts[i]
    }
    p = lead
    for (i = 1; i <= k; i++) p = p (i > 1 ? "/" : "") o[i]
    return p
}
function moduleof(rel,    n, a, lim, i, s) {
    n = split(rel, a, "/")
    if (n <= 1) return "(root)"
    lim = (a[1] ~ /^(src|lib|source|internal|pkg|app)$/) ? 3 : 2
    if (lim > n - 1) lim = n - 1
    s = a[1]
    for (i = 2; i <= lim; i++) s = s "/" a[i]
    return s
}
function istest(rel,    n, a, i, b) {
    n = split(tolower(rel), a, "/")
    for (i = 1; i <= n; i++) if (a[i] in TESTSEG) return 1
    b = rel; sub(/^.*\//, "", b)
    return (b ~ /^(test_|t_)/ || b ~ /_test\.[ch]$/) ? 1 : 0
}
function addfile(no, path, rel,    mn) {
    fpath[no] = path; fileid[path] = no; if (no > NFILE) NFILE = no
    fext[no] = path; sub(/^.*\./, "", fext[no])
    ftest[no] = istest(rel)
    mn = moduleof(rel)
    if (!(mn in modid)) { modid[mn] = ++NMOD; modname[NMOD] = mn }
    fmod[no] = modid[mn]
    froot[no] = substr(path, 1, length(path) - length(rel))
}
function reach(from,    st, n, f, i, k, a) {
    if (from in rdone) return
    rdone[from] = 1; n = 0; st[++n] = from
    while (n > 0) {
        f = st[n--]; k = split(incadj[f], a, " ")
        for (i = 1; i <= k; i++) if (!((from, a[i]) in R)) { R[from, a[i]] = 1; st[++n] = a[i] }
    }
}
function includes(from, to) { reach(from); return ((from, to) in R) }
function pickbydecl(name, f, c, n,    d, nd, i, x, pick, df) {
    nd = split(declfiles[name], d, " "); pick = 0
    for (i = 1; i <= nd; i++) {
        df = d[i]
        if (df != f && !includes(f, df)) continue
        for (x = 1; x <= n; x++) {
            if (sstat[c[x]] || (sfile[c[x]] != df && !includes(sfile[c[x]], df))) continue
            if (pick && pick != c[x]) return 0
            pick = c[x]
        }
    }
    return pick
}
function pick(name, f,    key, c, n, x, ext, extn, extmod, extmodn, inc, mid) {
    key = name SUBSEP f
    if (key in PK) return PK[key]
    if (!(name in byname)) return PK[key] = 0
    n = split(byname[name], c, " ")
    for (x = 1; x <= n; x++) if (sfile[c[x]] == f) return PK[key] = c[x]
    ext = extn = extmod = extmodn = inc = 0; mid = fmod[f]
    for (x = 1; x <= n; x++) {
        if (sstat[c[x]]) { if (!inc && includes(f, sfile[c[x]])) inc = c[x]; continue }
        if (extn == 0) ext = c[x]
        extn++
        if (fmod[sfile[c[x]]] == mid) { if (extmodn == 0) extmod = c[x]; extmodn++ }
    }
    if (inc) return PK[key] = inc
    if (extn == 1) return PK[key] = ext
    if (extmodn == 1) return PK[key] = extmod
    if (extn > 1) return PK[key] = pickbydecl(name, f, c, n)
    return PK[key] = 0
}
function isext(name,    i) {
    if (name in LIBC) return 1
    for (i = 1; i <= NBP; i++) if (index(name, BP[i]) == 1) return 1
    return (name ~ /^(v|_mm|sv)[a-z0-9]*_[a-z0-9_]+$/) ? 1 : 0
}
function allocmatch(n,    lo) { lo = tolower(n); return ((length(lo) > 5 && lo ~ /alloc$/) || (length(lo) > 4 && lo ~ /free$/) || (length(lo) > 6 && lo ~ /(strdup|memdup)$/)) }
function hz(caller, name, cat, pri,    k) {
    k = caller SUBSEP name
    if (!(k in hzn)) { hzkeys[++NHZ] = k; hzp[k] = pri; hzc[k] = cat }
    else if (pri < hzp[k]) { hzp[k] = pri; hzc[k] = cat }
    hzn[k]++
}
function edge(a, t, line,    k) {
    k = a SUBSEP t
    if (!(k in en)) { pairs[++NPAIR] = k; en[k] = 0; ens[k] = 0 }
    en[k]++
    if (!((k, line) in eseen)) { eseen[k, line] = 1; ens[k]++ }
}
function expand(caller, f, mname, line, depth,    a, n, i, w, t) {
    n = split(mcalls[mname], a, " ")
    for (i = 1; i <= n; i++) {
        w = a[i]
        t = pick(w, f)
        if (t) { edge(caller, t, line); if (allocmatch(w)) hz(caller, w, "alloc", 3) }
        else if ((w in mcalls) && depth < 4 && w != mname) expand(caller, f, w, line, depth + 1)
        if (w in HZ) hz(caller, w, HZ[w], 1)
    }
}
BEGIN {
    FS = "\t"
    while ((getline line < DATA) > 0) {
        split(line, arr, "\t")
        if (arr[1] == "hz") HZ[arr[2]] = arr[3]; else if (arr[1] == "libc") LIBC[arr[2]] = 1; else if (arr[1] == "bpre") BP[++NBP] = arr[2]
    }
    close(DATA)
    split("test tests test-d spec specs __tests__ __snapshots__ testing e2e integration-tests integration_tests testdata test_data test-data fixture fixtures", arr, " ")
    for (i in arr) TESTSEG[arr[i]] = 1
    while ((getline line < FILES) > 0) { split(line, arr, "\t"); addfile(arr[1] + 0, arr[2], arr[3]) }
    close(FILES)
    while ((getline line < GEN) > 0) GENF[line] = 1
    close(GEN)
    NID = 2000000
    split("memory NMemory io NIO stdio NStdio exec NExec libm NLibm integer NInteger concurrency NConcurrency reentrancy NReentrancy", arr, " ")
    for (i = 1; i <= 16; i += 2) CATS[(i + 1) / 2] = arr[i]
}
PASS == 1 { if ($1 == "S") isfn[$3] = 1; next }
$1 == "F" { flines[$2] = $3; next }
$1 == "S" {
    id = $2; fns[++NFN] = id; SL[id] = $0; sname[id] = $3; sfile[id] = $4; sstat[id] = $8
    byname[$3] = ($3 in byname) ? byname[$3] " " id : id
    next
}
$1 == "C" { NC++; cfile[NC] = $2; cfid[NC] = $3; cname[NC] = $4; cline[NC] = $5; cid[NC] = $6; cdis[NC] = $7; next }
$1 == "P" {
    declared[$3] = 1
    if (!(($3, $2) in declseen)) { declseen[$3, $2] = 1; declfiles[$3] = ($3 in declfiles) ? declfiles[$3] " " $2 : $2 }
    m("node_Decl", nid() ",Decl," $2 "," q($3) "," $4); m("rel_HAS@File@Decl", $2 "," NID)
    next
}
$1 == "G" {
    isglobal[$3] = 1
    m("node_Global", nid() ",Global," $2 "," q($3) "," $4 "," $5 "," $6 "," $7 "," $8 "," $9 "," ($11 > 0) "," $10 "," $12 "," fmod[$2]); m("rel_HAS@File@Global", $2 "," NID)
    next
}
$1 == "T" { NOTH++; ofile[NOTH] = $2; okind[NOTH] = $3; oname[NOTH] = $4; oline[NOTH] = $5; next }
$1 == "M" {
    NOTH++; ofile[NOTH] = $2; okind[NOTH] = "macro"; oname[NOTH] = $3; oline[NOTH] = $4
    if ($6 != "") mcalls[$3] = ($3 in mcalls) ? mcalls[$3] " " $6 : $6
    else if (!($3 in mcalls)) mcalls[$3] = ""
    next
}
$1 == "I" { NINC++; incf[NINC] = $2; inct[NINC] = $3; increl[NINC] = $4; incline[NINC] = $5; next }
$1 == "A" { if ($4 in isfn) { NA++; af[NA] = $2; afid[NA] = $3; aname[NA] = $4; aline[NA] = $5; aamp[NA] = $6 } next }
$1 == "W" { NW++; wfid[NW] = $2; wname[NW] = $3; next }
END {
    for (i = 1; i <= NFILE; i++) if (i in fpath) { base = fpath[i]; sub(/^.*\//, "", base); bybase[base] = (base in bybase) ? "" : i }
    for (i = 1; i <= NINC; i++) {
        f = incf[i]; t = inct[i]; tgt = ""
        cand = normpath(dirof(fpath[f]) "/" t)
        if (cand in fileid) tgt = fileid[cand]
        else if ((cand = normpath(froot[f] t)) in fileid) tgt = fileid[cand]
        else {
            base = t; sub(/^.*\//, "", base)
            if ((base in bybase) && bybase[base] != "") {
                c2 = fpath[bybase[base]]
                if (c2 == t || (length(c2) > length(t) && substr(c2, length(c2) - length(t)) == "/" t)) tgt = bybase[base]
            }
        }
        m("node_Import", nid() ",Import," f "," q(t) ",include," incline[i] "," increl[i] "," (tgt == "") "," (tgt != "" ? "true" : "false") "," tgt)
        m("rel_HAS@File@Import", f "," NID)
        if (tgt != "") {
            m("rel_INCLUDES@File@File", f "," tgt "," incline[i])
            if (tgt != f && !((f, tgt) in adjseen)) { adjseen[f, tgt] = 1; incadj[f] = incadj[f] " " tgt }
        }
    }
    for (i = 1; i <= NC; i++) {
        caller = cfid[i] + 0; f = cfile[i]; name = cname[i]
        t = pick(name, f)
        if (t) {
            m("rel_TARGET@Ast@Symbol", cid[i] "," t)
            if (caller) {
                edge(caller, t, cline[i])
                if (allocmatch(name)) hz(caller, name, "alloc", 3)
                if (cdis[i]) hz(caller, name, "discard", 2)
            }
        } else if (caller) {
            if (name in mcalls) { nmacro[caller]++; expand(caller, f, name, cline[i], 1) }
            else if (name in byname) nunres[caller]++
            else if (isext(name) || (name in declared)) nextc[caller]++
            else nunres[caller]++
        }
        if (caller && (name in HZ)) hz(caller, name, HZ[name], 1)
    }
    for (i = 1; i <= NPAIR; i++) {
        split(pairs[i], pr, SUBSEP); a = pr[1]; b = pr[2]
        if (a == b) rec[a] = 1; else { fanout[a]++; fanin[b]++ }
        m("rel_CALLS@Symbol@Symbol", a "," b "," en[pairs[i]] "," ens[pairs[i]] "," (sfile[a] == sfile[b]) "," (fmod[sfile[a]] == fmod[sfile[b]]))
    }
    for (i = 1; i <= NHZ; i++) {
        split(hzkeys[i], pr, SUBSEP); a = pr[1]; k = hzkeys[i]
        m("node_Hazard", nid() ",Hazard," a "," q(pr[2]) "," hzc[k] "," hzn[k]); m("rel_HAS@Symbol@Hazard", a "," NID)
        if (hzc[k] == "alloc") { if (pr[2] == "free" || tolower(pr[2]) ~ /free$/) nfree[a] += hzn[k]; else nalloc[a] += hzn[k] }
        else catn[a, hzc[k]] += hzn[k]
    }
    for (i = 1; i <= NW; i++) if (wname[i] in isglobal) gw[wfid[i]]++
    for (i = 1; i <= NA; i++) {
        hs = (afid[i] + 0 > 0)
        m("node_AddrTaken", nid() ",AddrTaken," q(aname[i]) "," aline[i] "," (hs ? "fn" : "") (aamp[i] ? "addr" : "ref") "," (hs ? afid[i] : "") "," (hs ? "true" : "false") "," af[i])
        if (hs) m("rel_HAS@Symbol@AddrTaken", afid[i] "," NID)
    }
    for (i = 1; i <= NFN; i++) nsym[fmod[sfile[fns[i]]]]++
    for (i = 1; i <= NFILE; i++) if (i in fpath) nfiles[fmod[i]]++
    for (k = 1; k <= NMOD; k++) m("node_Module", 1000000 + k ",Module," k "," q(modname[k]) "," nfiles[k] + 0 "," nsym[k] + 0)
    for (i = 1; i <= NFILE; i++) if (i in fpath) {
        m("node_File", i ",File," q(fpath[i]) "," q(modname[fmod[i]]) ",c," q(fext[i]) "," flines[i] + 0 "," (ftest[i] ? "true" : "false") "," ((fpath[i] in GENF) ? "true" : "false"))
        m("rel_CONTAINS@Module@File", 1000000 + fmod[i] "," i)
    }
    for (i = 1; i <= NFN; i++) {
        s = fns[i]; split(SL[s], v, "\t"); f = v[4]
        cats = ""
        for (k = 1; k <= 8; k++) cats = cats "," catn[s, CATS[k]] + 0
        m("node_Symbol", s ",Symbol," s "," q(v[3]) ",function," f "," fmod[f] "," v[5] "," v[6] "," v[7] "," v[8] "," v[9] "," (v[8] ? 0 : 1) "," ftest[f] "," ((v[3] == "main" || v[3] == "LLVMFuzzerTestOneInput") ? 1 : 0) "," ((fpath[f] in GENF) ? 1 : 0) "," v[10] "," v[11] "," v[12] "," v[13] "," v[14] "," v[15] "," v[16] "," v[17] "," v[18] "," v[19] "," v[20] "," v[21] "," v[22] "," v[23] "," v[24] "," v[25] "," v[26] "," v[27] "," v[28] "," v[29] "," v[30] "," v[31] "," v[32] "," v[33] "," q(v[34]) "," q(v[35]) "," fanin[s] + 0 "," fanout[s] + 0 "," rec[s] + 0 "," nunres[s] + 0 "," nextc[s] + 0 "," nmacro[s] + 0 "," gw[s] + 0 cats "," nalloc[s] + 0 "," nfree[s] + 0 "," q(fpath[f]) "," q(modname[fmod[f]]))
        m("rel_DEFINES@File@Symbol", f "," s)
    }
    for (i = 1; i <= NOTH; i++) {
        s = nid(); f = ofile[i]
        m("node_Symbol", s ",Symbol," s "," q(oname[i]) "," okind[i] "," f "," fmod[f] "," oline[i] "," oline[i] ",0,0,0,1," ftest[f] ",0," ((fpath[f] in GENF) ? 1 : 0) zeros(24) ",," zeros(17) "," q(fpath[f]) "," q(modname[fmod[f]]))
        m("rel_DEFINES@File@Symbol", f "," s)
    }
    printf "link: files=%d modules=%d functions=%d calls=%d pairs=%d hazards=%d addr=%d\n", NFILE, NMOD, NFN, NC, NPAIR, NHZ, NA > "/dev/stderr"
}
