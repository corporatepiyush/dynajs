function dod_records_start(    i, n, A, f) {
    REC = NNAMES ? NAMES[1] : ""
    if (REC !~ /^(remarks|padded|layouts)$/) usage(2)
    configure(OPT_ROOT, OPT_PROJECT)
    RM = (REC == "remarks"); PD = (REC == "padded"); LY = (REC == "layouts")
    n = split("ClobberedBy Callee Cost Threshold NumSpills NumReloads TotalSpillsCost TotalReloadsCost VectorizationFactor InterleaveCount", A, " ")
    NARG = n
    for (i = 1; i <= n; i++) WANT[A[i] ":"] = i
    WANT["String:"] = 0
    DOCKIND["!Passed"] = "Passed"; DOCKIND["!Missed"] = "Missed"; DOCKIND["!Analysis"] = "Analysis"
    BLANKS = "[ \t\f\v\r]"
    LEAD = "^" BLANKS "+"; TRAIL = BLANKS "+$"
    DOCLINE = "^--- !(Passed|Missed|Analysis)" BLANKS "*$"
    LOCLINE = "^[ \t]*DebugLoc:" BLANKS "*[{]" BLANKS "*File:" BLANKS "*'?[^',]+'?," BLANKS "*Line:" BLANKS "*[0-9]+"
    PYLEAD = "^[ \t\n\r\f\v\034-\037]+"; PYTRAIL = "[ \t\n\r\f\v\034-\037]+$"
    if (RM && NNAMES > 2 && (OPT_HASJOBS ? OPT_JOBS : 4) > 1) rec_parallel(OPT_HASJOBS ? OPT_JOBS : 4)
    ARGC = 1
    for (i = 2; i <= NNAMES; i++) {
        f = NAMES[i]
        ARGV[ARGC++] = substr(f, 1, 1) == "/" ? f : "./" f
    }
    if (ARGC == 1) finish(0)
    if (LY) RS = "[*][*][*] Dumping AST Record Layout"
    PADDING = ":[0-9]+:[0-9]+: warning: padding (struct|size of) '(struct |union )?[^']+' with [0-9]+ bytes? to (align '[^']+'|alignment boundary)"
    BITS[0] = ""
    rm_reset_doc()
}

function rec_parallel(jobs,    i, n, st, total, SZ, nc, c, cum, CHUNK, WEIGHT, ORDER, base, script, rows) {
    n = NNAMES - 1
    for (i = 1; i <= n; i++) {
        if (stat(NAMES[i + 1], st) < 0) die("dod_scan: cannot read " NAMES[i + 1] ": " ERRNO)
        SZ[i] = st["size"]
        total += st["size"]
    }
    nc = jobs * 4 < n ? jobs * 4 : n
    JOBDIR = capture("mktemp -d \"${TMPDIR:-.}/dodrec.XXXXXX\""); sub(/\n$/, "", JOBDIR)
    if (CAPTURE_RC != 0 || JOBDIR == "") die("dod_scan: mktemp failed")
    JOBDIR = abspath(JOBDIR)
    c = 1
    for (i = 1; i <= n; i++) {
        if (c < nc && (c in CHUNK) && cum >= total * c / nc) c++
        CHUNK[c] = CHUNK[c] " " q(NAMES[i + 1])
        cum += SZ[i]
        WEIGHT[c] += SZ[i]
    }
    base = "LC_ALL=C exec gawk -f " q(SELF) " -f " q(HERE "/dod_scan-records.awk") " -- records remarks --jobs 1 --root " q(ROOT) (OPT_HASPROJECT ? " --project " q(OPT_PROJECT) : "")
    rows = ""
    for (i = 1; i <= c; i++) {
        script = JOBDIR "/chunk." i
        print "cd " q(CWD) " && " base CHUNK[i] " > " q(script ".rows") > script
        close(script)
        rows = rows " chunk." i ".rows"
    }
    PROCINFO["sorted_in"] = "@val_num_desc"
    i = 0
    for (script in WEIGHT) ORDER[++i] = script
    delete PROCINFO["sorted_in"]
    run_stage("chunk", c, jobs, "exec ", "", ORDER)
    if (STAGE_RC != 0) die("dod_scan: a parse job failed (status " STAGE_RC ")")
    must("cd " q(JOBDIR) " && cat" rows, "cannot write the parsed rows")
    finish(0)
}

function tsv(s) {
    if (index(s, "\\")) gsub(/\\/, "\\\\", s)
    if (index(s, "\t")) gsub(/\t/, "\\t", s)
    if (index(s, "\n")) gsub(/\n/, "\\n", s)
    return s
}
function pytrim(s) { sub(PYLEAD, "", s); sub(PYTRAIL, "", s); return s }
function rootrel(p,    r, i, pre) {
    r = normpath(p)
    pre = ROOT "/"
    while ((i = index(r, pre)) > 0) r = substr(r, 1, i - 1) substr(r, i + length(pre))
    return r
}

function rm_reset_doc() {
    KIND = ""; DFILE = ""; DLINE = 0; DPASS = ""; DNAME = ""; DFUNC = ""; HASNAME = 0; MASK = 0; NSTR = 0
}

function rm_value(v) {
    sub(LEAD, "", v)
    if (substr(v, 1, 1) == "'") v = substr(v, 2)
    sub(TRAIL, "", v)
    if (substr(v, length(v)) == "'") v = substr(v, 1, length(v) - 1)
    return v
}

function rm_arg(i, v,    k) {
    k = WANT[i]
    if (k == 0) { STR[++NSTR] = "- String:" v; return }
    v = rm_value(v)
    if (index(v, "'")) return
    AV[k] = v
    MASK = or(MASK, lshift(1, k - 1))
}

function rm_arg_slow(    s, k, key) {
    s = $0
    sub(/^[ \t]*-/, "", s)
    sub(LEAD, "", s)
    k = index(s, ":")
    if (!k) return
    key = substr(s, 1, k)
    if (key in WANT) rm_arg(key, substr(s, k + 1))
}

function rm_location(    s, i, c, file, raw) {
    if (!match($0, LOCLINE)) return
    s = substr($0, 1, RLENGTH)
    i = index(s, "File:")
    s = raw = substr(s, i + 5)
    sub(LEAD, "", s)
    if (substr(s, 1, 1) == "'") s = substr(s, 2)
    c = match(s, /[',]/)
    file = substr(s, 1, c - 1)
    if (file == "") file = substr(raw, length(raw) - length(s), 1)
    s = substr(s, c)
    i = index(s, "Line:")
    s = substr(s, i + 5)
    sub(LEAD, "", s)
    DFILE = file
    DLINE = s + 0
}

function rm_text(    i, v, c, out) {
    out = ""
    for (i = 1; i <= NSTR; i++) {
        v = substr(STR[i], index(STR[i], "String:") + 7)
        sub(LEAD, "", v); sub(TRAIL, "", v)
        c = substr(v, 1, 1)
        if (length(v) >= 2 && (c == "'" || c == "\"") && substr(v, length(v)) == c) v = substr(v, 2, length(v) - 2)
        out = out v
    }
    return pytrim(out)
}

function bit_list(m,    i, s) {
    for (i = 1; i <= NARG; i++) if (and(m, lshift(1, i - 1))) s = s " " i
    BITS[m] = s
}

function rm_end_doc(    keep, fold, key, i, r, esc, nb, B) {
    if (KIND == "" || DFILE == "") return
    fold = 0
    if (DPASS == "loop-vectorize") keep = 1
    else if (DPASS == "licm") keep = fold = (KIND == "Missed")
    else if (DPASS == "gvn") keep = fold = (KIND == "Missed" && DNAME == "LoadClobbered")
    else if (DPASS == "slp-vectorizer") keep = (DFUNC != "")
    else if (DPASS == "inline") keep = (KIND == "Missed" && (DNAME == "TooCostly" || DNAME == "NeverInline") && DFUNC != "")
    else if (DPASS == "regalloc") keep = (DNAME == "LoopSpillReloadCopies")
    else keep = 0
    if (!keep) return
    if (!(DFILE in REL)) REL[DFILE] = tsv(rootrel(DFILE))
    esc = index(DPASS DFUNC, "\\") || index(DPASS DFUNC, "\t")
    key = KIND "\t" REL[DFILE] "\t" DLINE "\t" (esc ? tsv(DPASS) : DPASS) "\t" (HASNAME ? DNAME : "\\N") "\t" (DFUNC != "" ? (esc ? tsv(DFUNC) : DFUNC) : "\\N") "\t" MASK
    if (MASK) {
        if (!(MASK in BITS)) bit_list(MASK)
        nb = split(BITS[MASK], B, " ")
        for (i = 1; i <= nb; i++) key = key "\t" tsv(AV[B[i]])
    }
    key = key "\t" (DPASS == "loop-vectorize" ? tsv(rm_text()) : "")
    if (NROW && key == LASTKEY) CNT[LASTROW]++
    else if (fold && (key in FIRST)) { r = FIRST[key]; CNT[r]++; LASTROW = r }
    else {
        ROW[++NROW] = key
        CNT[NROW] = 1
        LASTROW = NROW
        if (fold) FIRST[key] = NROW
    }
    LASTKEY = key
}

function rm_end_file(    r, b) {
    rm_end_doc()
    rm_reset_doc()
    b = FILENAME
    sub(/.*\//, "", b)
    print "F\t" b
    for (r = 1; r <= NROW; r++) print CNT[r] "\t" ROW[r]
    delete ROW; delete CNT; delete FIRST
    NROW = 0; LASTKEY = ""
}

function rm_line(    c, k, p, v) {
    c = substr($0, 1, 1)
    if (c == " " || c == "\t") {
        if (KIND == "") return
        if (substr($1, 1, 1) == "-") rm_arg_slow()
        else if (DFILE == "" && index($1, "DebugLoc:") == 1) rm_location()
        return
    }
    if (c == "-") {
        if (match($0, DOCLINE)) {
            rm_end_doc()
            rm_reset_doc()
            KIND = substr($2, 2, 1) == "P" ? "Passed" : substr($2, 2, 1) == "M" ? "Missed" : "Analysis"
        } else if (KIND != "") rm_arg_slow()
        return
    }
    if (c == "." && substr($0, 1, 3) == "...") { rm_end_doc(); rm_reset_doc(); return }
    if (KIND == "") return
    if (c == "P") {
        if (match($0, "^Pass:" BLANKS "*[^ \t\f\v\r]+")) { v = substr($0, 6, RLENGTH - 5); sub(LEAD, "", v); DPASS = v }
    } else if (c == "N") {
        if (match($0, "^Name:" BLANKS "*[A-Za-z0-9_]+")) { v = substr($0, 6, RLENGTH - 5); sub(LEAD, "", v); DNAME = v; HASNAME = 1 }
    } else if (c == "F") {
        if (match($0, "^Function:" BLANKS "*'?[^' \t\f\v\r]+")) { v = substr($0, 10, RLENGTH - 9); sub(LEAD, "", v); if (substr(v, 1, 1) == "'") v = substr(v, 2); DFUNC = v }
    } else if (c == "D" && DFILE == "" && index($0, "DebugLoc:") == 1) rm_location()
}

function pd_line(l,    at, s, A, n, prefix, line, col, rest, tail, name, bytes, path, key, id, from) {
    if (!index(l, ": warning: padding ")) return
    from = 1
    if (!match(l, PADDING)) return
    if (RSTART == 1) {
        if (!match(substr(l, 2), PADDING)) return
        from = 2
    }
    at = RSTART + from - 1
    prefix = substr(l, 1, at - 1)
    rest = substr(l, at + 1, RLENGTH - 1)
    split(rest, A, ":")
    line = A[1]; col = A[2]
    tail = substr(rest, index(rest, ": warning: padding ") + 19)
    s = index(tail, "'")
    name = substr(tail, s + 1)
    rest = substr(name, index(name, "'") + 1)
    name = substr(name, 1, index(name, "'") - 1)
    if (index(name, "struct ") == 1 && length(name) > 7) name = substr(name, 8)
    else if (index(name, "union ") == 1 && length(name) > 6) name = substr(name, 7)
    bytes = substr(rest, 7) + 0
    if (!(prefix in PREL)) PREL[prefix] = rootrel(join_path(ROOT, prefix))
    path = PREL[prefix]
    key = path SUBSEP line SUBSEP col SUBSEP name
    if ((key in SEEN) || index(path, "src/") != 1) return
    SEEN[key]
    if (!(name in PID)) { PID[name] = ++NP; PNAME[NP] = name; PFILE_[NP] = path; PLINE[NP] = line + 0; PBYTES[NP] = 0; PHOLES[NP] = 0; PTAIL[NP] = 0 }
    id = PID[name]
    PBYTES[id] += bytes
    if (index(tail, "size of ") == 1) PTAIL[id] += bytes
    else PHOLES[id]++
}

function pd_record(    A, n, i) {
    if (!index($0, "\r")) { pd_line($0); return }
    n = split($0, A, /\r\n?/)
    for (i = 1; i <= n; i++) pd_line(A[i])
}

function pd_emit(    i) {
    for (i = 1; i <= NP; i++) print tsv(PNAME[i]) "\t" PBYTES[i] "\t" PHOLES[i] "\t" PTAIL[i] "\t" tsv(PFILE_[i]) "\t" PLINE[i]
}

function ly_sizeof(blk,    p, rest, b, size) {
    while ((p = index(blk, "[sizeof=")) > 0) {
        blk = substr(blk, p + 8)
        if (!match(blk, /^[0-9]+/)) continue
        size = substr(blk, 1, RLENGTH) + 0
        rest = substr(blk, RLENGTH + 1)
        b = index(rest, "]")
        if (b) rest = substr(rest, 1, b - 1)
        if (!match(rest, /align=[0-9]+/)) continue
        LYSIZE = size
        LYALIGN = substr(rest, RSTART + 6, RLENGTH - 6) + 0
        return 1
    }
    return 0
}

function ly_block(    blk, head, t, kw, name, L, n, k, l, decl, p, bitf, fields, nf, type, id) {
    blk = $0
    if (index(blk, "\r")) gsub(/\r\n?/, "\n", blk)
    match(blk, /^\n*[^\n]*/)
    head = substr(blk, 1, RLENGTH)
    sub(/^\n+/, "", head)
    if (head !~ /^[ \t\f\v]*0 \| (struct|union) .+$/) return
    t = substr(head, index(head, "0 | ") + 4)
    kw = substr(t, 1, 1) == "s" ? "struct" : "union"
    name = pytrim(substr(t, length(kw) + 2))
    if ((name in LID) || index(name, "(anonymous") || index(name, "(unnamed")) return
    if (!ly_sizeof(blk)) return
    sub(/^\n+/, "", blk)
    sub(/\n+$/, "", blk)
    n = split(blk, L, "\n")
    bitf = 0; fields = ""; nf = 0
    for (k = 2; k <= n; k++) {
        l = L[k]
        if (index(l, "[sizeof=")) break
        if (l !~ /^[ \t\f\v]*[0-9]+(:[0-9]+-[0-9]+)? \|   [^ \t\f\v]/) continue
        p = index(l, "|   ")
        if (index(substr(l, 1, p - 1), ":")) bitf = 1
        decl = pytrim(substr(l, p + 4))
        if (!match(decl, /[0-9A-Za-z_]+$/)) continue
        type = pytrim(substr(decl, 1, RSTART - 1))
        fields = fields "\t" (l + 0) "\t" tsv(type) "\t" substr(decl, RSTART)
        nf++
    }
    id = ++NL_
    LID[name] = id
    LROW[id] = tsv(name) "\t" LYSIZE "\t" LYALIGN "\t" (kw == "union") "\t" bitf "\t" nf fields
}

function ly_emit(    i) {
    for (i = 1; i <= NL_; i++) print LROW[i]
}

BEGINFILE {
    if (REC != "") {
        if (ERRNO != "") die("dod_scan: cannot read " FILENAME ": " ERRNO)
    }
}

RM {
    f = $1
    if (f == "-") {
        if (KIND != "") {
            k = $2
            if (k == "String:") STR[++NSTR] = $0
            else if (k in WANT) {
                if (NF == 3 && !index($3, "'") && $0 !~ /[\r\f\v]/) { w = WANT[k]; AV[w] = $3; MASK = or(MASK, lshift(1, w - 1)) }
                else rm_arg(k, substr($0, index($0, k) + length(k)))
            } else if (k == "" || index(k, ":") != length(k)) rm_arg_slow()
        }
        next
    }
    c = substr($0, 1, 1)
    if (c == " " || c == "\t") {
        if (KIND != "") {
            if (substr(f, 1, 1) == "-") rm_arg_slow()
            else if (DFILE == "" && index(f, "DebugLoc:") == 1) rm_location()
        }
        next
    }
    if (FNR == 1 && substr($0, length($0)) == "\r") die("dod_scan: " FILENAME " has CR line endings: not a compiler record file")
    if (f == "---" && NF == 2 && ($2 in DOCKIND) && index($0, "--- !") == 1) { if (KIND != "") { rm_end_doc(); rm_reset_doc() }; KIND = DOCKIND[$2]; next }
    if (f == "Args:") next
    if (f == "..." && c == ".") { rm_end_doc(); rm_reset_doc(); next }
    if (NF == 2 && $0 !~ /[\r\f\v]/) {
        if (f == "Pass:" && c == "P") { if (KIND != "") DPASS = $2; next }
        if (f == "Name:" && c == "N" && $2 ~ /^[A-Za-z0-9_]+$/) { if (KIND != "") { DNAME = $2; HASNAME = 1 }; next }
        if (f == "Function:" && c == "F" && !index($2, "'")) { if (KIND != "") DFUNC = $2; next }
    }
    if (f == "DebugLoc:" && c == "D" && $2 == "{" && $3 == "File:" && $5 == "Line:" && KIND != "" && DFILE == "") {
        v = substr($4, 2, length($4) - 3)
        if (v != "" && index($4, "'") == 1 && substr($4, length($4) - 1) == "'," && !index(v, "'") && !index(v, ",") && $6 ~ /^[0-9]/ && $0 !~ /[\r\f\v]/) { DFILE = v; DLINE = $6 + 0; next }
    }
    rm_line()
    next
}

PD { pd_record(); next }

LY { if (FNR > 1) ly_block(); next }

ENDFILE { if (RM && !EXITING) rm_end_file() }

END {
    if (!EXITING) {
        if (PD) pd_emit()
        if (LY) ly_emit()
    }
}
