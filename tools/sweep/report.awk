function tmo(secs,   c, l) {
    if (!TMO_HAVE) {
        c = "command -v timeout || command -v gtimeout || command -v uu-timeout"
        if ((c | getline l) > 0) TMO_BIN = l
        close(c)
        TMO_HAVE = 1
    }
    return TMO_BIN != "" ? shq(TMO_BIN) " " secs " " : ""
}
function cmd_lines(cmd, OUT,   l, n, r) {
    split("", OUT)
    while ((r = (cmd | getline l)) > 0) OUT[++n] = l
    CMD_RC = close(cmd)
    if (r < 0) CMD_RC = -1
    return n + 0
}
function file_text(p,   s) {
    if (!exists(p)) { FT_OK = 0; return "" }
    s = slurp(p)
    FT_OK = SLURP_OK
    return s
}
function mtime_of(p,   st) { return stat(p, st) == 0 ? st["mtime"] : 0 }
function days_of(d) { return int(mktime(substr(d, 1, 4) " " substr(d, 6, 2) " " substr(d, 9, 2) " 00 00 00", 1) / 86400) }
function find_date(s,   off, p) {
    off = 0
    while (match(substr(s, off + 1), /20[0-9][0-9]-[0-9][0-9]-[0-9][0-9]/)) {
        p = off + RSTART
        if (wb(s, p) && !iw(ch(s, p + 10))) return substr(s, p, 10)
        off = p
    }
    return ""
}
function issues_after_queue(text, horizon, OUTL_, OUTT,   L, n, i, q, end, max, d, rest, p, k) {
    split("", OUTL_)
    split("", OUTT)
    n = split(text, L, "\n")
    for (i = 1; i <= n && !q; i++) if (L[i] ~ /^## QUEUE($|[^A-Za-z0-9_])/) q = i
    if (!q) return 0
    for (i = q + 1; i <= n && !end; i++) if (L[i] ~ /^## /) end = i
    if (!end) return 0
    for (i = 1; i <= n; i++) {
        rest = L[i]
        while ((d = find_date(rest)) != "") {
            if (days_of(d) > max) max = days_of(d)
            p = index(rest, d)
            rest = substr(rest, p + 10)
        }
    }
    for (i = end; i <= n; i++) {
        if (L[i] !~ /^(#{2,3} |[A-Z][A-Z0-9 -]{2,}:)/) continue
        d = find_date(L[i])
        if (d != "" && days_of(d) >= max - horizon) { OUTL_[++k] = i; OUTT[k] = u16head(L[i], 110) }
    }
    return k + 0
}
function st_add(s) { ST[++NST] = s }
function count_rows(p,   t, L, n, i, c) {
    t = file_text(p)
    if (!FT_OK) return "missing"
    n = split(t, L, "\n")
    for (i = 1; i <= n; i++) if (L[i] != "" && substr(L[i], 1, 1) != "#") c++
    return c + 0
}
function patches_scan(aw, d, depth, mm,   NAMES, TYPES, n, i, name, p) {
    n = list_dir(d, NAMES, TYPES)
    for (i = 1; i <= n; i++) {
        name = NAMES[i]
        p = d "/" name
        if (TYPES[name] == "d" && depth < 2 && name !~ /^(\.git|\.obj|src|tests|tools|logs|bench|examples|asan-out|corpus|node_modules)/) patches_scan(aw, p, depth + 1, mm)
        else if (TYPES[name] == "f" && name ~ /\.patch$/ && mtime_of(p) > mm) PATS[++NPATS] = substr(p, length(aw) + 2)
    }
}
function status_report(root, aw,   t, q, e, sec, L, n, i, heads, hn, AL, AT, ap, s, rows, nr, R, cnt, order, no, k, best, C, lp, led, last, LO, nlo, c, failed, nf, mm, NAMES, TYPES, nn, d, G, ng, u, files, fn_, seen, hits, key, KO, nko, OUT, no2, on, procs, np, lg, p, ls, pick, BK) {
    NST = 0
    split("", ST)
    t = file_text(aw "/ISSUES.md")
    if (t != "") {
        q = index(t, "## QUEUE")
        sec = ""
        if (q) {
            e = index(substr(t, q + 5), "\n## ")
            sec = e ? substr(t, q, e + 4) : substr(t, q)
        }
        n = split(sec, L, "\n")
        for (i = 1; i <= n && hn < 15; i++) if (index(L[i], "### ") == 1) heads[++hn] = L[i]
        st_add("QUEUE (first " hn + 0 " headings, ISSUES.md):")
        for (i = 1; i <= hn; i++) st_add("  " u16head(substr(heads[i], 5), 146))
        ap = issues_after_queue(t, 2, AL, AT)
        s = ""
        for (i = 1; i <= ap && i <= 3; i++) s = s (i > 1 ? "; " : "") "L" AL[i] " " u16head(AT[i], 50)
        st_add("ISSUES appended after QUEUE (recent; belong inside it): " (ap ? ap " (" s ")" : "none"))
    } else st_add("QUEUE: ISSUES.md not found under " aw)
    t = file_text(aw "/merges.tsv")
    if (t != "") {
        n = split(trim(t), L, "\n")
        for (i = 1; i <= n; i++) if (L[i] != "" && L[i] !~ /^date\t/) R[++nr] = L[i]
        st_add("last merges:")
        for (i = nr > 5 ? nr - 4 : 1; i <= nr; i++) st_add("  " u16head(R[i], 150))
    }
    t = file_text(aw "/bugs.tsv")
    if (t != "") {
        n = split(trim(t), L, "\n")
        for (i = 2; i <= n; i++) {
            split("", C)
            split(L[i], C, "\t")
            k = (2 in C) && C[2] != "" ? C[2] : "?"
            k = trim(k)
            if (!(k in cnt)) order[++no] = k
            cnt[k]++
        }
        split("", R)
        for (i = 1; i <= no; i++) R[i] = sprintf("%09d\001%09d\001%s", 999999999 - cnt[order[i]], i, order[i])
        s = ""
        if (no) asort(R, R, "@val_str_asc")
        for (i = 1; i <= no; i++) { split(R[i], BK, "\001"); s = s (i > 1 ? ", " : "") BK[3] " " cnt[BK[3]] }
        st_add("bugs.tsv by found-by: " s)
    }
    split(aw "/manual-run/ledger.tsv\001" root "/logs/run2/ledger.tsv", lp, "\001")
    for (k = 1; k <= 2; k++) {
        t = file_text(lp[k])
        if (t == "") continue
        split("", last); split("", LO)
        nlo = 0
        n = split(t, L, "\n")
        for (i = 1; i <= n; i++) {
            c = split(L[i], C, "\t")
            if (c >= 2 && C[1] != "" && C[1] != "suite") { if (!(C[1] in last)) LO[++nlo] = C[1]; last[C[1]] = C[2] }
        }
        failed = ""
        nf = 0
        for (i = 1; i <= nlo; i++) if (last[LO[i]] != "0") { if (++nf <= 10) failed = failed (nf > 1 ? ", " : "") LO[i] " rc=" last[LO[i]] }
        s = lp[k]
        if ((i = index(s, root "/"))) s = substr(s, 1, i - 1) substr(s, i + length(root) + 1)
        st_add("ledger " s ": " nlo + 0 " suites, last row failed: " (nf ? failed (nf > 10 ? " +" nf - 10 : "") : "none"))
    }
    mm = mtime_of(aw "/merges.tsv")
    NPATS = 0
    if (mm) patches_scan(aw, aw, 0, mm)
    s = ""
    for (i = 1; i <= NPATS && i <= 8; i++) s = s (i > 1 ? " " : "") PATS[i]
    st_add("patches newer than last merge: " (NPATS ? s (NPATS > 8 ? " +" NPATS - 8 : "") : "none"))
    n = cmd_lines(tmo(5) "git -C " shq(root) " status --porcelain 2>/dev/null", L)
    if (CMD_RC == 0) {
        split("", cnt); split("", order)
        no = 0
        for (i = 1; i <= n; i++) {
            if (L[i] == "") continue
            k = trim(substr(L[i], 1, 2))
            if (k == "") k = "?"
            if (!(k in cnt)) order[++no] = k
            cnt[k]++
        }
        s = ""
        for (i = 1; i <= no; i++) s = s (i > 1 ? ", " : "") order[i] " " cnt[order[i]]
        st_add("git status: " (no ? s : "clean"))
    }
    nn = list_dir(aw, NAMES, TYPES)
    hits = ""
    for (k = 1; k <= nn; k++) {
        if (TYPES[NAMES[k]] != "d" || NAMES[k] !~ /^work/) continue
        d = aw "/" NAMES[k]
        if (!exists(d "/.git")) continue
        split("", seen)
        nf = 0
        files = ""
        ng = cmd_lines(tmo(5) "git -C " shq(d) " grep -l -E '^(<<<<<<< |=======$|>>>>>>> )' -- . 2>/dev/null", G)
        if (CMD_RC != 0) ng = 0
        for (i = 1; i <= ng; i++) if (G[i] != "" && !(G[i] in seen)) { seen[G[i]] = 1; if (++nf <= 4) files = files (nf > 1 ? " " : "") G[i] }
        ng = cmd_lines(tmo(5) "git -C " shq(d) " diff --name-only --diff-filter=U 2>/dev/null", G)
        if (CMD_RC != 0) ng = 0
        for (i = 1; i <= ng; i++) if (G[i] != "" && !(G[i] in seen)) { seen[G[i]] = 1; if (++nf <= 4) files = files (nf > 1 ? " " : "") G[i] }
        if (nf) hits = hits (hits == "" ? "" : "; ") NAMES[k] ": " files (nf > 4 ? " +" nf - 4 : "")
    }
    st_add("conflict markers in .agent-work/work*: " (hits != "" ? hits : "none"))
    n = cmd_lines(tmo(5) "launchctl list 2>/dev/null", L)
    if (CMD_RC == 0) {
        s = ""
        for (i = 1; i <= n; i++) if (L[i] ~ /homebrew\.mxcl\./ && L[i] ~ /^[0-9]/) { on = L[i]; sub(/.*homebrew\.mxcl\./, "", on); s = s (s == "" ? "" : ", ") on }
        st_add("brew services running: " (s != "" ? s : "none"))
    }
    n = cmd_lines(tmo(5) "pgrep -fl 'redis-server|postgres|sshd -D|/sshd |sleep [0-9]' 2>/dev/null", L)
    s = ""
    np = 0
    for (i = 1; i <= n; i++) if (L[i] != "" && L[i] !~ /pgrep/) { if (++np <= 4) s = s (np > 1 ? "; " : "") u16head(L[i], 60) }
    st_add("stray processes: " (np ? np " (" s ")" : "none"))
    st_add("defects baseline rows: tree " count_rows(root "/tools/defects-baseline.tsv") ", ref " count_rows(aw "/defects-baseline.ref.tsv"))
    nn = list_dir(aw "/static", NAMES, TYPES)
    for (k = 1; k <= nn; k++) {
        s = NAMES[k]
        if (TYPES[s] != "f" || s !~ /\.log$/ || s !~ /^(static-checks|defects-scan|dod_scan|no-comments|hardening)/) continue
        p = aw "/static/" s
        t = trim(file_text(p))
        n = split(t, L, "\n")
        ls = n && L[n] != "" ? L[n] : "(empty)"
        sub(/\.log$/, "", s)
        st_add("  " s " (" int((systime() - mtime_of(p)) / 3600 + 0.5) "h): " u16head(ls, 110))
    }
}

function jstr(s) {
    gsub(/\\/, "\\\\", s)
    gsub(/"/, "\\\"", s)
    gsub(/\n/, "\\n", s)
    gsub(/\t/, "\\t", s)
    gsub(/\r/, "\\r", s)
    if (s ~ /[\001-\037]/) gsub(/[\001-\037]/, " ", s)
    return "\"" s "\""
}
function jarr(A, n, ind,   i, s, pad) {
    if (!n) return "[]"
    pad = ind " "
    for (i = 1; i <= n; i++) s = s (i > 1 ? "," : "") "\n" pad A[i]
    return "[" s "\n" ind "]"
}
function jobj(A, n, ind,   s) {
    s = jarr(A, n, ind)
    if (s == "[]") return "{}"
    return "{" substr(s, 2, length(s) - 2) "}"
}
function jpair(k, v) { return jstr(k) ": " v }
function sweep_json(path, full, ms, nfind, nnew, note, CNT, PREVC,   T, nt, P, np, E, ne, R, nr, r, F, M, nm, AO, na, i, k, C, nc, V, nv, o, ST_, X, nx) {
    for (i = 1; i <= NPHASE; i++) {
        split("", X)
        X[1] = jstr(PH_NAME[i]); X[2] = int(PH_MS[i] + 0.5)
        P[++np] = jarr(X, 2, "  ")
    }
    na = 0
    for (k in JTIME) T[++nt] = sprintf("%012d\001%s", int(JTIME[k] + 0.5), k)
    for (k in RTIME) T[++nt] = sprintf("%012d\001%s", int(RTIME[k] + 0.5), k)
    if (nt) asort(T, T, "@val_str_desc")
    for (i = 1; i <= nt; i++) {
        split(T[i], C, "\001")
        split("", X)
        X[1] = jstr(C[2]); X[2] = C[1] + 0
        E[++ne] = jarr(X, 2, "  ")
    }
    for (r = 1; r <= NRULE; r++) {
        split("", V)
        V[1] = jpair("id", jstr(ID[r])); V[2] = jpair("cat", jstr(CAT[r])); V[3] = jpair("sev", jstr(SEV[r])); V[4] = jpair("name", jstr(NAME[r])); V[5] = jpair("count", CNT[r] + 0)
        V[6] = jpair("delta", (ID[r] in PREVC) ? CNT[r] - PREVC[ID[r]] : "null")
        R[++nr] = jobj(V, 6, "  ")
    }
    for (i = 1; i <= METRIC_N; i++) {
        split("", V)
        V[1] = jpair("any", MET_ANY[i]); V[2] = jpair("object", MET_OBJ[i])
        M[++nm] = jpair(MET_NAME[i], jobj(V, 2, "   "))
    }
    split("", F)
    F[++na] = jpair("anyObject", jobj(M, nm, "  "))
    if (MF_HAVE) { split("", V); V[1] = jpair("sync", MF_SYNC); V[2] = jpair("async", MF_ASYNC); F[++na] = jpair("file", jobj(V, 2, "  ")) }
    else F[++na] = jpair("file", "null")
    o[++k] = ""
    k = 0
    split("", o)
    o[++k] = jpair("version", 1)
    o[++k] = jpair("at", jstr(strftime("%Y-%m-%dT%H:%M:%S.000Z", systime(), 1)))
    o[++k] = jpair("full", full ? "true" : "false")
    o[++k] = jpair("ms", int(ms))
    o[++k] = jpair("phases", jarr(P, np, " "))
    o[++k] = jpair("files", NFILE)
    o[++k] = jpair("bytes", UNITS_TOTAL + 0)
    o[++k] = jpair("skippedBig", BIG)
    o[++k] = jpair("timing", jarr(E, ne, " "))
    o[++k] = jpair("findings", nfind)
    o[++k] = jpair("new", nnew)
    o[++k] = jpair("baseline", jstr(note))
    o[++k] = jpair("rules", jarr(R, nr, " "))
    o[++k] = jpair("metrics", jobj(F, na, " "))
    if (HAVE_R18) {
        split("module testFiles hostile nul limits mallocfail gc interrupt fuzz gaps", C, " ")
        split("", X)
        for (i = 1; i <= 10; i++) X[i] = jstr(C[i])
        split("", V)
        V[1] = jpair("cols", jarr(X, 10, "  "))
        split("", E)
        for (i = 1; i <= R18_N; i++) {
            split(R18_ROW[i], C, "\t")
            split("", X)
            X[1] = jstr(C[1])
            for (r = 2; r <= 9; r++) X[r] = C[r] + 0
            X[10] = jstr(C[10])
            E[i] = jarr(X, 10, "   ")
        }
        V[2] = jpair("rows", jarr(E, R18_N, "  "))
        o[++k] = jpair("rule18", jobj(V, 2, " "))
    } else o[++k] = jpair("rule18", "null")
    split("", X)
    for (i = 1; i <= NST; i++) X[i] = jstr(ST[i])
    o[++k] = jpair("status", jarr(X, NST, " "))
    write_file(path, jobj(o, k, "") "\n")
}
function newest_list(root, nd, DELTA, OUT,   i, n, files, FL, nf, cmd, L, nl, p, seen, NEW, nn, k, f, used, sp) {
    for (i = 1; i <= nd; i++) { OUT[++nn] = DELTA[i]; used[DELTA[i]] = 1 }
    if (nn < 10) {
        for (i = 1; i <= NS; i++) if (!(S_FILE[i] in seen)) { seen[S_FILE[i]] = ++nf; FL[nf] = S_FILE[i] }
        cmd = ""
        for (i = 1; i <= nf; i++) cmd = cmd " " shq(FL[i])
        if (nf) {
            nl = cmd_lines("cd " shq(root) " && { " tmo(5) "stat -c '%.9Y %n' --" cmd " 2>/dev/null || " tmo(5) "stat -f '%Fm %N' --" cmd " 2>/dev/null; }", L)
            split("", NEW)
            for (i = 1; i <= nl; i++) {
                sp = index(L[i], " ")
                p = substr(L[i], sp + 1)
                if (p in seen) NEW[p] = substr(L[i], 1, sp - 1)
            }
            split("", L)
            for (i = 1; i <= nf; i++) L[i] = sprintf("%030.9f\001%09d\001%s", NEW[FL[i]] + 0, 999999999 - i, FL[i])
            asort(L, L, "@val_str_desc")
            for (k = 1; k <= nf && k <= 10; k++) {
                split(L[k], f, "\001")
                for (i = 1; i <= NS; i++) {
                    if (S_FILE[i] != f[3] || nn >= 10 || (i in used)) continue
                    OUT[++nn] = i
                    used[i] = 1
                }
            }
        }
    }
    return nn > 10 ? 10 : nn + 0
}
function write_samples(path, root, want,   r, i, nf, FL, SEEN, LST, CNT, depth, more, pick, np, k, s, ns, file_, TXT, L, nl, h, a, b, out, A, na) {
    for (r = 1; r <= NRULE; r++) {
        split("", SEEN); split("", FL); split("", LST); split("", CNT); split("", pick)
        nf = h = np = 0
        for (i = 1; i <= NS; i++) {
            if (S_RULE[i] != r) continue
            h++
            if (!(S_FILE[i] in SEEN)) { SEEN[S_FILE[i]] = ++nf; FL[nf] = S_FILE[i] }
            k = SEEN[S_FILE[i]]
            LST[k, ++CNT[k]] = i
        }
        if (!h) continue
        for (depth = 1; np < want; depth++) {
            more = 0
            for (k = 1; k <= nf; k++) if (CNT[k] >= depth) more = 1
            if (!more) break
            for (k = 1; k <= nf; k++) if (CNT[k] >= depth && np < want) pick[++np] = LST[k, depth]
        }
        out = out "==== " ID[r] " " NAME[r] " (" h " hits, " nf " files)\n"
        for (k = 1; k <= np; k++) {
            i = pick[k]
            out = out "--- " S_FILE[i] ":" S_LINE[i] "  " u16head(S_SNIP[i], 160) "\n"
            file_ = S_FILE[i]
            if (!(file_ in JHAVE)) continue
            s = slurp(root "/" file_)
            na = split_text(s, A)
            a = S_LINE[i] - 2 > 0 ? S_LINE[i] - 2 : 0
            b = na < S_LINE[i] + 1 ? na : S_LINE[i] + 1
            for (ns = a; ns < b; ns++) out = out (ns == S_LINE[i] - 1 ? ">" : " ") sprintf("%5d", ns + 1) " " u16head(A[ns + 1], 150) "\n"
        }
    }
    write_file(path, out == "" ? "\n" : out)
}
