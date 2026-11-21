function now_ms() { return gettimeofday() * 1000 }
function die(msg) {
    print "sweep: " msg > "/dev/stderr"
    if (SHARD_TMP != "") system("rm -rf " shq(SHARD_TMP))
    exit 2
}
function usage() {
    return "usage: gawk -f tools/sweep.awk -- [--selftest] [--only CAT,...|RULE,...] [--files a,b|@list] [--out DIR] [--root DIR] [--samples N] [--update-baseline] [--patch FILE [--since YYYY-MM-DD]]\n" \
        "  repo-wide rule sweep: every rule, join and the --patch merge guard (R6 R7 R8).\n" \
        "  SWEEP_JOBS=N: N child gawk processes (default 3, max 3, so 4 processes): 3 = 2 line + 1 join; 1 or 2 = line only, joins in the driver; 0 = one process. --patch ignores it (always 2 analyze + 2 line processes)."
}
function awk_cmd(dir,   f, A, n, i, s) {
    n = split("lib rules joins report patch drive", A, " ")
    s = shq(PROCINFO["argv"][0])
    for (i = 1; i <= n; i++) s = s " -f " shq(dir "/sweep/" A[i] ".awk")
    return s " -f " shq(dir "/sweep.awk") " --"
}

function load_meta(dir,   f, l, c, r, i) {
    f = dir "/sweep/meta.dat"
    NRULE = 0
    while ((r = (getline l < f)) > 0) {
        if (split(l, c, "\t") != 12) die("bad meta row: " l)
        i = ++NRULE
        ID[i] = c[1]; CAT[i] = c[2]; SEV[i] = c[3]; NAME[i] = c[4]; KIND[i] = c[5]; ONT[i] = c[6]; AGENT[i] = c[7] + 0
        GLOB[i] = c[8]; EXC[i] = c[9]; KEYS[i] = c[10]; VPATH[i] = c[11]; HINT[i] = c[12]
        IDX[c[1]] = i
        LINE_RULE[i] = c[5] != "join"
        if (LINE_RULE[i] && PROCINFO["identifiers"]["r_" c[1]] != "user") die("no implementation for rule " c[1])
        if (LINE_RULE[i] && !(c[8] in GL)) die("no compiled glob for " c[1] " " c[8])
        if (LINE_RULE[i] && c[9] != "" && !(c[9] in GL)) die("no compiled except for " c[1] " " c[9])
    }
    if (r < 0 || !NRULE) die("cannot read " f)
    close(f)
}
function set_only(s,   A, n, i, t) {
    split("", ONLY)
    HAS_ONLY = 0
    if (s == "") return
    n = split(s, A, ",")
    for (i = 1; i <= n; i++) { t = trim(A[i]); if (t != "") { ONLY[t] = 1; HAS_ONLY = 1 } }
}
function wanted(i) { return !HAS_ONLY || (ID[i] in ONLY) || (CAT[i] in ONLY) }
function check_only(   t, i, KNOWN) {
    for (i = 1; i <= NRULE; i++) { KNOWN[ID[i]] = 1; KNOWN[CAT[i]] = 1 }
    for (t in ONLY) if (!(t in KNOWN)) die("--only names no rule or category: " t)
}
function build_active(   i, n, k, K) {
    NACT = NGL = NKEY = NKRX = 0
    split("", ACT); split("", GLID); split("", GLRX); split("", GID); split("", EXID)
    split("", KFIRST); split("", KNUM); split("", KLIST); split("", KEYID); split("", KRX); split("", CLASS)
    for (i = 1; i <= NRULE; i++) {
        if (!LINE_RULE[i] || !wanted(i)) continue
        ACT[++NACT] = i
        GID[i] = glob_id(GLOB[i])
        EXID[i] = EXC[i] == "" ? 0 : glob_id(EXC[i])
        n = KEYS[i] == "" ? 0 : split(KEYS[i], K, "\002")
        KFIRST[i] = NKEY + 1
        KNUM[i] = n
        for (k = 1; k <= n; k++) {
            if (!(K[k] in KEYID)) { KEYID[K[k]] = ++NKRX; KRX[NKRX] = ere_esc(K[k]) }
            KLIST[++NKEY] = KEYID[K[k]]
        }
    }
}
function class_rules(sig,   A, n, i, M, a, r, s, agent) {
    n = split(sig, A, " ")
    agent = A[1] == "a"
    for (i = 2; i <= n; i++) M[A[i]] = 1
    for (a = 1; a <= NACT; a++) {
        r = ACT[a]
        if (AGENT[r] == agent && (GID[r] in M) && !(EXID[r] in M)) s = s " " r
    }
    return s
}
function glob_id(g) {
    if (!(g in GLID)) { GLID[g] = ++NGL; GLRX[NGL] = GL[g] }
    return GLID[g]
}

function scan_file(path, raw,   sig, u, i, n, L, r, k, kid, ok, KH, fn, t0) {
    file_set(path, raw)
    sig = index(path, ".agent-work/") == 1 ? "a" : "t"
    for (u = 1; u <= NGL; u++) if (path ~ GLRX[u]) sig = sig " " u
    if (!(sig in CLASS)) CLASS[sig] = class_rules(sig)
    n = split(CLASS[sig], L, " ")
    for (i = 1; i <= n; i++) {
        r = L[i] + 0
        if (KNUM[r]) {
            ok = 0
            for (k = KFIRST[r]; k < KFIRST[r] + KNUM[r] && !ok; k++) {
                kid = KLIST[k]
                if (!(kid in KH)) KH[kid] = raw ~ KRX[kid]
                ok = KH[kid]
            }
            if (!ok) continue
        }
        if (!prefilter(ID[r])) continue
        CUR = r
        fn = "r_" ID[r]
        if (!TIMING) { @fn(); continue }
        t0 = now_ms()
        @fn()
        RTIME[ID[r]] += now_ms() - t0
    }
}

function slurp(p,   s, r, save) {
    save = RS
    RS = "^$"
    r = (getline s < p)
    RS = save
    close(p)
    SLURP_OK = r >= 0
    return r > 0 ? s : ""
}
function write_file(p, s) {
    printf "%s", s > p
    if (close(p) != 0) die("cannot write " p)
}
function exists(p,   st) { return stat(p, st) == 0 }

function list_dir(d, NAMES, TYPES,   rec, a, n, r, k, i) {
    split("", NAMES)
    split("", TYPES)
    while ((r = (getline rec < d)) > 0) {
        n = split(rec, a, "/")
        if (n < 3 || a[2] == "." || a[2] == "..") continue
        TYPES[a[2]] = a[n]
    }
    close(d)
    if (r < 0) return 0
    k = 0
    for (i in TYPES) NAMES[++k] = i
    if (k) asort(NAMES, NAMES, "@val_str_asc")
    return k
}
function walk(root, rel,   NAMES, TYPES, n, i, name, t, p) {
    n = list_dir(rel == "" ? root : root "/" rel, NAMES, TYPES)
    for (i = 1; i <= n; i++) {
        name = NAMES[i]
        t = TYPES[name]
        p = rel == "" ? name : rel "/" name
        if (t == "l") continue
        if (t == "d") {
            if (name ~ /^(\.git|\.agent-work|\.claude|tmp|logs|node_modules|corpus|test262|vendor|third_party|asan-out|worktrees)$/ || index(name, ".obj") == 1 || (rel == "" && substr(name, 1, 1) == "." && name != ".github")) continue
            if (name == "__pycache__") { PATHS[++NPATH] = p; continue }
            if (rel == "" && name !~ /^(src|tests|tools|examples|bench|android|docker|\.github|scripts)$/) continue
            walk(root, p)
        } else if (t == "f") {
            PATHS[++NPATH] = p
            if (name !~ /\.(c|h|js|mjs|cjs|ts|sh|bash)$/ && p !~ /^(tests\/[^\/]+\.txt|tools\/[^\/]+\.(tsv|txt)|README\.md|build\.sh)$/) continue
            if (rel == "" && name !~ /\.(sh|md|d\.ts)$/) continue
            CAND[++NCAND] = p
        }
    }
}
function agent_sh(root, rel, depth,   NAMES, TYPES, n, i, name, t, p) {
    n = list_dir(root "/" rel, NAMES, TYPES)
    for (i = 1; i <= n; i++) {
        name = NAMES[i]
        t = TYPES[name]
        if (t == "l") continue
        p = rel "/" name
        if (t == "f" && name ~ /\.(sh|bash)$/) CAND[++NCAND] = p
        else if (t == "d" && depth > 0) agent_sh(root, p, depth - 1)
    }
}
function walk_all(root,   NAMES, TYPES, n, i, st, p) {
    NPATH = NCAND = NFILE = 0
    BIG = 0
    walk(root, "")
    agent_sh(root, ".agent-work", 0)
    agent_sh(root, ".agent-work/manual-run", 0)
    n = list_dir(root "/.agent-work", NAMES, TYPES)
    for (i = 1; i <= n; i++) if (TYPES[NAMES[i]] == "d" && NAMES[i] ~ /^work/) agent_sh(root, ".agent-work/" NAMES[i] "/tmp", 3)
    for (i = 1; i <= NCAND; i++) {
        p = CAND[i]
        if (stat(root "/" p, st) != 0) continue
        if (st["size"] > 1536 * 1024) { BIG++; continue }
        FILE[++NFILE] = p
        SIZE[NFILE] = st["size"]
    }
}
function walk_aux(dir, rel, depth, pre,   NAMES, TYPES, n, i, name, t) {
    n = list_dir(dir, NAMES, TYPES)
    for (i = 1; i <= n; i++) {
        name = NAMES[i]
        if (TYPES[name] == "d" && depth < 1 && name !~ /^(work|sweep|static|tmp|logs|asan|corpus|node_modules|prettier|android|bench|\.)/) walk_aux(dir "/" name, rel name "/", depth + 1, pre)
        else if (TYPES[name] == "f" && name ~ /\.sh$/) {
            t = slurp(dir "/" name)
            if (SLURP_OK && length(t) < 1536 * 1024) { AUXP[++NAUX] = pre "/" rel name; AUXT[NAUX] = t }
        }
    }
}

function join_reset() {
    split("", JCACHE); split("", JC); split("", JFN_N); split("", JFN_FIRST); split("", JFN_LOCAL); split("", FNIDX)
    split("", E_FILE); split("", E_NAME); split("", E_OPEN); split("", E_CLOSE); split("", E_PARAMS); split("", E_HDR)
    split("", JLN); split("", JL_TEXT); split("", JL_OFF); split("", SF_DONE); split("", SF_ITER); split("", SF_ARR); split("", SF_GATE)
    split("", R18V); split("", R18_ROW); split("", JHAVE); split("", JF); split("", MEM); split("", JTIME); split("", AUXP); split("", AUXT); split("", GITF)
    split("", OVR); JL_CUR = ""
    HAVE_FNIDX = NENT = HAVE_R18 = R18_N = NJ = NAUX = NGIT = HAVE_GIT = AGENT_TREE = METRIC_N = MF_HAVE = MEMMODE = 0
    COVHEAD = COVMERGES = JROOT = JL_CUR = ""
}
function join_context(root, aw,   i, pre, parent, l, r, save, cmd, rest) {
    join_reset()
    JROOT = root
    AGENT_TREE = root ~ /\/\.agent-work\/work[^\/]*$/
    NJ = NFILE
    for (i = 1; i <= NFILE; i++) { JF[i] = FILE[i]; JHAVE[FILE[i]] = 1 }
    parent = root
    sub(/\/[^\/]+$/, "", parent)
    if (index(aw, root "/") == 1) pre = substr(aw, length(root) + 2)
    else pre = aw == parent ? ".." : "AW"
    if (aw != "") walk_aux(aw, "", 0, pre)
    if (exists(root "/.obj/cov/map.tsv")) {
        COVHEAD = slurp(root "/.obj/cov/map.tsv")
        if (index(COVHEAD, "\n")) COVHEAD = substr(COVHEAD, 1, index(COVHEAD, "\n") - 1)
    }
    if (aw != "" && exists(aw "/merges.tsv")) COVMERGES = slurp(aw "/merges.tsv")
    if (aw == "") return
    cmd = tmo(30) "git -C " shq(root) " ls-files -co --exclude-standard -z 2>/dev/null"
    HAVE_GIT = 1
    save = RS
    RS = "\0"
    while ((r = (cmd | getline l)) > 0) if (l != "" && exists(root "/" l)) GITF[++NGIT] = l
    RS = save
    if (close(cmd) != 0) NGIT = 0
}

function lr_add(idx, rule, line, snip) {
    if (!(idx in LR_FIRST)) LR_FIRST[idx] = LR_N + 1
    LR_CNT[idx]++
    LR_N++
    LR_RULE[LR_N] = rule
    LR_LINE[LR_N] = line
    LR_SNIP[LR_N] = snip
}
function lr_reset() { split("", LR_FIRST); split("", LR_CNT); split("", LR_RULE); split("", LR_LINE); split("", LR_SNIP); LR_N = 0 }
function lr_rows(idx,   k, s) {
    for (k = LR_FIRST[idx]; k < LR_FIRST[idx] + LR_CNT[idx]; k++) s = s LR_RULE[k] " " LR_LINE[k] " " LR_SNIP[k] "\n"
    return s
}
function collect_one(idx,   i) {
    for (i = 1; i <= NF_; i++) lr_add(idx, FF_RULE[i], FF_LINE[i], FF_SNIP[i])
}
function run_local(root,   i, s) {
    for (i = 1; i <= NFILE; i++) {
        s = slurp(root "/" FILE[i])
        if (!SLURP_OK) continue
        UNITS_TOTAL += u16len(s)
        NREAD++
        NF_ = 0
        scan_file(FILE[i], s)
        if (NF_) collect_one(i)
    }
}
function lines_worker(root, inp, outp,   l, c, r, s, i, units, nread, k) {
    TIMING = 1
    while ((r = (getline l < inp)) > 0) {
        split(l, c, "\t")
        s = slurp(root "/" c[2])
        if (!SLURP_OK) continue
        units += u16len(s)
        nread++
        NF_ = 0
        scan_file(c[2], s)
        for (i = 1; i <= NF_; i++) printf "F\t%d\t%d\t%d\t%s\n", c[1], FF_RULE[i], FF_LINE[i], FF_SNIP[i] > outp
    }
    if (r < 0) die("worker cannot read " inp)
    printf "U\t%d\t%d\n", units, nread > outp
    for (k in RTIME) printf "T\t%s\t%d\n", k, RTIME[k] > outp
    if (close(outp) != 0) die("worker cannot write " outp)
    return 0
}
function joins_worker(root, listp, outp, only,   l, r, c, i, k) {
    JOIN_WORKER = 1
    while ((r = (getline l < listp)) > 0) { split(l, c, "\t"); FILE[++NFILE] = c[2] }
    if (r < 0) die("join worker cannot read " listp)
    join_context(root, "")
    set_only(only)
    run_joins(JOINS_C)
    for (i = 1; i <= NJOUT; i++) print "J\t" JOUT[i] > outp
    for (k in JTIME) printf "T\t%s\t%d\n", k, JTIME[k] > outp
    printf "E\n" > outp
    if (close(outp) != 0) die("join worker cannot write " outp)
    return 0
}
function start_joins(root, dir, only, tmp,   i, listp) {
    listp = tmp "/jlist"
    for (i = 1; i <= NFILE; i++) printf "%d\t%s\n", i, FILE[i] > listp
    close(listp)
    JW_OUT = tmp "/jout"
    JW_CMD = "LC_ALL=C " awk_cmd(dir) " __joins " shq(root) " " shq(listp) " " shq(JW_OUT) " " shq(only)
    printf "" | JW_CMD
    fflush(JW_CMD)
}
function finish_joins(   rc, l, r, c, done_) {
    rc = close(JW_CMD)
    if (rc != 0) die("the join worker failed (rc " rc ")")
    while ((r = (getline l < JW_OUT)) > 0) {
        split(l, c, "\t")
        if (c[1] == "J") add_result(c[2] + 0, c[3], c[4] + 0, c[5], c[6])
        else if (c[1] == "T") JTIME[c[2]] = c[3] + 0
        else done_ = 1
    }
    close(JW_OUT)
    if (r < 0 || !done_) die("the join worker output is incomplete")
}
function start_shards(root, dir, jobs, only, tmp,   ORD, i, n, best, W, IN, j, k, WT) {
    if (system("mkdir -p " shq(tmp)) != 0) die("cannot create " tmp)
    for (i = 1; i <= NFILE; i++) { WT[i] = SIZE[i] * (FILE[i] ~ /\.[ch]$/ ? 12 : 1) + 2048; ORD[i] = sprintf("%012d %09d", 999999999999 - WT[i], i) }
    n = asort(ORD, ORD, "@val_str_asc")
    for (j = 1; j <= jobs; j++) { W[j] = 0; IN[j] = tmp "/in" j; printf "" > IN[j] }
    for (k = 1; k <= n; k++) {
        i = substr(ORD[k], 14) + 0
        best = 1
        for (j = 2; j <= jobs; j++) if (W[j] < W[best]) best = j
        W[best] += WT[i]
        printf "%d\t%s\n", i, FILE[i] > IN[best]
    }
    for (j = 1; j <= jobs; j++) {
        close(IN[j])
        SH_CMD[j] = "LC_ALL=C " awk_cmd(dir) " __lines " shq(root) " " shq(IN[j]) " " shq(tmp "/out" j) " " shq(only)
        printf "" | SH_CMD[j]
        fflush(SH_CMD[j])
    }
}
function finish_shards(jobs, tmp) { finish_shards_keep(jobs, tmp); system("rm -rf " shq(tmp)) }
function finish_shards_keep(jobs, tmp,   j, rc, bad, f, l, c, r) {
    for (j = 1; j <= jobs; j++) {
        rc = close(SH_CMD[j])
        if (rc != 0) { print "sweep: line shard " j " failed (rc " rc ")" > "/dev/stderr"; bad = 1 }
    }
    if (bad) { system("rm -rf " shq(tmp)); die("a line shard failed") }
    for (j = 1; j <= jobs; j++) {
        f = tmp "/out" j
        while ((r = (getline l < f)) > 0) {
            split(l, c, "\t")
            if (c[1] == "F") lr_add(c[2], c[3], c[4], c[5])
            else if (c[1] == "U") { UNITS_TOTAL += c[2]; NREAD += c[3] }
            else RTIME[c[2]] += c[3]
        }
        if (r < 0) die("cannot read " f)
        close(f)
    }
}
function add_lines(   i, k) {
    for (i = 1; i <= NFILE; i++) {
        if (!(i in LR_FIRST)) continue
        for (k = LR_FIRST[i]; k < LR_FIRST[i] + LR_CNT[i]; k++) add_result(LR_RULE[k] + 0, FILE[i], LR_LINE[k] + 0, LR_SNIP[k], "")
    }
}

function sevrank(s) { return s == "high" ? 0 : (s == "med" || s == "medium") ? 1 : s == "low" ? 2 : 3 }
function add_result(r, path, line, snip, sev) {
    if (sev == "") sev = SEV[r]
    if (JOIN_WORKER) { JOUT[++NJOUT] = r "\t" path "\t" line "\t" snip "\t" sev; return }
    SEQ++
    RR_RULE[SEQ] = r
    RR_FILE[SEQ] = path
    RR_LINE[SEQ] = line
    RR_SNIP[SEQ] = snip
    RR_SEV[SEQ] = sev
    SKEY[SEQ] = sprintf("%d\001%s\001%s\001%09d\001%09d", sevrank(sev), ID[r], path, line, SEQ)
}
function results_reset() { split("", SKEY); split("", RR_RULE); split("", RR_FILE); split("", RR_LINE); split("", RR_SNIP); split("", RR_SEV); SEQ = 0 }
function sort_results(   K, n, i, k) {
    split("", S_RULE); split("", S_FILE); split("", S_LINE); split("", S_SNIP); split("", S_SEV)
    for (i in SKEY) K[++n] = SKEY[i]
    if (n) asort(K, K, "@val_str_asc")
    NS = n + 0
    for (i = 1; i <= n; i++) {
        k = substr(K[i], length(K[i]) - 8) + 0
        S_RULE[i] = RR_RULE[k]; S_FILE[i] = RR_FILE[k]; S_LINE[i] = RR_LINE[k]; S_SNIP[i] = RR_SNIP[k]; S_SEV[i] = RR_SEV[k]
    }
}

function norm_key(s) { gsub(/\s+/, " ", s); gsub(/\y[0-9]+\y/, "0", s); return trim(s) }
function key_text(rule, snip) {
    if (rule == "D01") { sub(/ missing: .*$/, " rule18 gaps", snip); return snip }
    return norm_key(snip)
}
function make_keys(n, RULEV, FILEV, SNIPV, KEY,   i, k, seen) {
    split("", KEY)
    for (i = 1; i <= n; i++) {
        k = ID[RULEV[i]] "\t" FILEV[i] "\t" key_text(ID[RULEV[i]], SNIPV[i])
        KEY[i] = k "\t#" (++seen[k])
    }
}
function base_key(C) { return C[1] "\t" C[2] "\t" (C[1] == "D01" ? key_text("D01", C[3]) : C[3]) "\t" C[4] }
function read_lines(p, L,   l, r, n) {
    split("", L)
    while ((r = (getline l < p)) > 0) L[++n] = l
    close(p)
    return r < 0 ? -1 : n + 0
}
function join_from(C, n, from, sep,   i, s) {
    for (i = from; i <= n; i++) s = s (i > from ? sep : "") C[i]
    return s
}
function parse_baseline(L, nl, SET, WHY,   i, C, n, k) {
    split("", SET)
    split("", WHY)
    for (i = 1; i <= nl; i++) {
        if (L[i] == "") continue
        split("", C)
        n = split(L[i], C, "\t")
        k = base_key(C)
        SET[k] = 1
        if (n > 4) WHY[k] = join_from(C, n, 5, " ")
    }
}
function update_baseline(L, nl, nk, KEY,   i, C, n, k, cur, base, out) {
    UB_KEPT = UB_DROPPED = UB_OVER = 0
    for (i = 1; i <= nk; i++) cur[KEY[i]] = 1
    for (i = 1; i <= nl; i++) {
        if (L[i] == "") continue
        split("", C)
        n = split(L[i], C, "\t")
        k = base_key(C)
        base[k] = 1
        if ((k in cur) || join_from(C, n, 5, " ") ~ /^justified: [^[:space:]]/) { out = out (n > 4 ? k "\t" join_from(C, n, 5, "\t") : k) "\n"; UB_KEPT++ }
        else UB_DROPPED++
    }
    for (i = 1; i <= nk; i++) if (!(KEY[i] in base)) UB_OVER++
    return out
}

function phase_(name,   t) { t = now_ms(); NPHASE++; PH_NAME[NPHASE] = name; PH_MS[NPHASE] = t - PH_LAST; PH_LAST = t }

function write_outputs(out, full, update, root, t0,   KEY, PREV, PREVC, L, n, i, C, r, k, ROW, hdr, all, delta, nd, CNT, BY, SET, WHY, over, gone, bad, note, u, s, ISNEW, hasprev, zero, SORT, nshow, d, p, ms, S1, ns1, DELTA, NEW, nn, any_, slow, T, nt, iso) {
    if (system("mkdir -p " shq(out "/by-rule")) != 0) die("cannot create " out)
    make_keys(NS, S_RULE, S_FILE, S_SNIP, KEY)
    n = read_lines(out "/last-keys.tsv", L)
    for (i = 1; i <= n; i++) if (L[i] != "") { split("", C); split(L[i], C, "\t"); PREV[base_key(C)] = 1; hasprev = 1 }
    n = read_lines(out "/last-counts.tsv", L)
    for (i = 1; i <= n; i++) if (L[i] != "") { split(L[i], C, "\t"); PREVC[C[1]] = C[2] + 0 }
    hdr = "rule\tsev\tfile\tline\tsnippet\thint\n"
    for (i = 1; i <= NS; i++) {
        r = S_RULE[i]
        s = S_SNIP[i]
        gsub(/\t/, " ", s)
        ROW[i] = ID[r] "\t" S_SEV[i] "\t" S_FILE[i] "\t" S_LINE[i] "\t" s "\t" HINT[r]
        ISNEW[i] = hasprev && !(KEY[i] in PREV)
        BY[r] = BY[r] ROW[i] "\n"
        CNT[r]++
        all = all (i > 1 ? "\n" : "") ROW[i]
        if (ISNEW[i]) { delta = delta (nd ? "\n" : "") ROW[i]; DELTA[++nd] = i }
    }
    write_file(out "/findings.tsv", hdr all "\n")
    write_file(out "/delta.tsv", hdr delta (nd ? "\n" : ""))
    for (r = 1; r <= NRULE; r++) write_file(out "/by-rule/" ID[r] ".tsv", hdr (r in BY ? BY[r] : "\n"))
    if (HAVE_R18) write_file(out "/rule18.tsv", R18_TSV)
    note = "none"
    p = out "/baseline.tsv"
    if (exists(p)) {
        n = read_lines(p, L)
        parse_baseline(L, n, SET, WHY)
        for (i = 1; i <= NS; i++) { if (!(KEY[i] in SET)) over++; d[KEY[i]] = 1 }
        for (k in SET) if (!(k in d)) gone++
        for (k in WHY) if (WHY[k] !~ /^justified: [^[:space:]].{9,}/) bad++
        note = length(SET) " rows (" length(WHY) " justified" (bad ? ", " bad " with a 5th column that is not 'justified: <reason>'" : "") "), " over + 0 " findings not in it, " gone + 0 " rows fixed"
        if (update && full) {
            u = update_baseline(L, n, NS, KEY)
            write_file(p, u)
            note = note " (shrunk to " UB_KEPT " rows, " UB_DROPPED " dropped" (UB_OVER ? "; " UB_OVER " findings not in it stay out, shrink-only" : "") ")"
        }
    } else if (update && full) {
        u = ""
        for (i = 1; i <= NS; i++) u = u (i > 1 ? "\n" : "") KEY[i]
        write_file(p, u "\n")
        note = "created with " NS " rows"
    }
    write_file(out "/status.txt", join_from(ST, NST, 1, "\n") "\n")
    ms = now_ms() - t0
    iso = strftime("%Y-%m-%dT%H:%M:%S", systime(), 1)
    S1[++ns1] = "sweep " iso "Z  " int(ms + 0.5) " ms  " NREAD " files " int(UNITS_TOTAL / 1048576 + 0.5) " MB  " NS " findings (" nd + 0 " new)" (full ? "" : "  PARTIAL (--only/--files)")
    s = ""
    for (i = 1; i <= NPHASE; i++) s = s (i > 1 ? ", " : "") PH_NAME[i] " " int(PH_MS[i] + 0.5)
    for (k in JTIME) T[++nt] = sprintf("%012d\001%s", int(JTIME[k] + 0.5), k)
    for (k in RTIME) T[++nt] = sprintf("%012d\001%s", int(RTIME[k] + 0.5), k)
    if (nt) asort(T, T, "@val_str_desc")
    for (i = 1; i <= nt && i <= 4; i++) { split(T[i], C, "\001"); slow = slow (i > 1 ? " " : "") C[2] " " C[1] + 0 }
    S1[++ns1] = "phases: " s "  slowest: " slow "  baseline: " note
    S1[++ns1] = "RULES (sev id name count delta), worst first:"
    for (r = 1; r <= NRULE; r++) if (CNT[r]) SORT[sprintf("%d\001%09d\001%09d", sevrank(SEV[r]), 999999999 - CNT[r], r)] = r
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (k in SORT) {
        r = SORT[k]
        if (++nshow <= 32) S1[++ns1] = sprintf("  %-4s %-4s %-26s%6d", SEV[r], ID[r], NAME[r], CNT[r]) (ID[r] in PREVC ? "  " (CNT[r] - PREVC[ID[r]] >= 0 ? "+" : "") CNT[r] - PREVC[ID[r]] : "")
    }
    delete PROCINFO["sorted_in"]
    if (nshow > 32) S1[++ns1] = "  ... " nshow - 32 " more rules in sweep.json"
    for (r = 1; r <= NRULE; r++) if (!CNT[r]) zero = zero (zero == "" ? "" : " ") ID[r]
    S1[++ns1] = "  zero: " (zero == "" ? "-" : zero)
    for (i = 1; i <= METRIC_N; i++) any_ += MET_ANY[i] + MET_OBJ[i]
    S1[++ns1] = "metrics: dyna:file " (MF_HAVE ? MF_SYNC " sync/" MF_ASYNC " async" : "?") ", any+object " any_ + 0
    S1[++ns1] = "STATUS (status.txt):"
    nn = 0
    for (i = 1; i <= NST && nn < 11; i++) if (ST[i] ~ /^(ISSUES appended|ledger|patches|git status|brew|stray|defects baseline|bugs\.tsv|conflict markers)/ || ST[i] ~ /^  (defects-scan|static-checks|dod_scan)/) { S1[++ns1] = "  " u16head(trim(ST[i]), 150); nn++ }
    S1[++ns1] = "NEWEST (delta first, then most recently modified files):"
    nn = newest_list(root, nd + 0, DELTA, NEW)
    for (i = 1; i <= nn; i++) { k = NEW[i]; S1[++ns1] = "  " ID[S_RULE[k]] " " S_FILE[k] ":" S_LINE[k] "  " u16head(S_SNIP[k], 90) }
    write_file(out "/SUMMARY.txt", join_from(S1, ns1 < 60 ? ns1 : 60, 1, "\n") "\n")
    sweep_json(out "/sweep.json", full, ms, NS, nd + 0, note, CNT, PREVC)
    if (SAMPLES) write_samples(out "/samples.txt", root, SAMPLES)
    if (full) {
        u = ""
        for (i = 1; i <= NS; i++) u = u (i > 1 ? "\n" : "") KEY[i]
        write_file(out "/last-keys.tsv", u "\n")
        u = ""
        for (r = 1; r <= NRULE; r++) u = u (r > 1 ? "\n" : "") ID[r] "\t" CNT[r] + 0
        write_file(out "/last-counts.tsv", u "\n")
    }
    return nd + 0
}

function file_filter(spec,   n, i, A, na, s, FSET, SC, p, m, f, keep, K) {
    if (substr(spec, 1, 1) == "@") {
        f = substr(spec, 2)
        s = slurp(f)
        na = split(s, A, /[[:space:]]+/)
    } else na = split(spec, A, ",")
    for (i = 1; i <= na; i++) {
        s = trim(A[i])
        sub(/^\.\//, "", s)
        if (s == "") continue
        FSET[s] = 1
        if (match(s, /^(src\/modules|tests)\/[^\/]+\//)) {
            m = substr(s, 1, RLENGTH - 1)
            sub(/^.*\//, "", m)
            SC[m] = 1
        }
    }
    for (K in SKEY) {
        p = RR_FILE[K]
        keep = p in FSET
        for (m in SC) if (index(p, "src/modules/" m "/") == 1 || index(p, "tests/" m) == 1) keep = 1
        if (!keep) delete SKEY[K]
    }
}

function sweep_main(   dir, i, a, o_selftest, o_update, root, aw, out, jobs, env, OPT, t0, full, nd, parallel, tmp, split_joins, nline, st_ms) {
    t0 = now_ms()
    PH_LAST = t0
    JOINS_MAIN = "D01 E01 E03 E07 F22 F07b H01 H02 F09 F26"
    JOINS_C = "B01 B02 A24 C09 C10 C01"
    JOINS_ALL = "B01 B02 C01 D01 E01 E03 E07 F22 F07b H01 H02 F09 A24 C09 F26 C10"
    lib_init()
    rules_init()
    dir = ENVIRON["SWEEP_SELF"]
    load_meta(dir)
    if (ARGV[1] == "__lines") {
        set_only(ARGV[5])
        build_active()
        return lines_worker(ARGV[2], ARGV[3], ARGV[4])
    }
    if (ARGV[1] == "__joins") return joins_worker(ARGV[2], ARGV[3], ARGV[4], ARGV[5])
    if (ARGV[1] == "__analyze") return analyze_worker(ARGV[2], ARGV[3], ARGV[4])
    for (i = 1; i < ARGC; i++) {
        a = ARGV[i]
        if (a == "--selftest") o_selftest = 1
        else if (a == "--update-baseline") o_update = 1
        else if (a == "--only" || a == "--files" || a == "--out" || a == "--root" || a == "--patch" || a == "--since" || a == "--samples") {
            if (i + 1 >= ARGC) die(a " needs a value")
            OPT[a] = ARGV[++i]
        } else if (a == "-h" || a == "--help") { print usage(); return 0 }
        else die("unknown argument " a "\n" usage())
    }
    SAMPLES = ("--samples" in OPT) && OPT["--samples"] + 0 > 0 ? int(OPT["--samples"] + 0) : 0
    if (o_selftest) return selftest(dir) ? 1 : 0
    if ("--only" in OPT) { set_only(OPT["--only"]); HAS_ONLY = 1; check_only() }
    else set_only("")
    build_active()
    root = OPT["--root"] != "" ? OPT["--root"] : cwd()
    sub(/\/$/, "", root)
    aw = ENVIRON["SWEEP_AW"]
    if (aw == "") {
        if (exists(root "/.agent-work/ISSUES.md")) aw = root "/.agent-work"
        else if (exists(root "/../ISSUES.md")) { aw = root; sub(/\/[^\/]+$/, "", aw) }
        else aw = root "/.agent-work"
    }
    if ("--patch" in OPT) return patch_guard(dir, OPT["--patch"], OPT["--since"], root, aw, OPT["--out"])
    out = OPT["--out"] != "" ? OPT["--out"] : ENVIRON["SWEEP_OUT"] != "" ? ENVIRON["SWEEP_OUT"] : aw == root "/.agent-work" ? aw "/sweep" : root "/tmp/sweep"
    if (substr(out, 1, 1) != "/") out = cwd() "/" out
    env = ENVIRON["SWEEP_JOBS"]
    jobs = 3
    if (env != "") {
        if (env !~ /^[0-9]+$/) die("SWEEP_JOBS wants a whole number, got " env)
        jobs = env + 0 < 3 ? env + 0 : 3
    }
    walk_all(root)
    if (!NFILE) die("no files to sweep under " root)
    phase_("read")
    parallel = jobs > 0 && NFILE >= 256 && NACT
    tmp = out "/.shards-" PROCINFO["pid"]
    join_context(root, aw)
    if (parallel) { SHARD_TMP = tmp; if (system("mkdir -p " shq(tmp)) != 0) die("cannot create " tmp) }
    split_joins = parallel && jobs == 3
    nline = split_joins ? 2 : jobs
    if (parallel) start_shards(root, dir, nline, OPT["--only"], tmp)
    if (split_joins) start_joins(root, dir, OPT["--only"], tmp)
    run_joins(split_joins ? JOINS_MAIN : JOINS_MAIN " " JOINS_C)
    metrics()
    st_ms = now_ms()
    status_report(root, aw)
    st_ms = now_ms() - st_ms
    if (split_joins) finish_joins()
    if (parallel) finish_shards(nline, tmp)
    else run_local(root)
    add_lines()
    phase_("rules+joins")
    PH_MS[NPHASE] -= st_ms
    full = !HAS_ONLY && OPT["--files"] == ""
    if (OPT["--files"] != "") file_filter(OPT["--files"])
    sort_results()
    phase_("status")
    PH_MS[NPHASE] += st_ms
    nd = write_outputs(out, full, o_update, root, t0)
    print "sweep: " NS " findings (" nd " new) in " int(now_ms() - t0 + 0.5) " ms over " NREAD " files; " out "/SUMMARY.txt"
    return 0
}

function run_one(ids, path, raw) {
    set_only(ids)
    build_active()
    NF_ = 0
    scan_file(path, raw)
    return NF_
}
function analyze_mem(ids, F, nf,   i, k, p) {
    join_reset()
    MEMMODE = 1
    split("", PATHS); results_reset()
    NPATH = SEQ = 0
    set_only(ids)
    build_active()
    for (i = 3; i < nf; i += 2) {
        p = F[i]
        MEM[p] = F[i + 1]
        JHAVE[p] = 1
        JF[++NJ] = p
        PATHS[++NPATH] = p
    }
    for (i = 1; i <= NJ; i++) {
        NF_ = 0
        scan_file(JF[i], MEM[JF[i]])
        for (k = 1; k <= NF_; k++) add_result(FF_RULE[k], JF[i], FF_LINE[k], FF_SNIP[k], "")
    }
    run_joins(JOINS_MAIN " " JOINS_C)
    sort_results()
}
function check(ok, msg) {
    ST_CHECKS++
    if (!ok) { ST_FAILS++; print "FAIL " msg }
}
function read_records(f, REC,   rec, r, n) {
    while ((r = (getline rec < f)) > 0) if (rec != "") { gsub(/\035/, "\n", rec); REC[++n] = rec }
    close(f)
    check(r == 0 && n > 0, "cannot read " f)
    return n + 0
}
function results_sig(r,   i, s) {
    for (i = 1; i <= NF_; i++) if (FF_RULE[i] == r) s = s FF_LINE[i] ":" FF_SNIP[i] "\n"
    return s
}
function count_results(id,   i, c) {
    for (i = 1; i <= NS; i++) if (ID[S_RULE[i]] == id) c++
    return c + 0
}
function snips(   i, s) {
    for (i = 1; i <= NS && i <= 4; i++) s = s ID[S_RULE[i]] " " S_SNIP[i] " | "
    return u16head(s, 200)
}
function selftest(dir,   n, i, c, got, kind, nline, njoin, t0, FX, HASPOS, HASNEG, sig, F, nf, id, want, AL, AT, na, iq, COVERED) {
    t0 = now_ms()
    ST_CHECKS = ST_FAILS = 0
    got = run_one("F01,F04,F05,F20", ".agent-work/work9/tmp/z.sh", "#!/bin/bash\nsed -i 's/a/b/' f\nhead -n -2 f\nrsync -a a b\n")
    check(got == 1 && ID[FF_RULE[1]] == "F20", "agent-script scope: only F20 may see .agent-work scripts; got " got)
    got = run_one("F01,F04,F05,F20", ".agent-work/work9/tmp/export/tools/z.sh", "rsync -a a b\n")
    check(got == 0, "agent-script scope: copied repo trees are excluded; got " got)
    n = read_records(dir "/sweep/fixtures.dat", FX)
    for (i = 1; i <= n; i++) {
        split(FX[i], c, "\037")
        if (!(c[1] in IDX)) { check(0, "fixture for unknown rule " c[1]); continue }
        got = run_one(c[1], c[3], c[4])
        kind = c[2]
        if (kind == "pos") HASPOS[c[1]] = 1
        if (kind == "neg") HASNEG[c[1]] = 1
        check(kind == "pos" || kind == "jsPos" ? got > 0 : got == 0, c[1] " " NAME[IDX[c[1]]] " " kind " (" got " hits): " u16head(norm_snip(c[4]), 140))
        if (kind != "pos") continue
        sig = results_sig(IDX[c[1]])
        run_one(CAT[IDX[c[1]]], c[3], c[4])
        check(results_sig(IDX[c[1]]) == sig, "--only " CAT[IDX[c[1]]] " differs from --only " c[1])
    }
    split("", FX)
    n = read_records(dir "/sweep/fixtures-joins.dat", FX)
    for (i = 1; i <= n; i++) {
        split("", F)
        nf = split(FX[i], F, "\037")
        id = F[1]
        kind = F[2]
        analyze_mem(id, F, nf)
        got = count_results(id)
        COVERED[id] = 1
        if (kind == "pos") { HASPOS[id] = 1; check(got > 0, id " pos (" got " hits): " snips()) }
        else if (kind == "neg") { HASNEG[id] = 1; check(got == 0, id " neg (" got " hits): " snips()) }
        else { want = substr(kind, 5) + 0; check(want ? got == want : got == 0, id " via fixture: want " want " got " got ": " snips()) }
    }
    for (i = 1; i <= NRULE; i++) {
        id = ID[i]
        if (LINE_RULE[i]) { nline++; check(HASPOS[id] && HASNEG[id], id " needs pos and neg fixtures") }
        else { njoin++; check(id in COVERED, id " has no join fixture") }
    }
    iq = "## QUEUE (in place)\n### NEXT a 2026-11-20\n## A. Old\n## F18 OPEN 2026-11-15 old item\n## MERGE 2026-11-28: appended\nUNCONFIRMED: 2026-11-27 note\n"
    na = issues_after_queue(iq, 2, AL, AT)
    check(na == 2 && AL[1] == 5 && AL[2] == 6, "R5 issues_after_queue: want lines 5,6")
    check(issues_after_queue("## QUEUE\n### NEXT x 2026-11-28\n## A. Old\n", 2, AL, AT) == 0, "R5 flagged an in-queue item")
    join_reset()
    selftest_baseline()
    selftest_shards(dir)
    selftest_units()
    selftest_kernels()
    selftest_patch(dir)
    selftest_end_to_end(dir)
    selftest_used()
    print "sweep selftest: " nline + njoin " rules, " ST_CHECKS " fixture checks, " ST_FAILS + 0 " failure(s), " int(now_ms() - t0 + 0.5) " ms"
    return ST_FAILS + 0
}
function selftest_kernels(   pad, s, i, n, A, F, a24) {
    split_fns("struct s { int a; }; int v; static int g(int z) {\n    { z; }\n}\n")
    check(NFN == 1 && FN_NAME[1] == "g" && FN_HDR[1] == "static int g(int z)" && FN_PARAMS[1] == "int z" && FN_OPEN[1] == 49 && FN_CLOSE[1] == 62, "split_fns header starts after the last top-level ';' or '}'")
    pad = sprintf("%200s", "")
    s = "(" pad "(x)" pad ")"
    check(paren_end("(a(b)c)d", 1) == 7 && paren_end(s ")", 1) == length(s) && paren_end("(a", 1) == 0, "paren_end nesting and window growth")
    check(close_paren("(a; b)", 1) == 0 && close_paren("((a;b))", 1) == 7 && close_paren("(a{)", 1) == 0 && close_paren(s, 1) == length(s), "close_paren stops at a statement end outside nested parens")
    s = "{" pad "{x}" pad "}"
    check(brace_end("{a{b}c}d", 1) == 7 && brace_end(s "}", 1) == length(s) && brace_end("{a", 1) == 0, "brace_end nesting and window growth")
    split("", F)
    F[3] = "src/dynajs.h"
    F[4] = "int JS_ToFloat64(JSContext* ctx, double* pres, JSValueConst val);\n"
    F[5] = "src/modules/z/z-a.c"
    F[6] = "static void g(JSContext* ctx, JSValueConst v){\n    double d = 0;\n    JS_ToFloat64 (ctx, &d, v);\n    JS_ToFloat64\n        (ctx, &d, v);\n}\n"
    analyze_mem("A24", F, 7)
    check(count_results("A24") == 2, "A24 sees a call with space or newline before '(': got " count_results("A24"))
    check(run_one("A16", "src/x.c", "void f(JSContext* ctx){ char* p = js_malloc(ctx, 1); xfree(p); s.free(p); s->free(p); }\n") == 0, "A16 free() only as a bare call")
    check(run_one("A16", "src/x.c", "void f(JSContext* ctx){ char* p = js_malloc(ctx, 1); free ( p ); }\n") == 1, "A16 free() with spaces")
    n = split("localtime gmtime ctime asctime getpwnam getpwuid getgrnam getgrgid gethostbyname gethostbyaddr inet_ntoa ttyname getlogin", A, " ")
    for (i = 1; i <= n; i++) check(run_one("A13", "src/x.c", "void f(void){ " A[i] "(0); }\n") == 1, "A13 gate admits " A[i])
    check(run_one("A26", "src/x.c", "static int f(rd_t* r){ uint32_t k; src_u32(r, &k); p = malloc(k); return 0; }\n") == 1, "A26 out-parameter reader without an assignment reader")
    check(run_one("C08", "src/modules/z/z.d.ts", "interface A {\n  m: {\n    x: number\n  }\n  n: {\n    x: number\n  }\n}\n") == 0, "C08 ignores members of nested types")
    n = split("inflateInit deflateInit EVP_DigestUpdate SHA256 HMAC PKCS5_x BZ2_x ZSTD_compress LZ4_x BrotliX x_compress x_decompress x_encrypt x_decrypt x_inflate x_deflate", A, " ")
    for (i = 1; i <= n; i++) {
        split("", F)
        F[3] = "src/modules/z/z-a.c"
        F[4] = "static JSValue h(JSContext* ctx, JSValueConst this_val, int argc, JSValueConst* argv){ " A[i] "(p, n); return JS_UNDEFINED; }\n"
        analyze_mem("B02", F, 5)
        check(count_results("B02") == 1, "B02 gate admits " A[i])
    }
    n = split("MAX_SAFE_INTEGER 0x7fffffff 0xffffffff 2147483647 4294967295 Number.MAX_VALUE SIZE_MAX INT_MAX", A, " ")
    for (i = 1; i <= n; i++) check(r18_col(3, "t.js", "x = " A[i] ";"), "rule18 limits column admits " A[i])
    check(r18_col(3, "t.js", "2 ** 31") && r18_col(3, "t.js", "2**53") && !r18_col(3, "t.js", "2 ** 8 maxsize"), "rule18 limits column powers")
    set_only("")
    build_active()
    join_reset()
    results_reset()
}
function selftest_baseline(   RV, FV, SV, K, K2, L, n, u, u1, SET, WHY, d) {
    d = IDX["D01"]
    RV[1] = d; FV[1] = "tests/z"; SV[1] = "z missing: interrupt,fuzz"
    RV[2] = d; FV[2] = "tests/y"; SV[2] = "y missing: fuzz"
    make_keys(2, RV, FV, SV, K)
    SV[1] = "z missing: fuzz"
    make_keys(1, RV, FV, SV, K2)
    check(K[1] == K2[1] && K[1] != K[2], "D01 must be keyed by module, not by its missing set")
    L[1] = "D01\ttests/z\tz missing: interrupt,fuzz\t#1"
    L[2] = "D01\ttests/q\tq missing: gc\t#1"
    u = update_baseline(L, 2, 1, K2)
    check(u == K2[1] "\n" && UB_DROPPED == 1 && UB_OVER == 0, "old D01 baseline rows must migrate to the module key: " u)
    split("", L)
    L[1] = "A\tf\ts\t#1\tjustified: unreachable, callers guard it"
    L[2] = "B\tf\ts\t#1"
    L[3] = "C\tf\ts\t#1"
    L[4] = "D\tf\ts\t#1\tnote: not a justification"
    parse_baseline(L, 4, SET, WHY)
    split("", K)
    K[1] = "B\tf\ts\t#1"
    K[2] = "E\tf\ts\t#1"
    u = update_baseline(L, 4, 2, K)
    u1 = L[1] "\n" L[2] "\n"
    check(u == u1 && UB_DROPPED == 2 && UB_OVER == 1 && length(SET) == 4, "baseline update: " u)
    split("", L)
    n = split(u, L, "\n")
    u = update_baseline(L, n, 2, K)
    check(u == u1 && UB_DROPPED == 0, "baseline update is not idempotent: " u)
    split("", L)
    L[1] = "B\tf\ts\t#1"
    check(update_baseline(L, 1, 0, K) == "", "baseline update keeps a fixed row when no finding remains")
}
function selftest_shards(dir,   tmp, base, got, want) {
    base = ENVIRON["TMPDIR"] != "" ? ENVIRON["TMPDIR"] : cwd() "/tmp"
    sub(/\/$/, "", base)
    tmp = base "/sweep-selftest." PROCINFO["pid"]
    if (system("mkdir -p " shq(tmp "/root/src/modules/z") " " shq(tmp "/root/tools")) != 0) die("cannot create " tmp)
    write_file(tmp "/root/src/modules/z/z-a.c", "void g(size_t k){ void* p = alloca(k); }\n#if 0\nint x;\n#endif\n")
    write_file(tmp "/root/tools/z.sh", "#!/bin/bash\nsed -i 's/a/b/' f\n")
    split("", FILE); split("", SIZE); lr_reset()
    FILE[1] = "src/modules/z/z-a.c"; SIZE[1] = 60
    FILE[2] = "tools/z.sh"; SIZE[2] = 30
    FILE[3] = "tools/gone.sh"; SIZE[3] = 10
    NFILE = 3
    set_only("")
    build_active()
    run_local(tmp "/root")
    want = lr_rows(1) "|" lr_rows(2) "|" lr_rows(3)
    lr_reset()
    start_shards(tmp "/root", dir, 3, "", tmp "/shards")
    finish_shards(3, tmp "/shards")
    got = lr_rows(1) "|" lr_rows(2) "|" lr_rows(3)
    check(got == want && index(want, IDX["A01"] " 1 ") && index(want, IDX["A07"] " 2 "), "line shards must give the in-process findings: " got " want " want)
    system("rm -rf " shq(tmp))
}
function selftest_tmp(name,   base) {
    base = ENVIRON["TMPDIR"] != "" ? ENVIRON["TMPDIR"] : cwd() "/tmp"
    sub(/\/$/, "", base)
    return base "/" name "." PROCINFO["pid"]
}
function selftest_units(   s, i, tmp, got, want, F, root) {
    check(sevrank("high") == 0 && sevrank("medium") == 1 && sevrank("med") == 1 && sevrank("low") == 2 && sevrank("info") == 3, "severity ranks")
    s = ""
    for (i = 0; i < 150; i++) s = s "\303\251"
    for (i = 0; i < 60; i++) s = s "x"
    check(length(u16head(s, 200)) == 350 && u16len(s) == 210, "snippet cut counts UTF-16 units, not bytes")
    check(u16head("ab\360\237\230\200cd", 3) == "ab" && u16len("\360\237\230\200") == 2, "a 4-byte character is two units")
    check(norm_snip("  a\t\302\240 b\r\n") == "a b", "snippet whitespace includes NBSP")
    got = mask("a \"x//y\" /* c\nd */ e // f\n'q\\\nr' z", 1)
    check(got == "a \"    \"     \n     e     \n'  \n ' z", "C mask of strings, comments and a continued literal: [" got "]")
    check(mask("/*\303\251*/x", 1) == "     x" && mask("/*\303\251*/x", 0) == "      x", "mask width in units and in bytes")
    results_reset()
    SEQ = 0
    add_result(IDX["F19"], "b", 1, "m", "")
    add_result(IDX["A01"], "a", 1, "low", "")
    add_result(IDX["A26"], "z", 9, "h", "")
    add_result(IDX["F06"], "a", 10, "ten", "")
    add_result(IDX["F06"], "a", 9, "nine", "")
    sort_results()
    got = S_SNIP[1] S_SNIP[2] S_SNIP[3] S_SNIP[4] S_SNIP[5]
    check(got == "hnineten" "mlow", "order is severity, rule, file, numeric line: " got)
    file_filter("./z")
    sort_results()
    check(NS == 1 && S_SNIP[1] == "h", "--files keeps only the named file")
    check(run_one("F07", "tools/z.sh", "my-python -V\nx.python3 -V\n") == 0, "F07 ignores a name that only ends in python")
    check(run_one("F07", "tools/z.sh", "/usr/bin/python3 -V\n") == 1, "F07 sees an absolute interpreter path")
    tmp = selftest_tmp("sweep-walk")
    root = tmp "/r"
    if (system("mkdir -p " shq(root "/src/b") " " shq(root "/src/b-c") " " shq(root "/src/tmp") " " shq(root "/other") " " shq(root "/tools/__pycache__") " && cd " shq(root) " && touch src/b/z.c src/b-c/a.c src/tmp/no.c other/no.c src/x.py top.js top.sh top.d.ts && ln -s b/z.c src/link.c") != 0) die("cannot create " tmp)
    split("", FILE)
    split("", PATHS)
    split("", CAND)
    walk_all(root)
    got = ""
    for (i = 1; i <= NFILE; i++) got = got FILE[i] " "
    check(got == "src/b/z.c src/b-c/a.c top.d.ts top.sh ", "walk order and filters: " got)
    got = ""
    for (i = 1; i <= NPATH; i++) got = got PATHS[i] " "
    check(index(got, "tools/__pycache__ ") && index(got, "src/x.py ") && !index(got, "link.c"), "walk path list: " got)
    system("rm -rf " shq(tmp))
    selftest_review(tmp)
}
function selftest_review(tmp,   n, DELTA, OUT, F, raw, p) {
    if (system("mkdir -p " shq(tmp)) != 0) die("cannot create " tmp)
    write_file(tmp "/a", "x\n")
    write_file(tmp "/b", "x\n")
    NS = 2
    S_FILE[1] = "a"; S_FILE[2] = "b"
    DELTA[1] = 1
    n = newest_list(tmp, 1, DELTA, OUT)
    check(n == 2 && OUT[1] == 1 && OUT[2] == 2, "NEWEST lists a new finding once")
    system("rm -rf " shq(tmp))
    p = "static int dec(src_t* s, out_t* o){\n    uint32_t n;\n    rd_u32(wrap(&n));\n    o->v = malloc(n * 8);\n    return 0;\n}\n"
    check(run_one("A26", "src/modules/z/z-a.c", p) == 1, "A26 sees an out-parameter inside a nested call")
    check(run_one("F18", "tools/z.sh", "a\r\n=======\r\nb\r\n") == 1, "F18 sees a marker in a CRLF file")
    split("", F)
    F[3] = "src/modules/file/file.d.ts"
    F[4] = "declare module \"dyna:file\" {\n    function a(): AsyncIterableIterator<string>;\n    function b(): Promise<void>;\n    function c(): PromiseLike<void>;\n}\n"
    analyze_mem("C01", F, 4)
    metrics()
    check(MF_ASYNC == 2 && MF_SYNC == 1, "dyna:file metric: " MF_SYNC " sync/" MF_ASYNC " async")
    join_reset()
}
function e2e_run(dir, tmp, args,   n, i, l, r, f, c) {
    system("rm -rf " shq(tmp "/out"))
    if (system(awk_cmd(dir) " --root " shq(tmp "/root") " --out " shq(tmp "/out") " " args " >/dev/null 2>&1") != 0) return "failed"
    f = tmp "/out/findings.tsv"
    split("", c)
    while ((r = (getline l < f)) > 0) if (++n > 1 && l != "") { split(l, c, "\t"); i = i c[1] " " }
    close(f)
    return i
}
function selftest_end_to_end(dir,   tmp, got) {
    tmp = selftest_tmp("sweep-e2e")
    if (system("mkdir -p " shq(tmp "/root/src/modules/z") " " shq(tmp "/root/tools")) != 0) die("cannot create " tmp)
    write_file(tmp "/root/src/modules/z/z-a.c", "void g(size_t k){ void* p = alloca(k); }\n")
    write_file(tmp "/root/tools/z.sh", "#!/bin/bash\necho x\n")
    got = e2e_run(dir, tmp, "")
    check(got == "A01 F01 ", "end to end: a run with no option checks every rule: " got)
    got = e2e_run(dir, tmp, "--only A01 --samples 1")
    check(got == "A01 " && index(slurp(tmp "/out/samples.txt"), "==== A01 alloca (1 hits, 1 files)\n--- src/modules/z/z-a.c:1"), "end to end: --only with --samples: " got)
    got = e2e_run(dir, tmp, "--only ''")
    check(got == "", "end to end: an empty --only selects no rule: " got)
    check(e2e_run(dir, tmp, "--only nosuchrule") == "failed", "end to end: an unknown --only is an error")
    check(e2e_run(dir, tmp, "--only A01,nosuchrule") == "failed", "end to end: one unknown --only entry is an error")
    check(e2e_run(dir, tmp, "--root " shq(tmp "/nonexistent")) == "failed", "end to end: a --root with no files is an error")
    got = e2e_run(dir, tmp, "--files tools/z.sh")
    check(got == "F01 ", "end to end: --files: " got)
    system("rm -rf " shq(tmp))
}
function selftest_used(   s) {
    s = "x function  alpha () {}\n beta: 1\n gamma\n = 2\n deltaX( \n myfunction eps\n function zeta;"
    check(used_name(s, "alpha") && used_name(s, "beta") && used_name(s, "gamma") && used_name(s, "zeta"), "C02 sees function, :, = and ( uses")
    check(!used_name(s, "delta") && !used_name(s, "eps") && !used_name(s, "x"), "C02 needs a whole word followed by a use")
}
