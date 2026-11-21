function split_text(s, L,   n) {
    split("", L)
    n = split(s, L, "\n")
    if (n == 0) { n = 1; L[1] = "" }
    return n
}
function hunk_open(p, FILES, SEEN) {
    if (p != "" && !(p in SEEN)) { SEEN[p] = 1; FILES[++PH_N] = p }
    return p
}
function head_path(l,   p) {
    p = substr(l, 5)
    if (p ~ /^[ab]\//) p = substr(p, 3)
    if (index(p, "\t")) p = substr(p, 1, index(p, "\t") - 1)
    return p
}
function hunk_counts(l,   A, n, a, b) {
    if (l !~ /^@@ -[0-9]+(,[0-9]+)? \+[0-9]+(,[0-9]+)? @@/) return 0
    n = split(l, A, " ")
    a = substr(A[2], 2)
    b = substr(A[3], 2)
    H_OS = a + 0
    H_NS = b + 0
    H_RM = index(a, ",") ? substr(a, index(a, ",") + 1) + 0 : 1
    H_AD = index(b, ",") ? substr(b, index(b, ",") + 1) + 0 : 1
    return 1
}
function patch_hunks(text, FILES, PLUS, MINUS,   L, n, i, l, c, rm, ad, cur, SEEN, nb, na) {
    split("", FILES); split("", PLUS); split("", MINUS)
    PH_N = 0
    n = split_text(text, L)
    for (i = 1; i <= n; i++) {
        l = L[i]
        if (rm > 0 || ad > 0) {
            c = substr(l, 1, 1)
            if (c == "+") { if (cur != "") PLUS[cur] = PLUS[cur] substr(l, 2) "\n"; ad-- }
            else if (c == "-") { if (cur != "") MINUS[cur] = MINUS[cur] substr(l, 2) "\n"; rm-- }
            else if (c == " " || l == "") { rm--; ad-- }
            else if (c != "\\") { rm = ad = 0; i-- }
            continue
        }
        if (index(l, "diff --git ") == 1) { cur = hunk_open(match(l, / b\/.+$/) ? substr(l, RSTART + 3) : "", FILES, SEEN); continue }
        if (index(l, "--- ") == 1 && i < n && index(L[i + 1], "+++ ") == 1) {
            nb = head_path(L[i + 1])
            na = head_path(l)
            cur = hunk_open(nb != "" && nb != "/dev/null" ? nb : na, FILES, SEEN)
            i++
            continue
        }
        if (hunk_counts(l)) { rm = H_RM; ad = H_AD }
    }
    return PH_N
}
function patch_blocks(text,   L, n, i, l, c, rm, ad, cur, nb, na, b) {
    split("", PB_SEEN); split("", PB_FILE); split("", PB_OF); split("", PB_OLD); split("", PB_NOLD); split("", PB_NEW); split("", PB_NNEW); split("", PB_OS); split("", PB_NS)
    PB_NF = PB_N = 0
    n = split_text(text, L)
    for (i = 1; i <= n; i++) {
        l = L[i]
        if (rm > 0 || ad > 0) {
            c = substr(l, 1, 1)
            if (c == "+") { PB_NEW[b, ++PB_NNEW[b]] = substr(l, 2); ad-- }
            else if (c == "-") { PB_OLD[b, ++PB_NOLD[b]] = substr(l, 2); rm-- }
            else if (c == " " || l == "") { PB_OLD[b, ++PB_NOLD[b]] = substr(l, 2); PB_NEW[b, ++PB_NNEW[b]] = substr(l, 2); rm--; ad-- }
            else if (c != "\\") { rm = ad = 0; i-- }
            continue
        }
        if (index(l, "diff --git ") == 1) { cur = match(l, / b\/.+$/) ? substr(l, RSTART + 3) : ""; continue }
        if (index(l, "--- ") == 1 && i < n && index(L[i + 1], "+++ ") == 1) {
            nb = head_path(L[i + 1])
            na = head_path(l)
            cur = nb != "" && nb != "/dev/null" ? nb : na
            i++
            continue
        }
        if (cur != "" && hunk_counts(l)) {
            rm = H_RM
            ad = H_AD
            b = ++PB_N
            PB_NOLD[b] = PB_NNEW[b] = 0
            PB_OS[b] = H_OS
            PB_NS[b] = H_NS
            if (!(cur in PB_SEEN)) { PB_SEEN[cur] = 1; PB_FILE[++PB_NF] = cur }
            PB_OF[cur] = PB_OF[cur] b " "
        }
    }
}
function block_matches(LN, n, i, b, rev,   k, len) {
    len = rev ? PB_NNEW[b] : PB_NOLD[b]
    if (i < 0 || i + len > n) return 0
    for (k = 1; k <= len; k++) if (LN[i + k] != (rev ? PB_NEW[b, k] : PB_OLD[b, k]) "") return 0
    return 1
}
function apply_at(text, has, blocks, rev,   LN, n, delta, B, nb, j, b, flen, tlen, want, d, at, OUT, m, k, s) {
    n = has ? split_text(text, LN) : 0
    nb = split(blocks, B, " ")
    for (j = 1; j <= nb; j++) {
        b = B[j]
        flen = rev ? PB_NNEW[b] : PB_NOLD[b]
        tlen = rev ? PB_NOLD[b] : PB_NNEW[b]
        want = (rev ? PB_NS[b] : PB_OS[b]) - (flen ? 1 : 0) + delta
        if (want < 0) want = 0
        at = -1
        for (d = 0; at < 0 && (want - d >= 0 || want + d + flen <= n); d++) {
            if (block_matches(LN, n, want - d, b, rev)) at = want - d
            else if (d && block_matches(LN, n, want + d, b, rev)) at = want + d
        }
        if (at < 0) { APPLY_OK = 0; return "" }
        split("", OUT)
        m = 0
        for (k = 1; k <= at; k++) OUT[++m] = LN[k]
        for (k = 1; k <= tlen; k++) OUT[++m] = rev ? PB_OLD[b, k] : PB_NEW[b, k]
        for (k = at + flen + 1; k <= n; k++) OUT[++m] = LN[k]
        split("", LN)
        for (k = 1; k <= m; k++) LN[k] = OUT[k]
        n = m
        delta += tlen - flen
    }
    APPLY_OK = 1
    s = n ? LN[1] : ""
    for (k = 2; k <= n; k++) s = s "\n" LN[k]
    return s
}
function img_read(p) {
    if (IMG_MEM) { IMG_HAS = p in IMG_TREE; return IMG_HAS ? IMG_TREE[p] : "" }
    IMG_HAS = 0
    if (!exists(IMG_ROOT "/" p)) return ""
    IMG_SRC = slurp(IMG_ROOT "/" p)
    IMG_HAS = SLURP_OK
    return IMG_SRC
}
function img_add(f, haspre, pre, haspost, post, mode, from) {
    if (!(f in IM_SEEN)) { IM_SEEN[f] = 1; IM_FILE[++IM_N] = f }
    IM_HASPRE[f] = haspre
    IM_PRE[f] = haspre ? pre : ""
    IM_HASPOST[f] = haspost
    IM_POST[f] = haspost ? post : ""
    IM_MODE[f] = mode
    IM_FROM[f] = from
}
function has_line_seq(PL, n, a, b,   i) {
    for (i = 1; i < n; i++) if (PL[i] == a && PL[i + 1] ~ b) return 1
    return 0
}
function patch_images(ptext,   L, n, i, l, rf, RENFROM, hasren, ORDER, no, SEEN, F, nf, f, from, born, gone, e, k, atNew, hasNew, atOld, hasOld, base, hasBase, fwd, hasFwd, back, hasBack, FILES, PLUS, MINUS, P, M, np, nm, HAVE, A, na, ok, all_, pre, post, mode, haspre, j, B, nb, b, s) {
    split("", IM_SEEN); split("", IM_FILE); split("", IM_HASPRE); split("", IM_PRE); split("", IM_HASPOST); split("", IM_POST); split("", IM_MODE); split("", IM_FROM)
    IM_N = 0
    patch_blocks(ptext)
    n = split_text(ptext, L)
    rf = ""
    for (i = 1; i <= n; i++) {
        l = L[i]
        if (index(l, "diff --git ") == 1) { rf = ""; hasren = 0 }
        else if (index(l, "rename from ") == 1) { rf = substr(l, 13); hasren = 1 }
        else if (index(l, "rename to ") == 1 && hasren) { if (!(substr(l, 11) in RENFROM)) F[++nf] = substr(l, 11); RENFROM[substr(l, 11)] = rf }
    }
    for (i = 1; i <= PB_NF; i++) { ORDER[++no] = PB_FILE[i]; SEEN[PB_FILE[i]] = 1 }
    for (i = 1; i <= nf; i++) if (!(F[i] in SEEN)) { ORDER[++no] = F[i]; SEEN[F[i]] = 1 }
    patch_hunks(ptext, FILES, PLUS, MINUS)
    for (k = 1; k <= no; k++) {
        f = ORDER[k]
        b = (f in PB_OF) ? PB_OF[f] : ""
        from = (f in RENFROM) ? RENFROM[f] : ""
        born = gone = 0
        for (i = 1; i < n; i++) {
            if (from == "" && L[i] == "--- /dev/null") { s = L[i + 1]; sub(/\s+$/, "", s); if (s == "+++ b/" f || s == "+++ " f) born = 1 }
            if (L[i] == "--- a/" f && L[i + 1] == "+++ /dev/null") gone = 1
            if (L[i] == "diff --git a/" f " b/" f) for (j = i + 1; j <= i + 4 && j <= n; j++) if (L[j] == "+++ /dev/null") gone = 1
        }
        atNew = img_read(f)
        hasNew = IMG_HAS
        atOld = ""
        hasOld = 0
        if (from != "") { atOld = img_read(from); hasOld = IMG_HAS }
        if (from != "") { base = atOld; hasBase = hasOld }
        else if (born) { base = ""; hasBase = 0 }
        else { base = atNew; hasBase = hasNew }
        hasFwd = 0
        fwd = ""
        if (hasBase || born) { fwd = apply_at(base, hasBase, b, 0); hasFwd = APPLY_OK }
        hasBack = 0
        back = ""
        if (hasNew && !gone) { back = apply_at(atNew, 1, b, 1); hasBack = APPLY_OK }
        if (hasFwd && hasBack) {
            if (from != "") { if (hasOld) hasBack = 0 }
            else {
                split("", HAVE)
                na = split_text(atNew, A)
                for (i = 1; i <= na; i++) HAVE[A[i]] = 1
                np = split((f in PLUS) ? PLUS[f] : "", P, "\n") - 1
                nm = split((f in MINUS) ? MINUS[f] : "", M, "\n") - 1
                ok = np > 0
                for (i = 1; i <= np; i++) if (!(P[i] in HAVE)) ok = 0
                all_ = nm > 0
                for (i = 1; i <= nm; i++) if (!(M[i] in HAVE)) all_ = 0
                if (!(ok && !all_)) hasBack = 0
            }
        }
        haspre = 1
        if (hasBack) { pre = back; post = atNew; mode = "applied" }
        else if (hasFwd) { pre = base; haspre = hasBase; post = fwd; mode = "forward" }
        else {
            pre = post = ""
            nb = split(b, B, " ")
            for (j = 1; j <= nb; j++) {
                s = ""
                for (i = 1; i <= PB_NOLD[B[j]]; i++) s = s (i > 1 ? "\n" : "") PB_OLD[B[j], i]
                pre = pre (j > 1 ? "\n\n" : "") s
                s = ""
                for (i = 1; i <= PB_NNEW[B[j]]; i++) s = s (i > 1 ? "\n" : "") PB_NEW[B[j], i]
                post = post (j > 1 ? "\n\n" : "") s
            }
            mode = "hunks"
        }
        if (from != "") {
            img_add(from, haspre, pre, 0, "", mode, "")
            img_add(f, 0, "", !gone, post, mode, from)
        } else img_add(f, born ? 0 : haspre, pre, !gone, post, mode, "")
    }
}

function words6(s, SET, ORD,   P, M, n, i) {
    n = scan(s, @/[A-Za-z_][A-Za-z0-9_.-]{5,}/, P, M)
    for (i = 1; i <= n; i++) if (!(M[i] in SET)) { SET[M[i]] = 1; ORD[++W6_N] = M[i] }
}
function r6_trivial(l) { return l ~ /^\s*([{}()[\];,]*|fi|done|esac|else|then|do|\*\/|\/\*\*?|#|\/\/|break;|return;|continue;)\s*$/ }
function glob_kept(minus, w, PL, np,   key, T, nt, i, tok, j, E, ne, F, A, glob, k) {
    split(minus, A, "\t")
    key = (1 in A) ? A[1] : ""
    nt = split(minus, T, /\s+/)
    for (i = 1; i <= nt && tok == ""; i++) if (index(T[i], w)) tok = T[i]
    if (tok == "") return 0
    for (j = 1; j <= np; j++) {
        split("", A)
        split(PL[j], A, "\t")
        if (((1 in A) ? A[1] : "") != key) continue
        split("", E)
        split("", F)
        ne = split(PL[j], E, /\s+/)
        k = glob = 0
        for (i = 1; i <= ne; i++) if (E[i] != "") { F[++k] = E[i]; if (E[i] ~ /[*{]/) glob = 1 }
        if (glob && kit_in(F, k, tok)) return 1
    }
    return 0
}
function merge_guard(ptext, nmerged, MNAME, MTEXT,   i, FILES, PLUS, MINUS, nf, k, f, L, n, j, ADDED, ADDW, WAS, WASO, NOW, NOWO, HASA, PF, PP, PM, np, nm, pl, mi, main, ML, MLSET, READD, KEPT, KEPTO, s, l, key, LW, LWO, nlw, replaced, PW, PWO, x, y, qual, SEEN, who, MW, MWO, MI, MIO, nmi, w, skip, cnt, off, p, o) {
    NHIT = 0
    split("", HIT_FILE); split("", HIT_LINE); split("", HIT_BY)
    for (i = 1; i <= nmerged; i++) {
        nf = patch_hunks(MTEXT[i], FILES, PLUS, MINUS)
        for (k = 1; k <= nf; k++) {
            f = FILES[k]
            HASA[f] = 1
            np = split((f in PLUS) ? PLUS[f] : "", L, "\n") - 1
            for (j = 1; j <= np; j++) if (!r6_trivial(L[j])) ADDED[f, trim(L[j])] = MNAME[i]
            split("", WAS); split("", WASO)
            W6_N = 0
            words6((f in MINUS) ? MINUS[f] : "", WAS, WASO)
            split("", NOW); split("", NOWO)
            W6_N = 0
            words6((f in PLUS) ? PLUS[f] : "", NOW, NOWO)
            for (j = 1; j <= W6_N; j++) if (!(NOWO[j] in WAS)) ADDW[f, NOWO[j]] = MNAME[i]
        }
    }
    nf = patch_hunks(ptext, PF, PP, PM)
    for (k = 1; k <= nf; k++) {
        f = PF[k]
        if (!(f in HASA)) continue
        main = img_read(f)
        if (!IMG_HAS) continue
        split("", MLSET)
        n = split_text(main, ML)
        for (j = 1; j <= n; j++) MLSET[trim(ML[j])] = 1
        split("", pl)
        np = split((f in PP) ? PP[f] : "", pl, "\n") - 1
        split("", mi)
        nm = split((f in PM) ? PM[f] : "", mi, "\n") - 1
        split("", READD); split("", KEPT); split("", KEPTO)
        W6_N = 0
        for (j = 1; j <= np; j++) {
            READD[trim(pl[j])] = 1
            s = " " pl[j]
            gsub(/\s![^[:space:]]+/, " ", s)
            words6(s, KEPT, KEPTO)
        }
        for (j = 1; j <= nm; j++) {
            l = mi[j]
            key = trim(l)
            split("", LW); split("", LWO)
            W6_N = 0
            words6(l, LW, LWO)
            nlw = W6_N
            replaced = 0
            for (x = 1; x <= np && nlw && !replaced; x++) {
                split("", PW); split("", PWO)
                W6_N = 0
                words6(pl[x], PW, PWO)
                for (y = 1; y <= nlw; y++) if (LWO[y] in PW) replaced = 1
            }
            if (r6_trivial(l) || (key in READD) || ((f, key) in SEEN)) continue
            if (replaced) {
                qual = 0
                for (y = 1; y <= nlw && !qual; y++) { w = LWO[y]; if (!(w in KEPT) && ((f, w) in ADDW) && !glob_kept(l, w, pl, np)) qual = 1 }
                if (!qual) continue
            }
            if (((f, key) in ADDED) && (key in MLSET)) {
                SEEN[f, key] = 1
                HIT_FILE[++NHIT] = f; HIT_LINE[NHIT] = key; HIT_BY[NHIT] = ADDED[f, key]
            }
        }
        split("", MW); split("", MWO)
        W6_N = 0
        words6(main, MW, MWO)
        split("", MI); split("", MIO)
        W6_N = 0
        words6((f in PM) ? PM[f] : "", MI, MIO)
        nmi = W6_N
        for (j = 1; j <= nmi; j++) {
            w = MIO[j]
            if ((w in KEPT) || !(w in MW) || !((f, w) in ADDW)) continue
            if (w !~ /[-.\/]/) {
                cnt = off = 0
                while (cnt < 3 && (p = index(substr(main, off + 1), w))) { cnt++; off += p + length(w) - 1 }
                if (cnt > 2) continue
            }
            skip = 0
            for (x = 1; x <= nm && !skip; x++) if (index(mi[x], w) && glob_kept(mi[x], w, pl, np)) skip = 1
            for (o = 1; o <= NHIT && !skip; o++) if (HIT_FILE[o] == f && index(HIT_LINE[o], w)) skip = 1
            if (skip) continue
            HIT_FILE[++NHIT] = f; HIT_LINE[NHIT] = "word " w; HIT_BY[NHIT] = ADDW[f, w]
        }
    }
    return NHIT
}

function find_patches(dir, depth, since, skip, OUT,   NAMES, TYPES, n, i, name, p, st) {
    n = list_dir(dir, NAMES, TYPES)
    for (i = 1; i <= n; i++) {
        name = NAMES[i]
        p = dir "/" name
        if (TYPES[name] == "d" && depth < 3 && name !~ /^(src|tests|tools|deps|corpus|node_modules|logs|asan-out|sweep|\.)/) find_patches(p, depth + 1, since, skip, OUT)
        else if (TYPES[name] == "f" && name ~ /\.patch$/ && p != skip && stat(p, st) == 0 && st["mtime"] >= since) OUT[++FP_N] = p
    }
}
function sorted_patches(aw, since, skip, OUT,   n) {
    split("", OUT)
    FP_N = 0
    find_patches(aw, 0, since, skip, OUT)
    n = FP_N
    if (n) asort(OUT, OUT, "@val_str_asc")
    return n
}
function merge_tokens(name, OUT,   n, A, i, B, nb, j, t, prev, k, L, a, b, p, pre, s) {
    gsub(/\([^)]*\)/, " ", name)
    n = split(tolower(name), A, /[[:space:],]+/)
    MT_N = 0
    split("", OUT)
    for (i = 1; i <= n; i++) {
        nb = split(A[i], B, "+")
        for (j = 1; j <= nb; j++) {
            t = B[j]
            if (t == "" || t ~ /^[0-9][0-9.-]*$/) continue
            if (match(t, /\.\.[a-z]*[0-9]+$/)) {
                L = substr(t, 1, RSTART - 1)
                match(t, /[0-9]+$/)
                b = substr(t, RSTART)
                if (match(L, /[0-9]+$/)) {
                    a = substr(L, RSTART)
                    pre = substr(L, 1, RSTART - 1)
                    for (k = a + 0; k <= b + 0 && k - a < 20; k++) OUT[++MT_N] = pre k
                    prev = pre b
                    continue
                }
            }
            if (match(t, /-[0-9]+$/)) {
                L = substr(t, 1, RSTART - 1)
                b = substr(t, RSTART + 1)
                if (match(L, /[0-9]+$/)) {
                    a = substr(L, RSTART)
                    pre = substr(L, 1, RSTART - 1)
                    if (pre ~ /^[a-z][A-Za-z0-9_-]*$/ && b + 0 > a + 0) {
                        for (k = a + 0; k <= b + 0 && k - a < 20; k++) OUT[++MT_N] = pre k
                        prev = pre b
                        continue
                    }
                }
            }
            if (prev != "" && index(prev, "-") && !index(t, "-") && length(t) <= 3) { s = prev; sub(/-[^-]*$/, "", s); OUT[++MT_N] = s "-" t }
            OUT[++MT_N] = t
            prev = t
        }
    }
    return MT_N
}
function ends_with(s, t) { return length(s) >= length(t) && substr(s, length(s) - length(t) + 1) == t }
function stem_matches(stem, t,   long_) {
    long_ = length(t) >= 3
    return (long_ && stem == t) || (long_ && index(stem, t "-") == 1) || (stem ~ /[0-9]/ && ends_with(t, "-" stem)) || (long_ && ends_with(stem, "-" t))
}
function day_secs(d) { return mktime(substr(d, 1, 4) " " substr(d, 6, 2) " " substr(d, 9, 2) " 00 00 00", 1) }
function merged_rows(tsv, since,   L, n, i, C, nc, P, M, np, k, x, T, nt, toks, j, ex) {
    split("", MR_NAME); split("", MR_TOKS); split("", MR_HIT); split("", MR_PATH)
    MR_N = MR_NP = 0
    n = split(tsv, L, "\n")
    for (i = 1; i <= n; i++) {
        nc = split(L[i], C, "\t")
        if (nc < 2 || C[1] !~ /^[0-9]{4}-[0-9][0-9]-[0-9][0-9]$/ || day_secs(C[1]) < since - 86400) continue
        np = scan(L[i], @/[A-Za-z0-9_.\/-]+\.patch/, P, M)
        ex = 0
        for (k = 1; k <= np; k++) {
            x = M[k]
            while (iw(ch(L[i], P[k] + length(x))) && match(substr(x, 1, length(x) - 1), /^.*\.patch/)) x = substr(x, 1, RLENGTH)
            if (iw(ch(L[i], P[k] + length(x)))) continue
            sub(/^\.\//, "", x)
            MR_PATH[++MR_NP] = x
            ex = 1
        }
        MR_N++
        MR_NAME[MR_N] = C[2]
        nt = merge_tokens(C[2], T)
        toks = ""
        for (j = 1; j <= nt; j++) toks = toks T[j] "\n"
        MR_TOKS[MR_N] = toks
        MR_HIT[MR_N] = ex
    }
}
function is_merged(p,   stem, i, r, T, n, j, any) {
    stem = p
    sub(/^.*\//, "", stem)
    sub(/\.patch$/, "", stem)
    stem = tolower(stem)
    for (i = 1; i <= MR_NP; i++) if (p == MR_PATH[i] || ends_with(p, "/" MR_PATH[i])) return 1
    for (r = 1; r <= MR_N; r++) {
        n = split(MR_TOKS[r], T, "\n")
        for (j = 1; j < n; j++) if (stem_matches(stem, T[j])) { MR_HIT[r] = 1; any = 1; break }
    }
    return any + 0
}
function unmatched_rows(sep,   r, s, c) {
    for (r = 1; r <= MR_N; r++) if (!MR_HIT[r]) s = s (c++ ? sep : "") MR_NAME[r]
    UM_N = c + 0
    return s
}

function git_ok(dir, args) { return system(tmo(60) "git -C " shq(dir) " " args " >/dev/null 2>&1") == 0 }
function r7_apply(cand, mode, revtext, revfiles,   tmp, tree, FILES, PLUS, MINUS, nf, i, f, s, R, nr, SEEN, inc, d, DIRS, dirs, COPY, BODY, nc) {
    tmp = R7_TMP
    system("rm -rf " shq(tmp))
    if (system("mkdir -p " shq(tmp)) != 0) die("cannot create " tmp)
    write_file(tmp "/cand.patch", cand)
    if (mode == "") return git_ok(R7_ROOT, "apply --check " shq(tmp "/cand.patch"))
    if (mode == "applied") return git_ok(R7_ROOT, "apply -R --check " shq(tmp "/cand.patch"))
    tree = tmp "/tree"
    if (system("mkdir -p " shq(tree)) != 0) die("cannot create " tree)
    git_ok(tree, "init -q .")
    nf = patch_hunks(cand, FILES, PLUS, MINUS)
    nr = split(revfiles, R, "\n")
    for (i = 1; i < nr; i++) FILES[++nf] = R[i]
    for (i = 1; i <= nf; i++) {
        f = FILES[i]
        if ((f in SEEN) || !exists(R7_ROOT "/" f)) continue
        SEEN[f] = 1
        s = slurp(R7_ROOT "/" f)
        if (!SLURP_OK) continue
        d = tree "/" f
        sub(/\/[^\/]*$/, "", d)
        if (!(d in DIRS)) { DIRS[d] = 1; dirs = dirs " " shq(d) }
        COPY[++nc] = f
        BODY[nc] = s
    }
    if (dirs != "" && system("mkdir -p" dirs) != 0) die("cannot create directories under " tree)
    for (i = 1; i <= nc; i++) write_file(tree "/" COPY[i], BODY[i])
    write_file(tmp "/rev.patch", revtext)
    for (i = 1; i < nr; i++) inc = inc " " shq("--include=" R[i])
    if (!git_ok(tree, "apply -R" inc " " shq(tmp "/rev.patch"))) return 0
    return git_ok(tree, "apply --check " shq(tmp "/cand.patch"))
}
function mem_apply_text(IN, cand, rev, only, OUT,   i, k, f, ON, O, n, F, nf, s) {
    split("", OUT)
    for (k in IN) OUT[k] = IN[k]
    patch_blocks(cand)
    n = split(only, O, "\n")
    for (i = 1; i < n; i++) ON[O[i]] = 1
    for (i = 1; i <= PB_NF; i++) {
        f = PB_FILE[i]
        if (only != "" && !(f in ON)) continue
        s = mem_apply_file((f in OUT) ? OUT[f] : "", f in OUT, PB_OF[f], rev)
        if (!APPLY_OK) return 0
        OUT[f] = s
    }
    return 1
}
function mem_apply_file(text, has, blocks, rev,   LN, n, B, nb, j, b, flen, tlen, at, i, OUT, m, k, s) {
    n = has ? split_text(text, LN) : 0
    nb = split(blocks, B, " ")
    for (j = 1; j <= nb; j++) {
        b = B[j]
        flen = rev ? PB_NNEW[b] : PB_NOLD[b]
        tlen = rev ? PB_NOLD[b] : PB_NNEW[b]
        at = -1
        for (i = 0; i + flen <= n && at < 0; i++) if (block_matches(LN, n, i, b, rev)) at = i
        if (at < 0) { APPLY_OK = 0; return "" }
        split("", OUT)
        m = 0
        for (k = 1; k <= at; k++) OUT[++m] = LN[k]
        for (k = 1; k <= tlen; k++) OUT[++m] = rev ? PB_OLD[b, k] : PB_NEW[b, k]
        for (k = at + flen + 1; k <= n; k++) OUT[++m] = LN[k]
        split("", LN)
        for (k = 1; k <= m; k++) LN[k] = OUT[k]
        n = m
    }
    APPLY_OK = 1
    s = n ? LN[1] : ""
    for (k = 2; k <= n; k++) s = s "\n" LN[k]
    return s
}
function r7_test_apply(cand, mode, revtext, revfiles,   T, U, k) {
    if (!R7_MEM) return r7_apply(cand, mode, revtext, revfiles)
    if (mode == "applied") return mem_apply_text(R7_MAIN, cand, 1, "", T)
    if (mode == "") return mem_apply_text(R7_MAIN, cand, 0, "", T)
    if (!mem_apply_text(R7_MAIN, revtext, 1, revfiles, T)) return 0
    return mem_apply_text(T, cand, 0, "", U)
}
function r7_check(cand, n, MNAME, MTEXT,   FILES, PLUS, MINUS, nf, i, SET, k, mf, MF, MP, MM) {
    if (r7_test_apply(cand, "", "", "") || r7_test_apply(cand, "applied", "", "")) return ""
    nf = patch_hunks(cand, FILES, PLUS, MINUS)
    for (i = 1; i <= nf; i++) SET[FILES[i]] = 1
    for (k = 1; k <= n; k++) {
        nf = patch_hunks(MTEXT[k], MF, MP, MM)
        mf = ""
        for (i = 1; i <= nf; i++) if (MF[i] in SET) mf = mf MF[i] "\n"
        if (mf != "" && r7_test_apply(cand, "rev", MTEXT[k], mf)) return "cumulative " MNAME[k]
    }
    return "noapply"
}

function analyze_worker(root, listp, outp,   l, c, r, i, k, S, ns, s, B, nb, id, SUB, fn_) {
    JOIN_WORKER = 1
    join_reset()
    JROOT = root
    AGENT_TREE = root ~ /\/\.agent-work\/work[^\/]*$/
    split("", PATHS)
    NPATH = 0
    while ((r = (getline l < listp)) > 0) {
        split(l, c, "\t")
        if (c[1] == "F") { JF[++NJ] = c[2]; JHAVE[c[2]] = 1 }
        else if (c[1] == "P") PATHS[++NPATH] = c[2]
        else if (c[1] == "G") { HAVE_GIT = 1; if (c[2] != "") GITF[++NGIT] = c[2] }
        else if (c[1] == "O") OVR[c[2]] = c[3]
        else if (c[1] == "S") S[++ns] = c[2]
    }
    if (r < 0) die("analyze worker cannot read " listp)
    set_only("")
    build_active()
    for (i = 1; i <= ns; i++) {
        s = jraw(S[i])
        NF_ = 0
        scan_file(S[i], s)
        for (k = 1; k <= NF_; k++) printf "L\t%s\t%d\t%d\t%s\n", S[i], FF_RULE[k], FF_LINE[k], FF_SNIP[k] > outp
    }
    run_joins(JOINS_ALL)
    split("E03 E09 E06 E08", SUB, " ")
    for (i = 1; i <= NJOUT; i++) {
        split(JOUT[i], c, "\t")
        id = ID[c[1] + 0]
        if (id == "E03" || id == "E09" || id == "E06" || id == "E08") {
            for (; i <= NJOUT; i++) {
                split(JOUT[i], c, "\t")
                id = ID[c[1] + 0]
                if (id != "E03" && id != "E09" && id != "E06" && id != "E08") break
                B[id] = B[id] "J\t" JOUT[i] "\n"
            }
            for (k = 1; k <= 4; k++) printf "%s", B[SUB[k]] > outp
            i--
            continue
        }
        printf "J\t%s\n", JOUT[i] > outp
    }
    printf "E\n" > outp
    if (close(outp) != 0) die("analyze worker cannot write " outp)
    return 0
}
function side_list(side, listp, tmp,   i, f, DEL, ADDF, NA_, has, src, HAVEF, HAVEP, HAVEG, n) {
    for (i = 1; i <= IM_N; i++) {
        f = IM_FILE[i]
        has = side == "pre" ? IM_HASPRE[f] : IM_HASPOST[f]
        if (!has) DEL[f] = 1
        else {
            src = tmp "/" side "." i
            write_file(src, side == "pre" ? IM_PRE[f] : IM_POST[f])
            printf "O\t%s\t%s\n", f, src > listp
        }
    }
    for (i = 1; i <= NFILE; i++) { HAVEF[FILE[i]] = 1; if (!(FILE[i] in DEL)) printf "F\t%s\n", FILE[i] > listp }
    for (i = 1; i <= NPATH; i++) { HAVEP[PATHS[i]] = 1; if (!(PATHS[i] in DEL)) printf "P\t%s\n", PATHS[i] > listp }
    printf "G\t\n" > listp
    for (i = 1; i <= NGIT; i++) { HAVEG[GITF[i]] = 1; if (!(GITF[i] in DEL)) printf "G\t%s\n", GITF[i] > listp }
    for (i = 1; i <= IM_N; i++) {
        f = IM_FILE[i]
        if (f in DEL) continue
        if (!(f in HAVEF)) printf "F\t%s\n", f > listp
        if (!(f in HAVEP)) printf "P\t%s\n", f > listp
        if (!(f in HAVEG)) printf "G\t%s\n", f > listp
        printf "S\t%s\n", f > listp
    }
    close(listp)
}
function side_read(side, outp,   r, l, c, done_, i, f, n, RW, k, LC) {
    while ((r = (getline l < outp)) > 0) {
        split(l, c, "\t")
        if (c[1] == "L") LC[c[2]] = LC[c[2]] c[3] "\t" c[4] "\t" c[5] "\n"
        else if (c[1] == "J") { k = ++SD_NJ; SD_J[k] = c[2] "\t" c[3] "\t" c[4] "\t" c[5] "\t" c[6] }
        else done_ = 1
    }
    close(outp)
    if (r < 0 || !done_) die("the " side " analyze worker output is incomplete")
    for (f in LC) SD_LINES[f] = LC[f]
}
function side_findings(side, outp,   i, f, n, A, j, c, DEL, HAVEF, NEWF, nn) {
    split("", SD_J); split("", SD_LINES)
    SD_NJ = 0
    side_read(side, outp)
    split("", V_RULE); split("", V_FILE); split("", V_LINE); split("", V_SNIP); split("", V_SEV)
    V_N = 0
    for (i = 1; i <= IM_N; i++) if (!(side == "pre" ? IM_HASPRE[IM_FILE[i]] : IM_HASPOST[IM_FILE[i]])) DEL[IM_FILE[i]] = 1
    for (i = 1; i <= NFILE; i++) {
        f = FILE[i]
        HAVEF[f] = 1
        if (f in DEL) continue
        if (f in IM_SEEN) { side_file(f, SD_LINES[f]); continue }
        if (!(i in LR_FIRST)) continue
        for (j = LR_FIRST[i]; j < LR_FIRST[i] + LR_CNT[i]; j++) {
            V_N++
            V_RULE[V_N] = LR_RULE[j] + 0; V_FILE[V_N] = f; V_LINE[V_N] = LR_LINE[j]; V_SNIP[V_N] = LR_SNIP[j]; V_SEV[V_N] = SEV[LR_RULE[j] + 0]
        }
    }
    for (i = 1; i <= IM_N; i++) if (!(IM_FILE[i] in DEL) && !(IM_FILE[i] in HAVEF)) side_file(IM_FILE[i], SD_LINES[IM_FILE[i]])
    for (i = 1; i <= SD_NJ; i++) {
        split(SD_J[i], c, "\t")
        V_N++
        V_RULE[V_N] = c[1] + 0; V_FILE[V_N] = c[2]; V_LINE[V_N] = c[3]; V_SNIP[V_N] = c[4]; V_SEV[V_N] = c[5]
    }
}
function side_file(f, rows,   n, A, j, c) {
    if (rows == "") return
    n = split(rows, A, "\n")
    for (j = 1; j < n; j++) {
        split(A[j], c, "\t")
        V_N++
        V_RULE[V_N] = c[1] + 0; V_FILE[V_N] = f; V_LINE[V_N] = c[2]; V_SNIP[V_N] = c[3]; V_SEV[V_N] = SEV[c[1] + 0]
    }
}
function remember_pre(PRE,   KEY, i) {
    make_keys(V_N, V_RULE, V_FILE, V_SNIP, KEY)
    split("", PRE)
    for (i = 1; i <= V_N; i++) PRE[KEY[i]] = 1
}
function mark_new(PRE,   KEY, i, REN, RF) {
    for (i = 1; i <= IM_N; i++) if (IM_FROM[IM_FILE[i]] != "") REN[IM_FILE[i]] = IM_FROM[IM_FILE[i]]
    for (i = 1; i <= V_N; i++) RF[i] = (V_FILE[i] in REN) ? REN[V_FILE[i]] : V_FILE[i]
    make_keys(V_N, V_RULE, RF, V_SNIP, KEY)
    split("", NEWI)
    NNEW = 0
    for (i = 1; i <= V_N; i++) if (!(KEY[i] in PRE)) NEWI[++NNEW] = i
    return NNEW
}
function new_findings(tmp,   PRE) {
    side_findings("pre", tmp "/pre.out")
    remember_pre(PRE)
    side_findings("post", tmp "/post.out")
    return mark_new(PRE)
}
function patch_guard(dir, patchf, since_opt, root, aw, out,   t0, ptext, since, self, selfdir, F, nf, i, p, MNAME, MTEXT, nm, d, um, hits, RNAME, RTEXT, nr, r7, t8, tmp, listp, CMD, rc, bad, nline, bad8, k, modes, MC, MO, nmo, s, n8) {
    t0 = now_ms()
    if (!exists(patchf)) die("--patch: cannot read " patchf)
    ptext = slurp(patchf)
    if (!SLURP_OK) die("--patch: cannot read " patchf)
    if (since_opt != "") {
        if (since_opt !~ /^[0-9]{4}-[0-9][0-9]-[0-9][0-9]$/) die("--since wants YYYY-MM-DD")
        since = day_secs(since_opt)
    } else since = systime() - 3 * 86400
    self = substr(patchf, 1, 1) == "/" ? patchf : cwd() "/" patchf
    selfdir = self
    sub(/\/[^\/]*$/, "", selfdir)
    merged_rows(exists(aw "/merges.tsv") ? slurp(aw "/merges.tsv") : "", since)
    nf = sorted_patches(aw, since, self, F)
    for (i = 1; i <= nf; i++) {
        p = F[i]
        d = p
        sub(/\/[^\/]*$/, "", d)
        if (d == selfdir) continue
        MC["found"]++
        if (!is_merged(p)) continue
        nm++
        MNAME[nm] = index(p, aw "/") == 1 ? substr(p, length(aw) + 2) : p
        MTEXT[nm] = slurp(p)
    }
    um = unmatched_rows(" | ")
    if (UM_N) print "R6 note: " UM_N " merges.tsv row(s) since --since matched no *.patch on disk (their adds are not guarded): " um
    IMG_MEM = 0
    IMG_ROOT = root
    hits = merge_guard(ptext, nm + 0, MNAME, MTEXT)
    for (i = 1; i <= hits; i++) print "R6\t" HIT_FILE[i] "\t" u16head(HIT_LINE[i], 160) "\tadded by " HIT_BY[i]
    R7_TMP = (out != "" ? (substr(out, 1, 1) == "/" ? out : cwd() "/" out) : aw "/sweep") "/r7"
    R7_ROOT = root
    R7_MEM = 0
    nf = sorted_patches(aw, since, self, F)
    for (i = 1; i <= nf; i++) {
        if (!is_merged(F[i])) continue
        nr++
        RNAME[nr] = index(F[i], aw "/") == 1 ? substr(F[i], length(aw) + 2) : F[i]
        RTEXT[nr] = slurp(F[i])
    }
    r7 = r7_check(ptext, nr + 0, RNAME, RTEXT)
    system("rm -rf " shq(R7_TMP))
    if (r7 != "") print (index(r7, "cumulative ") == 1 ? "R7 cumulative: patch includes merged " substr(r7, 12) " (recut it against main)" : "R7 does not apply: git apply --check fails on " root " and no merged patch of the last days explains it")
    print "sweep --patch: " hits " removed line(s) that a merged patch added; " nm + 0 " merged patch(es) (of " MC["found"] + 0 " on disk, per merges.tsv) since " strftime("%Y-%m-%d", since, 1) "; " int(now_ms() - t0 + 0.5) " ms"
    fflush()
    t8 = now_ms()
    walk_all(root)
    patch_images(ptext)
    join_context(root, aw)
    tmp = (out != "" ? (substr(out, 1, 1) == "/" ? out : cwd() "/" out) : aw "/sweep") "/.patch-" PROCINFO["pid"]
    SHARD_TMP = tmp
    if (system("mkdir -p " shq(tmp)) != 0) die("cannot create " tmp)
    set_only("")
    build_active()
    split("pre post", MO, " ")
    for (i = 1; i <= 2; i++) {
        listp = tmp "/" MO[i] ".list"
        side_list(MO[i], listp, tmp)
        CMD[i] = "LC_ALL=C " awk_cmd(dir) " __analyze " shq(root) " " shq(listp) " " shq(tmp "/" MO[i] ".out")
        printf "" | CMD[i]
        fflush(CMD[i])
    }
    start_shards(root, dir, 2, "", tmp)
    for (i = 1; i <= 2; i++) {
        rc = close(CMD[i])
        if (rc != 0) bad = 1
    }
    SHARD_TMP = ""
    finish_shards_keep(2, tmp)
    if (bad) { system("rm -rf " shq(tmp)); die("an analyze worker failed") }
    n8 = new_findings(tmp)
    system("rm -rf " shq(tmp))
    for (i = 1; i <= n8; i++) {
        k = NEWI[i]
        if (V_SEV[k] != "info") bad8++
        print "R8\t" ID[V_RULE[k]] "\t" V_SEV[k] "\t" V_FILE[k] ":" V_LINE[k] "\t" u16head(V_SNIP[k], 160) "\t" u16head(HINT[V_RULE[k]], 140)
    }
    split("", MC); split("", MO)
    nmo = 0
    for (i = 1; i <= IM_N; i++) { s = IM_MODE[IM_FILE[i]]; if (!(s in MC)) MO[++nmo] = s; MC[s]++ }
    modes = ""
    for (i = 1; i <= nmo; i++) modes = modes (i > 1 ? "," : "") "\"" MO[i] "\":" MC[MO[i]]
    print "sweep --patch R8: " n8 " finding(s) the patch introduces (" bad8 + 0 " blocking, every rule and join, pre vs post image) over " IM_N " file(s) {" modes "}; " int(now_ms() - t8 + 0.5) " ms"
    return (hits || r7 != "" || bad8) ? 1 : 0
}
function rec_pairs(F, i, K, T,   n, k) {
    n = F[i] + 0
    split("", K)
    split("", T)
    for (k = 1; k <= n; k++) { K[k] = F[i + 2 * k - 1]; T[k] = F[i + 2 * k] }
    return n
}
function side_mem(side, gf, nt, TK,   i, f, k, DEL, HAVE, s) {
    join_reset()
    MEMMODE = 1
    split("", PATHS)
    NPATH = 0
    split("", MEM)
    for (i = 1; i <= nt; i++) MEM[TK[i]] = IMG_TREE[TK[i]]
    for (i = 1; i <= IM_N; i++) {
        f = IM_FILE[i]
        if (!(side == "pre" ? IM_HASPRE[f] : IM_HASPOST[f])) DEL[f] = 1
        else MEM[f] = side == "pre" ? IM_PRE[f] : IM_POST[f]
    }
    for (i = 1; i <= nt; i++) { HAVE[TK[i]] = 1; if (!(TK[i] in DEL)) JF[++NJ] = TK[i] }
    for (i = 1; i <= IM_N; i++) if (!(IM_FILE[i] in DEL) && !(IM_FILE[i] in HAVE)) JF[++NJ] = IM_FILE[i]
    HAVE_GIT = gf
    for (i = 1; i <= NJ; i++) { PATHS[++NPATH] = JF[i]; JHAVE[JF[i]] = 1; if (gf) GITF[++NGIT] = JF[i] }
    set_only("")
    build_active()
    split("", V_RULE); split("", V_FILE); split("", V_LINE); split("", V_SNIP); split("", V_SEV)
    V_N = 0
    for (i = 1; i <= NJ; i++) {
        NF_ = 0
        scan_file(JF[i], MEM[JF[i]])
        for (k = 1; k <= NF_; k++) { V_N++; V_RULE[V_N] = FF_RULE[k]; V_FILE[V_N] = JF[i]; V_LINE[V_N] = FF_LINE[k]; V_SNIP[V_N] = FF_SNIP[k] }
    }
    split("", JOUT)
    NJOUT = 0
    JOIN_WORKER = 1
    run_joins(JOINS_ALL)
    JOIN_WORKER = 0
    for (i = 1; i <= NJOUT; i++) {
        split(JOUT[i], s, "\t")
        V_N++
        V_RULE[V_N] = s[1] + 0; V_FILE[V_N] = s[2]; V_LINE[V_N] = s[3]; V_SNIP[V_N] = s[4]
    }
}
function selftest_patch(dir,   f, r, rec, F, nf, kind, name, nt, TK, TT, i, p, KEY, PRE, RF, REN, got, modes, n, MN, MT, nm, K, T, want, tsv, nmf, D, REP, RP, WANT, WANT2, RP2, B1, B2, seen, x) {
    f = dir "/sweep/fixtures-patch.dat"
    while ((r = (getline rec < f)) > 0) {
        split("", F)
        nf = split(rec, F, "\037")
        for (i = 1; i <= nf; i++) gsub(/\035/, "\n", F[i])
        kind = F[1]
        seen[kind]++
        name = F[2]
        if (kind == "r8") {
            nt = rec_pairs(F, 7, TK, TT)
            split("", IMG_TREE)
            for (i = 1; i <= nt; i++) IMG_TREE[TK[i]] = TT[i]
            IMG_MEM = 1
            patch_images(F[nf])
            side_mem("pre", F[6] + 0, nt, TK)
            remember_pre(PRE)
            side_mem("post", F[6] + 0, nt, TK)
            n = mark_new(PRE)
            got = 0
            for (i = 1; i <= n; i++) if (F[3] == "*" || ID[V_RULE[NEWI[i]]] == F[3]) got++
            modes = ""
            for (i = 1; i <= IM_N; i++) modes = modes (i > 1 ? "," : "") IM_MODE[IM_FILE[i]]
            check(got == F[4] + 0 && modes == F[5], "R8 " name ": want " F[4] " " F[3] " (" F[5] ") got " got " (" modes ")")
        } else if (kind == "r6" || kind == "r7") {
            want = F[3]
            nm = rec_pairs(F, 4, MN, MT)
            i = 5 + 2 * nm
            nt = rec_pairs(F, i, K, T)
            if (kind == "r6") {
                split("", IMG_TREE)
                for (i = 1; i <= nt; i++) IMG_TREE[K[i]] = T[i]
                IMG_MEM = 1
                got = merge_guard(F[nf], nm, MN, MT)
                check(got == want + 0, "R6 " name ": want " want " got " got)
            } else {
                split("", R7_MAIN)
                for (i = 1; i <= nt; i++) R7_MAIN[K[i]] = T[i]
                R7_MEM = 1
                got = r7_check(F[nf], nm, MN, MT)
                R7_MEM = 0
                check(got == want, "R7 " name ": want " want " got " got)
            }
        } else if (kind == "mftsv") merged_rows(F[2], day_secs("2026-11-26"))
        else if (kind == "mf") { got = is_merged(F[2]); check(got == F[3] + 0, "R6 merged filter " F[2] ": want " F[3]) }
    }
    close(f)
    IMG_MEM = 0
    check(r == 0 && seen["r8"] > 10 && seen["r6"] > 8 && seen["r7"] > 4 && seen["mf"] > 10 && seen["mftsv"] == 1, "patch fixtures incomplete in " f)
    check(unmatched_rows(",") == "never-on-disk", "R6 unmatched merges rows: " unmatched_rows(","))
    D = "diff --git a/src/core/r.c b/src/core/r.c\n--- a/src/core/r.c\n+++ b/src/core/r.c\n"
    REP = "int a;\n{\n    return 0;\n}\nint b;\n{\n    return 0;\n}\n"
    WANT = "int a;\n{\n    return 0;\n}\nint b;\n{\n    return 1;\n}\n"
    WANT2 = "int a;\nint c;\n{\n    return 0;\n}\nint b;\n{\n    return 1;\n}\n"
    patch_blocks(D "@@ -6,3 +6,3 @@\n {\n-    return 0;\n+    return 1;\n }\n")
    RP = PB_OF["src/core/r.c"]
    check(apply_at(REP, 1, RP, 0) == WANT, "applyAt: a hunk lands at its @@ line, not the first matching context")
    check(apply_at(WANT, 1, RP, 1) == REP, "applyAt: a reverse hunk lands at its @@ line")
    check(apply_at("x\n" REP, 1, RP, 0) == "x\n" WANT, "applyAt: drifted file, nearest match wins")
    patch_blocks(D "@@ -1,3 +1,4 @@\n int a;\n+int c;\n {\n     return 0;\n@@ -6,3 +7,3 @@\n {\n-    return 0;\n+    return 1;\n }\n")
    RP2 = PB_OF["src/core/r.c"]
    check(apply_at(REP, 1, RP2, 0) == WANT2, "applyAt: the second hunk is offset by the first")
    check(apply_at(WANT2, 1, RP2, 1) == REP, "applyAt: reverse of two hunks")
    check(run_one("G01", "tools/sweep/rules.awk", "dynajsc\n") == 0 && run_one("G01", "tools/other.awk", "dynajsc\n") == 1, "G01 exempts the sweep's own sources only")
    join_reset()
}
