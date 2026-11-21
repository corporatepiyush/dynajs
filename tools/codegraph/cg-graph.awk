@load "filefuncs"
@load "time"

function usage() {
    print "usage: gawk -f cg-graph.awk -- [-o OUT] [-m MODE] [-j JOBS] [-t SECONDS] [--per-query] [--cflags STR] ROOT [ROOT...]\n" \
        "       gawk -f cg-graph.awk -- --selftest [-o OUT]\n" \
        "  Parses every *.c/*.h under ROOT with tools/cparse.awk (macro-expanding, one preprocessor configuration) into CSV code graph tables\n" \
        "  (AST + symbols + calls) and queries them in gawk.\n" \
        "  -m csv      write OUT/node_*.csv and OUT/rel_*.csv (default)\n" \
        "  -m run      csv, then every query of cg-queries.tsv -> OUT/results.tsv (query, rc, rows, ms) and OUT/q/ID.out; exit 1 if any query fails\n" \
        "  -m queries  the queries only, on the CSV files already in OUT\n" \
        "  -o OUT      output directory (default ./cg.out); -j computing processes (default 4, capped at 4). The parse stage is always four chunks\n" \
        "              (cparse, then cg-ast), at most -j at a time, so the CSV bytes do not depend on -j.\n" \
        "              Queries use at most 3 of them: the longest query group is the critical path, a 4th adds only memory\n" \
        "  --per-query one gawk process per query instead of one per query group (same results; for isolation and measurement)\n" \
        "  -t SECONDS  per-query limit (default 120): a watchdog kills a query process whose current query exceeds it; that query is rc 1, the rest resume\n" \
        "  -m queries needs OUT/cg.manifest (written last by the csv stage) and every file it lists at its recorded size\n" \
        "  --cflags    the compile flags of the tree; -D and -I are used. Code under an #if that is false in this configuration is not in the graph.\n" \
        "  File names containing a newline or a tab are rejected; non-UTF-8 files are parsed from a copy with high bytes as ?.\n" \
        "  --selftest builds hostile fixtures under OUT/selftest and checks the tables and every query result."
    finish(2)
}

function finish(rc) { EXITING = 1; exit rc }
function die(msg) { print "cg-graph: " msg > "/dev/stderr"; finish(1) }
function log_(msg) { printf "%s %s\n", strftime("%H:%M:%S"), msg > "/dev/stderr"; fflush("/dev/stderr") }
function q(s) { gsub(/'/, "'\\''", s); return "'" s "'" }

function sh(cmd,    rc) {
    fflush("")
    rc = system(cmd)
    if (rc >= 256 || rc < 0) die("a child process was killed (status " rc "): " substr(cmd, 1, 120))
    return rc
}
function must(cmd, what) { if (sh(cmd) != 0) die(what) }
function line1(cmd,    l, r) { l = ""; r = (cmd | getline l); close(cmd); return r > 0 ? l : "" }
function lines(cmd, A,    l, n, r) {
    split("", A); n = 0
    while ((r = (cmd | getline l)) > 0) A[++n] = l
    if (r < 0) die("cannot run: " cmd)
    close(cmd)
    return n
}
function exists(p,    st) { return stat(p, st) == 0 }
function filetype(p,    st) { return stat(p, st) == 0 ? st["type"] : "" }
function fsize(p,    st) { return stat(p, st) == 0 ? st["size"] + 0 : 0 }
function touch(p) { printf "" > p; if (close(p) < 0) die("cannot write " p) }
function cat_into(src, dst,    l, r) {
    while ((r = (getline l < src)) > 0) print l >> dst
    if (r < 0) die("cannot read " src)
    close(src)
}
function count_lines(p,    l, n, r) {
    n = 0
    while ((r = (getline l < p)) > 0) n++
    if (r < 0) die("cannot read " p)
    close(p)
    return n
}
function tail_err(p, n,    l, r, i, c, B) {
    c = 0
    while ((r = (getline l < p)) > 0) B[++c % n] = l
    close(p)
    for (i = (c > n ? c - n + 1 : 1); i <= c; i++) print B[i % n] > "/dev/stderr"
}
function mkdirs(p) { must("mkdir -p -- " q(p), "mkdir failed: " p) }

function fresh_dir(d) {
    if (d == "" || d == "/" || d == "." || d == "..") die("refusing to replace '" d "'")
    if (exists(d) && filetype(d "/.cg-graph") != "file") die("refusing to replace " d ": not created by cg-graph (pick another -o)")
    must("rm -rf -- " q(d), "rm failed: " d)
    mkdirs(d)
    touch(d "/.cg-graph")
}

function find_files(argn,    i, r, cmd, save, p, n, rel) {
    split("", FOUND)
    for (i = 1; i <= argn; i++) {
        r = ROOTS[i]
        if (filetype(r) != "directory" && !(filetype(r) == "symlink" && sh("[ -d " q(r) " ]") == 0)) die("not a directory: " r)
        if (r ~ /^-/) r = "./" r
        sub(/\/$/, "", r)
        cmd = "find " q(r) " -print0"
        save = RS; RS = "\0"; n = 0
        while ((cmd | getline p) > 0) NAMES[++n] = p
        RS = save
        if (close(cmd) != 0) die("find failed under " r)
        for (; n > 0; n--) {
            p = NAMES[n]
            rel = substr(p, length(r) + 1)
            if (rel ~ /[\n\t]/) die("file name with a newline or a tab under " r)
            if (p ~ /\.[ch]$/ && filetype(p) == "file") FOUND[p] = substr(p, length(r) + 2)
        }
        split("", NAMES)
    }
}

function is_generated(p,    l, n, r, hit) {
    hit = 0; n = 0
    while (n < 40 && (r = (getline l < p)) > 0) {
        n++
        if (l ~ /@generated|DO NOT EDIT|Code generated by|AUTO-GENERATED|autogenerated|This file was automatically generated/) { hit = 1; break }
    }
    close(p)
    return hit
}

function sanitize_if_bad(k, p,    save, body, r, out, high) {
    save = RS; RS = "^$"; body = ""
    r = (getline body < p)
    close(p)
    RS = save
    if (r < 0) die("cannot read " p)
    high = "[\200-\377]"
    if (body !~ high) return 0
    if (sh("iconv -f UTF-8 -t UTF-8 < " q(p) " > /dev/null 2>&1") == 0) return 0
    gsub(high, "?", body)
    out = W "/san/" k ".c"
    printf "%s", body > out
    close(out)
    return 1
}

function read_headers(    f, l, i, r) {
    f = HERE "/cg-headers.tsv"
    while ((r = (getline l < f)) > 0) {
        i = index(l, "|")
        HDR[substr(l, 1, i - 1)] = substr(l, i + 1)
    }
    if (r < 0) die("cannot read " f)
    close(f)
}

function config_args(    i, n, W_, w, defs, inc, pre, src) {
    n = split(CFLAGS_, W_, " ")
    for (i = 1; i <= n; i++) {
        w = W_[i]
        if (w ~ /^-D./) { defs = defs " " q(w); w = substr(w, 3); src = src "#define " (index(w, "=") ? substr(w, 1, index(w, "=") - 1) " " substr(w, index(w, "=") + 1) : w " 1") "\n" }
        else if (w ~ /^-I./) inc = inc " -I " q(substr(w, 3))
    }
    pre = W "/predefine"
    if (sh("command -v cc > /dev/null 2>&1") == 0) must("cc -dM -E -x c" defs " /dev/null > " q(pre), "cc -dM failed for the --cflags defines")
    else { printf "%s", src > pre; if (close(pre) != 0) die("cannot write " pre) }
    for (i = 1; i <= NROOTS; i++) inc = inc " -I " q(ROOTS[i])
    return "--predefine " q(pre) inc
}

function stage_csv(argn,    conf, cparse, p, nf, nch, k, i, n, big, bi, best, load, used, sz, cmd, d, rc, s, list, paths, f, gen, isbad, t, ver, tbl, l, r, counts, nbad, args, facts, parts, copy) {
    fresh_dir(W)
    must("rm -f " q(OUT) "/node_*.csv " q(OUT) "/rel_*.csv ", "cannot clear " OUT)
    mkdirs(W "/link"); mkdirs(W "/san")
    must("rm -f -- " q(OUT "/cg.manifest"), "cannot clear " OUT)
    find_files(argn)
    NROOTS = argn
    conf = config_args()
    cparse = ENVIRON["CG_CPARSE"] != "" ? ENVIRON["CG_CPARSE"] : HERE "/../cparse.awk"
    if (!exists(cparse)) die("parser not found: " cparse)

    nf = 0; nbad = 0
    gen = W "/gen"; touch(gen)
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (p in FOUND) {
        nf++
        FPATH[nf] = p; FREL[nf] = FOUND[p]
    }
    delete PROCINFO["sorted_in"]
    if (nf == 0) { args = ""; for (i = 1; i <= argn; i++) args = args (i > 1 ? " " : "") ROOTS[i]; die("no .c/.h files under " args) }
    for (i = 1; i <= nf; i++) {
        print i "\t" FPATH[i] "\t" FREL[i] > (W "/files")
        sz[i] = fsize(FPATH[i]) + 2000
        if (is_generated(FPATH[i])) print FPATH[i] >> gen
        isbad[i] = sanitize_if_bad(i, FPATH[i])
        nbad += isbad[i]
    }
    close(W "/files"); close(gen)

    nch = nf < 4 ? nf : 4
    for (k = 1; k <= nch; k++) {
        big = 0; bi = 0
        for (i = 1; i <= nf; i++) if (sz[i] > big && !(i in used)) { big = sz[i]; bi = i }
        if (big) { used[bi] = 1; load[k] = big; CHUNK[k, ++NIN[k]] = bi }
    }
    for (i = 1; i <= nf; i++) if (!(i in used)) {
        best = 1
        for (k = 2; k <= nch; k++) if (load[k] < load[best]) best = k
        load[best] += sz[i]
        CHUNK[best, ++NIN[best]] = i
    }
    if (nbad) log_("non-UTF-8 files parsed from a sanitized copy (high bytes become ?): " nbad)
    log_("files=" nf " processes=" JOBS " chunks=" nch)

    s = systime()
    for (k = 1; k <= nch; k++) {
        d = W "/c" k
        mkdirs(d)
        list = d ".list"; paths = d ".paths"
        for (n = 1; n <= NIN[k]; n++) {
            i = CHUNK[k, n]
            print i "\t" FPATH[i] > list
            print (isbad[i] ? W "/san/" i ".c" : FPATH[i]) > paths
        }
        close(list); close(paths)
        ast = "gawk -v BASE=" (k * 100000000) " -v LIST=" q(list) " -v ODIR=" q(d) " -v DATA=" q(HERE "/cg-data.tsv") " -f " q(HERE "/cg-ast.awk")
        events = "LC_ALL=C gawk -f " q(cparse) " -- --events --list " q(paths) " " conf " 2> " q(d ".perr")
        JOBCMD[k] = events " > " q(d "/events") " && " ast " < " q(d "/events") " 2> " q(d ".err") " && rm -f " q(d "/events")
        if (k > JOBS) CHUNKRC[k - JOBS] = close(JOBCMD[k - JOBS])
        printf "" | JOBCMD[k]
        fflush(JOBCMD[k])
    }
    rc = 0
    for (k = nch > JOBS ? nch - JOBS + 1 : 1; k <= nch; k++) CHUNKRC[k] = close(JOBCMD[k])
    for (k = 1; k <= nch; k++) if (CHUNKRC[k] != 0) rc = 1
    if (rc) {
        for (k = 1; k <= nch; k++) { tail_err(W "/c" k ".err", 20); tail_err(W "/c" k ".perr", 5) }
        die("parse stage failed")
    }
    log_("parse+ast " (systime() - s) "s")

    s = systime()
    facts = ""
    for (k = 1; k <= nch; k++) {
        facts = facts " " q(W "/c" k "/facts.tsv")
        f = W "/c" k "/n.counts"
        n = 0
        while ((r = (getline l < f)) > 0) {
            split(l, t, "\t")
            counts[t[1]] += t[2]
            parts[t[1]] = parts[t[1]] " " q(W "/c" k "/" (t[1] == "node_Ast" || t[1] == "rel_CHILD@Ast@Ast" ? t[1] ".csv" : "m." t[1]))
            n++
        }
        if (r < 0 || n < 2) die("cannot read " f)
        close(f)
    }
    read_headers()
    copy = ""
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (tbl in counts) {
        f = OUT "/" tbl ".csv"
        print header(tbl) > f
        if (close(f) != 0) die("cannot write " f)
        copy = copy (copy == "" ? "" : " && ") "cat" parts[tbl] " >> " q(f)
    }
    delete PROCINFO["sorted_in"]
    printf "" | copy
    fflush(copy)
    cmd = "gawk -v DATA=" q(HERE "/cg-data.tsv") " -v FILES=" q(W "/files") " -v GEN=" q(gen) " -f " q(HERE "/cg-link.awk") " PASS=1" facts " PASS=2" facts " > " q(W "/link/misc.tsv") " 2> " q(W "/link.err")
    rc = sh(cmd)
    if (close(copy) != 0) die("cannot assemble the parse tables")
    if (rc != 0) { tail_err(W "/link.err", 40); die("link stage failed") }
    r = ""; while ((getline l < (W "/link.err")) > 0) r = r (r == "" ? "" : "\n") l
    close(W "/link.err")
    log_(r)

    assemble(W "/link/misc.tsv", counts)
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (tbl in counts) print tbl "\t" counts[tbl] > (W "/counts")
    delete PROCINFO["sorted_in"]
    close(W "/counts")
    log_("link+assemble " (systime() - s) "s")
    r = 0
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (tbl in counts) { printf "  %-28s %d\n", tbl, counts[tbl] > "/dev/stderr"; r += counts[tbl] }
    delete PROCINFO["sorted_in"]
    printf "  %-28s %d\n", "total rows", r > "/dev/stderr"
    for (k = 1; k <= nch; k++) must("rm -rf -- " q(W "/c" k), "cannot clean chunk")
    must("rm -rf -- " q(W "/link") " " q(W "/san"), "cannot clean work")
    write_manifest(counts)
}

function header(tbl) { return (tbl in HDR) ? HDR[tbl] : ":START_ID,:END_ID" }

function write_manifest(counts,    tbl, f, tmp) {
    tmp = OUT "/cg.manifest.tmp"
    printf "" > tmp
    PROCINFO["sorted_in"] = "@ind_str_asc"
    for (tbl in counts) print tbl ".csv\t" fsize(OUT "/" tbl ".csv") > tmp
    delete PROCINFO["sorted_in"]
    if (close(tmp) != 0) die("cannot write " tmp)
    must("mv -f -- " q(tmp) " " q(OUT "/cg.manifest"), "cannot finish the csv stage")
}

function check_manifest(    f, l, r, P, n, st) {
    f = OUT "/cg.manifest"
    if (!exists(f)) die("no cg.manifest in " OUT ": the csv stage did not finish there; run -m csv")
    n = 0
    while ((r = (getline l < f)) > 0) {
        split(l, P, "\t")
        n++
        if (stat(OUT "/" P[1], st) != 0) die("incomplete CSV set in " OUT ": " P[1] " is missing")
        if (st["size"] + 0 != P[2] + 0) die("incomplete CSV set in " OUT ": " P[1] " has " st["size"] " bytes, the manifest says " P[2])
    }
    if (r < 0 || !n) die("cannot read " f)
    close(f)
}

function assemble(src, counts,    l, r, i, tbl, f) {
    while ((r = (getline l < src)) > 0) {
        i = index(l, "\t")
        tbl = substr(l, 1, i - 1)
        f = OUT "/" tbl ".csv"
        if (!(tbl in counts)) {
            print header(tbl) > f
            if (close(f) != 0) die("cannot write " f)
            counts[tbl] = 0
        }
        OPENED[tbl] = 1
        print substr(l, i + 1) >> f
        counts[tbl]++
    }
    if (r < 0) die("cannot read " src)
    close(src)
    for (tbl in OPENED) if (close(OUT "/" tbl ".csv") != 0) die("cannot write " tbl)
}

function load_registry(    f, l, r, P, n) {
    f = HERE "/cg-queries.tsv"
    n = 0
    while ((r = (getline l < f)) > 0) {
        split(l, P, "\t")
        if (P[1] == "query") continue
        QIDS[++n] = P[1]; QGRP[P[1]] = P[2]
        if (P[3] == "") UNSUPPORTED = UNSUPPORTED " " P[1]
    }
    if (r < 0) die("cannot read " f)
    close(f)
    return n
}

function unit_cmd(u, ids,    base) {
    base = W "/q." u
    return "CG_IN=" q(OUT) " CG_OUT=" q(OUT "/q") " CG_STAT=" q(base ".stat") " CG_QUERIES=" q(HERE "/cg-queries.tsv") " CG_IDS=" q(ids) \
        " gawk --csv -f " q(HERE "/cg-lib.awk") " -f " q(HERE "/cg-q-ast.awk") " -f " q(HERE "/cg-q-sym.awk") " -f " q(HERE "/cg-q-graph.awk") \
        " < /dev/null 2> " q(base ".err") "; echo $? > " q(base ".rc")
}

function plan_units(n,    ng, G, W_, g, i, nu, first) {
    ng = split("ast hidden sym reach graph", G, " ")
    split("100 65 22 25 10", W_, " ")
    for (g = 1; g <= ng; g++) GWEIGHT[G[g]] = W_[g]
    for (i = 1; i <= n; i++) if (!(QGRP[QIDS[i]] in GWEIGHT)) die("query " QIDS[i] " has unknown group " QGRP[QIDS[i]])
    nu = 0
    for (g = 1; g <= ng; g++) {
        first = 0
        for (i = 1; i <= n; i++) {
            if (QGRP[QIDS[i]] != G[g]) continue
            if (PER_QUERY || !first) { UIDS[++nu] = QIDS[i]; UW[nu] = GWEIGHT[G[g]]; first = nu }
            else UIDS[first] = UIDS[first] " " QIDS[i]
        }
    }
    return nu
}

function run_units(a, b,    u, best, k, load, SLOT, nslot, watch, units, f, l, r) {
    nslot = JOBS < QSLOTS ? JOBS : QSLOTS
    if (nslot > b - a + 1) nslot = b - a + 1
    for (u = a; u <= b; u++) {
        best = 1
        for (k = 2; k <= nslot; k++) if (load[k] + 0 < load[best] + 0) best = k
        load[best] += UW[u]
        SLOT[best] = SLOT[best] (SLOT[best] == "" ? "" : "; ") unit_cmd(u, UIDS[u])
    }
    units = ""
    for (u = a; u <= b; u++) units = units " " u
    watch = "CG_WATCH=" q(W "/q.") " CG_UNITS=" q(units) " CG_TIMEOUT=" TIMEOUT " gawk -f " q(HERE "/cg-lib.awk") " < /dev/null"
    printf "" | watch
    fflush(watch)
    for (k = 1; k <= nslot; k++) { printf "" | SLOT[k]; fflush(SLOT[k]) }
    for (k = 1; k <= nslot; k++) close(SLOT[k])
    for (u = a; u <= b; u++) {
        f = W "/q." u ".rc"
        if (!exists(f)) { print "none" > f; close(f) }
    }
    if (close(watch) != 0) die("the query timeout watchdog failed")
    return nslot
}

function run_queries(    t0, n, i, j, u, first, last, more, k, nslot, res, f, l, r, P, ROWS, MS, ERRF, nok, nfail, rc, ci, loaded, rest) {
    t0 = gettimeofday()
    mkdirs(W)
    must("rm -f -- " q(W) "/q.*.stat " q(W) "/q.*.err " q(W) "/q.*.rc " q(W) "/q.*.timeout", "cannot clear " W)
    fresh_dir(OUT "/q")
    n = load_registry()
    last = plan_units(n)
    first = 1
    while (first <= last) {
        k = run_units(first, last)
        if (first == 1) nslot = k
        more = last
        for (u = first; u <= last; u++) {
            f = W "/q." u ".stat"
            loaded = 0
            while ((r = (getline l < f)) > 0) {
                split(l, P, "\t")
                if (P[1] == "@load") loaded = 1
                else if (P[1] != "@pid") { ROWS[P[1]] = P[3]; MS[P[1]] = P[4] }
            }
            close(f)
            rc = line1("cat " q(W "/q." u ".rc") " 2> /dev/null")
            k = split(UIDS[u], P, " ")
            ci = 0
            for (i = 1; i <= k && !ci; i++) if (!(P[i] in ROWS)) ci = i
            if (rc == "0" && !ci) continue
            nfail++
            log_("query process " u (exists(W "/q." u ".timeout") ? " timed out after " TIMEOUT "s" : " failed") " (rc " (rc == "" ? "none" : rc) (ci ? ", at " P[ci] : "") "): " UIDS[u])
            tail_err(W "/q." u ".err", 10)
            if (!ci) for (i = 1; i <= k; i++) { ERRF[P[i]] = W "/q." u ".err"; delete ROWS[P[i]] }
            else if (!loaded) for (i = ci; i <= k; i++) ERRF[P[i]] = W "/q." u ".err"
            else {
                ERRF[P[ci]] = W "/q." u ".err"
                rest = ""
                for (j = ci + 1; j <= k; j++) rest = rest (rest == "" ? "" : " ") P[j]
                if (rest != "") { UIDS[++more] = rest; UW[more] = UW[u] }
            }
        }
        first = last + 1
        last = more
    }
    res = OUT "/results.tsv"
    printf "query\trc\trows\tms\n" > res
    nok = 0
    for (i = 1; i <= n; i++) {
        u = QIDS[i]
        if (u in ROWS) { printf "%s\t0\t%d\t%d\n", u, ROWS[u], MS[u] > res; nok++ }
        else {
            printf "%s\t1\t0\t0\n", u > res
            f = OUT "/q/" u ".err"
            printf "" > f
            close(f)
            if (u in ERRF) cat_into(ERRF[u], f)
            close(f)
        }
    }
    if (close(res) != 0) die("cannot write " res)
    if (UNSUPPORTED != "") log_("unsupported, always 0 rows (need Layout/StructSize from a compiler):" UNSUPPORTED)
    log_(sprintf("queries %.1fs: %d ok of %d, %d processes in %d slots -> %s", gettimeofday() - t0, nok, n, last, nslot, res))
    if (nok != n || nfail) die("queries failed")
}

function parse_args(    i, a, o, v, n) {
    OUT = "./cg.out"; MODE = "csv"; JOBS = "4"; SELFTEST = 0; PER_QUERY = 0; TIMEOUT = "120"; QSLOTS = 3
    i = 1
    if (ARGV[i] == "--selftest") { SELFTEST = 1; i++ }
    for (; i < ARGC; i++) {
        a = ARGV[i]
        if (a == "--") { i++; break }
        if (a == "--per-query") { PER_QUERY = 1; continue }
        if (a == "--cflags") { if (i + 1 >= ARGC) usage(); CFLAGS_ = ARGV[++i]; continue }
        if (a !~ /^-./) break
        o = substr(a, 2, 1)
        if (index("omjt", o) == 0) usage()
        if (length(a) > 2) v = substr(a, 3)
        else { if (i + 1 >= ARGC) usage(); v = ARGV[++i] }
        if (o == "o") OUT = v; else if (o == "m") MODE = v; else if (o == "t") TIMEOUT = v; else JOBS = v
    }
    n = 0
    for (; i < ARGC; i++) ROOTS[++n] = ARGV[i]
    if (MODE !~ /^(csv|run|queries)$/) usage()
    if (JOBS !~ /^[0-9]+$/ || TIMEOUT !~ /^[1-9][0-9]*$/) usage()
    JOBS += 0
    if (JOBS < 1) usage()
    if (JOBS > 4) JOBS = 4
    return n
}

function self_path(    i, p) {
    for (i = 1; (i in PROCINFO["argv"]); i++) {
        p = PROCINFO["argv"][i]
        if (p == "--") break
        if ((p == "-f" || p == "-E") && PROCINFO["argv"][i + 1] ~ /cg-graph\.awk$/) return PROCINFO["argv"][i + 1]
    }
    return ""
}

function reexec(extra,    cmd, i, rc) {
    cmd = "LC_ALL=C exec gawk -f " q(SELF) extra " --"
    for (i = 1; i < ARGC; i++) cmd = cmd " " q(ARGV[i])
    fflush("")
    rc = system(cmd)
    finish(rc >= 256 ? 130 : rc)
}

function main(    argn, t0, s) {
    SELF = self_path()
    if (SELF == "") die("run me as: gawk -f path/to/cg-graph.awk -- ...")
    HERE = SELF
    if (!sub(/\/[^\/]*$/, "", HERE)) HERE = "."
    if (HERE !~ /^\//) HERE = ENVIRON["PWD"] "/" HERE
    if (ARGC > 1 && ARGV[1] == "--selftest" && !("cg_selftest" in FUNCTAB)) reexec(" -f " q(HERE "/cg-selftest.awk"))
    if (ENVIRON["LC_ALL"] != "C") reexec("cg_selftest" in FUNCTAB ? " -f " q(HERE "/cg-selftest.awk") : "")
    argn = parse_args()
    t0 = systime()
    mkdirs(OUT)
    OUTABS = OUT
    if (OUTABS !~ /^\//) { OUTABS = line1("cd " q(OUT) " && pwd"); if (OUTABS == "") die("cannot resolve " OUT) }
    W = OUT "/work"
    if (SELFTEST) { s = "cg_selftest"; @s(); return }
    if (MODE != "queries") {
        if (argn == 0) usage()
        stage_csv(argn)
    } else check_manifest()
    if (MODE != "csv") run_queries()
    log_("done " (systime() - t0) "s out=" OUT)
}

BEGIN { main(); finish(0) }
