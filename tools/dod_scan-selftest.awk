function st_check(ok, what,    t) {
    say("  " (ok ? "ok  " : "FAIL") " " what)
    if (!ok) { STBAD++; if (STLAST != "") say(STLAST) }
}
function st_run(args,    out) {
    out = capture("gawk -f " q(SELF) " -- " args " 2>&1")
    STRC = CAPTURE_RC
    STLAST = "      rc=" STRC " output: " out
    return out
}
function st_remarks(extra, out) { return st_run("remarks --root " q(STD) " --project " q(STD "/p.json") " --out " q(out == "" ? STD "/out" : out) " " extra) }
function st_has(s, sub_) { return index(s, sub_) > 0 }
function st_done(s, compiled, unchanged, failed) { return st_has(s, "remarks: done, " compiled " compiled, " unchanged " unchanged, " failed " failed\n") }
function st_loop(n) { return "void " n "(int* o, const int* a, int n, int k) { for (int i = 0; i < n; i++) o[i] = a[i] / k; }\n" }
function st_count(cmd,    s) { s = capture(cmd); return s + 0 }

function st_units(    J, A, n) {
    st_check(normpath("/a/./b/../c//d") == "/a/c/d" && normpath("../x/..") == ".." && normpath("/..") == "/" && normpath("") == ".", "unit: normpath collapses . .. and doubled slashes")
    st_check(relpath("/a/b/c", "/a/d") == "../b/c" && relpath("/a", "/a") == ".", "unit: relpath")
    n = shlex_split("cc -DA='x y' -DB=\"q\\\"r\" a\\ b '' \"\\n\"", A)
    st_check(n == 6 && A[1] == "cc" && A[2] == "-DA=x y" && A[3] == "-DB=q\"r" && A[4] == "a b" && A[5] == "" && A[6] == "\\n", "unit: shell word splitting (quotes, escapes, empty word)")
    st_check(json_parse("{\"a\": [1, -2.5e3, true, null, {\"b\\u0041\\n\": \"\\u00e9\\ud83d\\ude00\"}], \"\": {}}", J) && J["n", "$" SUBSEP "a"] == 5 && jv(J, "$" SUBSEP "a" SUBSEP 5 SUBSEP "bA\n") == "\303\251\360\237\230\200" && jtype(J, "$" SUBSEP "a" SUBSEP 4) == "null", "unit: JSON nesting, escapes, surrogate pair, empty key")
    st_check(!json_parse("{\"a\":}", J) && !json_parse("[1,]", J) && !json_parse("{} x", J) && !json_parse("[1 2]", J) && !json_parse("", J) && !json_parse("{\"a\" 1}", J) && !json_parse("\"open", J), "unit: malformed JSON is rejected")
    st_check(json_parse(json_quote("a\"b\\c\nd\001e\tf"), J) && jv(J, "$") == "a\"b\\c\nd\001e\tf", "unit: JSON quote and parse round trip")
}

function st_cache(    o, s, key) {
    must("mkdir -p " q(STD "/src"), "mkdir")
    write_text(STD "/src/h.h", "struct pad_h { char a; long b; char c; };\nstatic inline " st_loop("in_h"))
    write_text(STD "/src/inc.c", "#include \"h.h\"\nstruct pad_h g;\n" st_loop("in_inc") "void use(int* o, const int* a, int n, int k) { in_h(o, a, n, k); }\n")
    write_text(STD "/src/alone.c", st_loop("in_alone"))
    write_text(STD "/src/skip.inc.c", st_loop("skipped"))
    write_text(STD "/p.json", "{}")
    o = STD "/out"
    s = st_remarks("", "")
    st_check(STRC == 0 && st_done(s, 2, 0, 0) && st_has(s, "compile commands: none found; compiling 2 sources with ") && st_has(s, "remarks: 2 of 2 translation units, 2 at a time, nice 19, passes loop-vectorize|licm|gvn|regalloc|slp-vectorizer|inline\n"), "cache: first run compiles every translation unit")
    st_check(!exists(o "/src_skip.inc.c.opt.yaml"), "commands: .inc.c files are not compiled on their own")
    st_check(st_has(slurp(o "/src_inc.c.opt.yaml"), "--- !") && st_has(slurp(o "/src_inc.c.padded"), "warning: padding") && st_has(slurp(o "/src_inc.c.layout"), "pad_h"), "cache: opt.yaml, padded and layout are written")
    st_check(st_has(slurp(o "/src_inc.c.key"), "\"" STD "/src/h.h\",\""), "cache: the key records the header with its hash")
    st_check(st_count("ls -a " q(o) " | grep -c '\\.part\\.\\|^\\.remarks'") == 0, "cache: no part files or job directory remain")
    s = st_remarks("", "")
    st_check(STRC == 0 && st_done(s, 0, 2, 0), "cache: an unchanged tree recompiles nothing")
    s = st_remarks(q(STD "/src/h.h"), "")
    st_check(st_has(s, "remarks: 1 of 2 translation units") && st_done(s, 0, 1, 0), "files: a header selects its includers")
    s = st_remarks(q(STD "/src/alone.c"), "")
    st_check(st_has(s, "remarks: 1 of 2 translation units"), "files: a source selects only itself")
    write_text(STD "/src/h.h", slurp(STD "/src/h.h") "struct pad_h2 { char a; long b; char c; };\n")
    s = st_remarks("", "")
    st_check(st_done(s, 1, 1, 0), "cache: a header edit recompiles only its includers")
    write_text(STD "/src/m.h", "static inline " st_loop("in_m"))
    write_text(STD "/src/alone.c", "#define HDR \"m.h\"\n#include HDR\n" st_loop("in_alone"))
    st_remarks("", "")
    s = st_remarks(q(STD "/src/m.h"), "")
    st_check(st_has(s, "remarks: 1 of 2 translation units") && st_done(s, 0, 1, 0), "files: a macro include is found from recorded dependencies")
    must("rm " q(o "/src_inc.c.layout"), "rm")
    s = st_remarks("", "")
    st_check(st_done(s, 1, 1, 0), "cache: a missing output recompiles that unit")
    write_text(o "/src_inc.c.key", "{not json")
    s = st_remarks("", "")
    st_check(st_done(s, 1, 1, 0) && st_has(slurp(o "/src_inc.c.key"), "{\"sig\":"), "cache: a corrupt key recompiles and is rewritten")
    write_text(STD "/p.json", "{\"harden\": {\"flags\": [\"-DDOD_FLAG_CHANGE\"]}}")
    s = st_remarks("", "")
    st_check(st_done(s, 2, 0, 0), "cache: a compile flag change recompiles")
    write_text(STD "/src/f.h", "static inline " st_loop("in_f"))
    write_text(STD "/p.json", "{\"harden\": {\"flags\": [\"-include\", " json_quote(STD "/src/f.h") "]}}")
    s = st_remarks(q(STD "/src/f.h"), STD "/fresh")
    st_check(st_done(s, 2, 0, 0), "files: a force-included header selects every unit on the first run")
    write_text(STD "/src/ci.h", "static inline " st_loop("in_ci"))
    write_text(STD "/src/ci.c", st_loop("in_ci_unit"))
    write_text(STD "/compile_commands.json", "[{\"file\": \"src/ci.c\", \"directory\": " json_quote(STD) ", \"arguments\": [\"clang\", \"-include\", \"src/ci.h\", \"-c\", \"src/ci.c\"]}, {\"file\": \"src/alone.c\", \"directory\": " json_quote(STD) ", \"arguments\": [\"clang\", \"-c\", \"src/alone.c\"]}]")
    s = st_remarks(q(STD "/src/ci.h"), STD "/ci-out")
    st_check(STRC == 0 && st_has(s, "remarks: 1 of 2 translation units") && st_done(s, 1, 0, 0) && exists(STD "/ci-out/src_ci.c.opt.yaml"), "files: a header forced in by a unit's own command selects that unit")
    must("rm " q(STD "/compile_commands.json") " " q(STD "/src/ci.c") " " q(STD "/src/ci.h"), "rm")
    write_text(STD "/p.json", "{}")
    st_remarks("", "")
    s = st_remarks("--no-cache", "")
    st_check(st_done(s, 2, 0, 0), "cache: --no-cache recompiles everything")
}

function st_errors(    s, o) {
    o = STD "/out"
    write_text(STD "/src/bad.c", "int f(void) { return nope_undeclared; }\n")
    s = st_remarks("", "")
    st_check(STRC == 1 && st_has(s, "  FAIL " STD "/src/bad.c: ") && st_has(s, " error: ") && st_has(s, "nope_undeclared") && st_done(s, 1, 2, 1), "errors: a failing unit is reported with its error and exit 1")
    st_check(!exists(o "/src_bad.c.key"), "errors: a failing unit gets no cache key")
    s = st_remarks("", "")
    st_check(STRC == 1 && st_done(s, 1, 2, 1), "errors: a failing unit compiles again")
    must("rm " q(STD "/src/bad.c"), "rm")
    s = st_remarks(q(STD "/src/none.c"), "")
    st_check(STRC == 1 && st_has(s, "dod_scan: no such file: " STD "/src/none.c"), "errors: a missing file")
    write_text(STD "/outside.c", "int x;\n")
    s = st_remarks(q(STD "/outside.c"), "")
    st_check(STRC == 1 && st_has(s, "dod_scan: outside the scanned source roots: "), "errors: a file outside the source roots")
    write_text(STD "/note.txt", "x\n")
    s = st_remarks(q(STD "/note.txt"), "")
    st_check(STRC == 0 && st_has(s, "dod_scan: not a C file, ignored: ") && st_has(s, "dod_scan: no C files to scan"), "errors: only non-C files is a clean no-op")
    write_text(STD "/p.json", "{")
    s = st_remarks("", "")
    st_check(STRC == 1 && st_has(s, "invalid JSON"), "errors: a malformed project file fails")
    write_text(STD "/p.json", "{}")
    s = st_run("remarks --jobs 0")
    st_check(STRC == 2, "usage: --jobs 0 exits 2")
    s = st_run("remarks --bogus x")
    st_check(STRC == 2, "usage: an unknown option exits 2")
    s = st_run("nonsense")
    st_check(STRC == 2, "usage: an unknown command exits 2")
    s = st_run("report")
    st_check(STRC == 2 && st_has(s, "not converted yet"), "usage: an unconverted command says where it lives and exits 2")
}

function st_commands(    s, i, cc, A, l, n, peak, r, o, sp, path) {
    sp = STD "/sp ace"
    must("mkdir -p " q(sp "/src") " " q(STD "/mark"), "mkdir")
    for (i = 1; i <= 6; i++) write_text(sp "/src/u" i ".c", st_loop("u" i))
    cc = STD "/cc.sh"
    write_text(cc, "#!/bin/sh\ncase \"$*\" in --version) exec clang --version;; esac\nm=" q(STD "/mark") "\nmkdir \"$m/p$$\"\nls \"$m\" | grep -c '^p' >> " q(STD "/peak") "\nps -o ni= -p $$ >> " q(STD "/nice") "\n[ -c /dev/stdin ] || echo x >> " q(STD "/stdin") "\ncase \"$*\" in *u3.c*) [ -z \"$DOD_ST_SHKILL\" ] || kill -9 $PPID;; esac\nsleep 0.4\nrmdir \"$m/p$$\"\ncase \"$*\" in *u5.c*) [ -z \"$DOD_ST_KILL\" ] || kill -9 $$;; esac\nexec clang \"$@\"\n")
    must("chmod +x " q(cc), "chmod")
    l = "["
    for (i = 1; i <= 6; i++) {
        if (i % 2) l = l "{\"directory\": " json_quote(sp) ", \"file\": \"src/u" i ".c\", \"command\": " json_quote("'" cc "' -O2 -Wall -c src/u" i ".c -o u" i ".o '-DS=a b'") "}"
        else l = l "{\"directory\": " json_quote(sp) ", \"file\": \"src/u" i ".c\", \"arguments\": [" json_quote(cc) ", \"-O2\", \"-c\", \"src/u" i ".c\", \"-MF\", \"never.d\", \"-o\", \"u.o\"]}"
        l = l (i < 6 ? "," : "]")
    }
    write_text(sp "/compile_commands.json", l)
    write_text(sp "/p.json", "{}")
    o = sp "/o ut"
    must("mkdir -p " q(sp "/shim"), "mkdir")
    write_text(sp "/shim/xargs", "#!/bin/sh\ncase \" $* \" in *\" -P \"*) : > " q(sp "/shim/used") "; exit 1;; esac\nexec /usr/bin/xargs \"$@\"\n")
    must("chmod +x " q(sp "/shim/xargs"), "chmod")
    path = ENVIRON["PATH"]
    ENVIRON["PATH"] = sp "/shim:" path
    s = st_run("remarks --root " q(sp) " --project " q(sp "/p.json") " --out " q(o) " --jobs 9")
    ENVIRON["PATH"] = path
    st_check(STRC == 0 && st_has(s, "compile commands: compile_commands.json (6 entries)\n") && st_has(s, ", 4 at a time,") && st_done(s, 6, 0, 0), "commands: compile_commands.json, both entry forms, paths with spaces, jobs capped at 4")
    n = split(slurp(STD "/peak"), A, "\n"); peak = 0
    for (i = 1; i <= n; i++) if (A[i] + 0 > peak) peak = A[i] + 0
    st_check(peak >= 2 && peak <= 4, "parallel: between 2 and 4 compiles ran at once (peak " peak ")")
    st_check(!exists(sp "/shim/used"), "parallel: the compile stage does not take its xargs from PATH")
    st_check(n - 1 == 6, "parallel: every unit compiles exactly once (" (n - 1) " compiler runs for 6 units)")
    n = split(slurp(STD "/nice"), A, "\n"); peak = 20
    for (i = 1; i < n; i++) if (A[i] + 0 < peak) peak = A[i] + 0
    st_check(n - 1 == 6 && peak >= 19, "parallel: every compiler runs at nice 19 (lowest " peak ")")
    st_check(!exists(STD "/stdin"), "commands: a compiler gets /dev/null as its input, not the command pipe of its shell")
    st_check(!exists(sp "/never.d") && !exists(sp "/u.o"), "commands: the original -o and -MF outputs are not written")
    s = st_run("remarks --root " q(sp) " --project " q(sp "/p.json") " --out " q(o))
    st_check(st_done(s, 0, 6, 0), "commands: paths with spaces hit the cache")
    ENVIRON["DOD_ST_KILL"] = "1"
    s = st_run("remarks --root " q(sp) " --project " q(sp "/p.json") " --out " q(o) " --no-cache --jobs 4")
    delete ENVIRON["DOD_ST_KILL"]
    st_check(STRC == 1 && st_has(s, "  FAIL " sp "/src/u5.c: ") && st_done(s, 6, 0, 1) && !exists(o "/src_u5.c.key") && exists(o "/src_u6.c.key"), "commands: a killed compiler fails only its unit")
    ENVIRON["DOD_ST_SHKILL"] = "1"
    s = st_run("remarks --root " q(sp) " --project " q(sp "/p.json") " --out " q(o) " --no-cache --jobs 2")
    delete ENVIRON["DOD_ST_SHKILL"]
    st_check(STRC == 1 && st_has(s, "  FAIL " sp "/src/u3.c: no result (compile stage status ") && st_has(s, "remarks: done, 6 compiled") && st_count("ls -a " q(o) " | grep -c '^\\.remarks'") == 0, "commands: a dead job shell fails its unit, the run ends and leaves no job directory")
    must("rm " q(sp "/compile_commands.json"), "rm")
    write_text(sp "/p.json", "{\"compile_hook\": " json_quote("for f in src/u1.c src/u2.c; do echo \"clang -O2 -c $f -o x.o\"; done; echo 'clang -v'") "}")
    s = st_run("remarks --root " q(sp) " --project " q(sp "/p.json") " --out " q(STD "/hookout"))
    st_check(STRC == 0 && st_has(s, "(2 entries)\n") && st_has(s, "compile commands: hook `for f in") && st_done(s, 2, 0, 0) && exists(STD "/hookout/src_u1.c.opt.yaml"), "commands: compile hook lines without -c and -o are skipped")
}

function st_harden(    d, s, ver, nw, W, i, want) {
    d = STD "/hard"
    must("mkdir -p " q(d "/src") " " q(d "/cache"), "mkdir")
    write_text(d "/src/u.c", "#if !defined(DOD_BASE) || !defined(DOD_WANT)\n#error flag missing\n#endif\nint u(void) { return 0; }\n")
    nw = words(st_first_line("clang --version"), W); want = ""
    for (i = 1; i <= nw; i++) want = want (i > 1 ? "_" : "") W[i]
    write_text(d "/cache/a.flags", "other compiler\nflags;-DWRONG\n")
    write_text(d "/cache/b.flags", want "\nflags;-DDOD_WANT;-Wskipped;;-fwrapv\n")
    write_text(d "/p.json", "{\"harden\": {\"flags\": [\"-DDOD_BASE\"], \"cache_glob\": \"cache/*.flags\"}}")
    s = st_run("remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o1"))
    st_check(STRC == 0 && st_has(s, "hardening flags from cache/b.flags: -DDOD_WANT -fwrapv\n") && st_done(s, 1, 0, 0), "harden: flags come from the cache file of this compiler, -W entries dropped")
    write_text(d "/probe.sh", "x\nPROBES=\"-DDOD_WANT -Wdropped -fdod-no-such-flag\"\n")
    write_text(d "/p.json", "{\"harden\": {\"flags\": [\"-DDOD_BASE\"], \"probe_file\": \"probe.sh\", \"probe_regex\": \"^PROBES=\\\"([^\\\"]*)\\\"\"}}")
    s = st_run("remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o2"))
    st_check(STRC == 0 && st_has(s, ": -DDOD_BASE -DDOD_WANT\n") && st_has(s, "hardening flags probed for ") && st_done(s, 1, 0, 0), "harden: probed flags keep only what the compiler accepts")
}
function st_first_line(cmd,    s) { s = capture(cmd); sub(/\n.*/, "", s); return s }

function st_hash(    N, a, b, c) {
    a = STD "/plain h"; b = STD "/back\\slash"; c = STD "/unreadable"
    write_text(a, "x"); write_text(b, "x"); write_text(c, "x")
    must("chmod 000 " q(c), "chmod")
    SCRATCH = STD
    delete HASH
    split("", N); N[a] = 1; N[b] = 1; N[c] = 1; N[STD "/absent"] = 1
    hash_files(N)
    st_check(HASH[a] == "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881" && HASH[b] == HASH[a], "hash: sha256 of files whose names hold a space or a backslash")
    st_check(HASH[STD "/absent"] == "-" && (PROCINFO["uid"] == 0 || HASH[c] == "?"), "hash: an absent file and an unreadable file differ, so an unreadable dependency never matches")
    delete HASH
    hash_line("\\" "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881  /x/a\\\\b")
    st_check(HASH["/x/a\\b"] == "2d711642b726b04401627ca9fbac32f5c8530fb1903cc4db02258717921a4881", "hash: an escaped output line (GNU and perl tools) is decoded")
    delete HASH
    must("chmod 600 " q(c), "chmod")
}

function st_review(    J, A, n, s, d, o, i, cc, marks, M) {
    st_check(json_parse("{\"a\": {\"n\": 7, \"type\": \"zzz\", \"key\": 1, \"v\": 2, \"t\": 3}, \"type\": 1}", J) && jtype(J, "$") == "object" && jv(J, "$" SUBSEP "a" SUBSEP "n") == "7" && jv(J, "$" SUBSEP "a" SUBSEP "type") == "zzz" && J["n", "$" SUBSEP "a"] == 5, "review: JSON members named n, type, key, v or t do not collide with parser state")
    st_check(unit_name("src/\303\251\360\237\230\200.c") == "src____.c" && unit_name("src/\344\270\255-a b.c") == "src__-a_b.c", "review: non-ASCII unit names count UTF-16 units like the JS tool")
    n = shlex_split("cc -DV=\\\"1.0\\\" a\\\\b c\\\\\\\\\"d e\" f\\ g", A)
    st_check(n == 5 && A[2] == "-DV=\"1.0\"" && A[3] == "a\\b" && A[4] == "c\\\\d e" && A[5] == "f g", "review: backslash fast path matches full word splitting")
    n = shlex_split("cc -DV=\\\"1.0\\\" a\\\\b -O2", A)
    st_check(n == 4 && A[2] == "-DV=\"1.0\"" && A[3] == "a\\b" && A[4] == "-O2", "review: a line with only backslash escapes is split on blanks and unescaped")
    s = js_regex("^(?:HARD|SOFT)=\"([^\"]*)\"\\d*$")
    st_check(match("x\nHARD=\"-a\n-b\"12\ny", s, M) && M[JSGROUP] == "-a\n-b", "review: a JS probe regex with (?:), \\d, ^, $ and a multi-line class")
    s = js_regex("A=\"(.*)\"")
    st_check(match("A=\"-x\"\nB=\"-y\"", s, M) && M[JSGROUP] == "-x", "review: . does not cross lines")
    d = STD "/rev"
    must("mkdir -p " q(d "/src/locked") " " q(d "/mark"), "mkdir")
    write_text(d "/probe.sh", "x\nHARD=\"-DDOD_WANT\"\nOTHER=\"-DLEAKED\"\n")
    write_text(d "/src/u1.c", "#ifdef LEAKED\n#error leaked\n#endif\n#ifndef DOD_WANT\n#error flag missing\n#endif\nint u1(void) { return 0; }\n")
    write_text(d "/p.json", "{\"harden\": {\"probe_file\": \"probe.sh\", \"probe_regex\": \"^(?:HARD)=\\\"(.*)\\\"$\"}}")
    write_text(d "/src/locked/x.c", "int x;\n")
    must("chmod 000 " q(d "/src/locked"), "chmod")
    s = st_run("remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o"))
    st_check(STRC == 0 && st_has(s, ": -DDOD_WANT\n"), "review: probed flags come from one line only")
    st_check(STRC == 0 && (PROCINFO["uid"] == 0 || st_done(s, 1, 0, 0)), "review: an unreadable directory under a source root is skipped")
    must("chmod 755 " q(d "/src/locked") " && rm -r " q(d "/src/locked"), "cleanup")
    write_text(d "/p.json", "{\"harden\": {\"probe_file\": \"probe.sh\", \"probe_regex\": \"(?=x)(y)\"}}")
    s = st_run("remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o"))
    st_check(STRC == 1 && st_has(s, "dod_scan: probe_regex: "), "review: an inexpressible probe regex is refused with a message")
    cc = d "/cc.sh"
    write_text(cc, "#!/bin/sh\ncase \"$*\" in --version) exec clang --version;; esac\n: > " q(d "/mark") "/p$$\nsleep 0.3\n[ -z \"$DOD_ST_WRAPPER\" ] || { case \"$*\" in *u1.c*) kill -9 \"$DOD_WRAPPER\";; esac; }\n[ -z \"$DOD_ST_ORPHAN\" ] || { case \"$*\" in *u1.c*) kill -9 \"$DOD_DRIVER\";; esac; }\nsleep 0.3\nexec clang \"$@\"\n")
    must("chmod +x " q(cc), "chmod")
    for (i = 1; i <= 8; i++) write_text(d "/src/u" i ".c", st_loop("u" i))
    s = "["
    for (i = 1; i <= 8; i++) s = s (i > 1 ? "," : "") "{\"file\": \"src/u" i ".c\", \"directory\": " json_quote(d) ", \"arguments\": [" json_quote(cc) ", \"-c\", \"src/u" i ".c\"]}"
    write_text(d "/compile_commands.json", s "]")
    write_text(d "/p.json", "{}")
    ENVIRON["DOD_ST_ORPHAN"] = "1"
    capture("sh -c " q("gawk -f " q(SELF) " -- remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o3") "; true") " 2>&1")
    delete ENVIRON["DOD_ST_ORPHAN"]
    marks = st_count("ls " q(d "/mark") " | wc -l")
    st_check(marks >= 1 && marks <= 3, "review: no further compile starts once the driver is dead (" marks " started of 8)")
    st_check(st_count("ls -a " q(d "/o3") " | grep -c '^\\.remarks'") == 0, "review: the orphaned compile stage removes the job directory")
    write_text(d "/compile_commands.json", "[{\"file\": \"src/u1.c\", \"directory\": " json_quote(d) ", \"arguments\": [" json_quote(cc) ", \"-c\", \"src/u1.c\"]}, {\"file\": \"src/u2.c\", \"directory\": " json_quote(d) ", \"arguments\": [" json_quote(cc) ", \"-c\", \"src/u2.c\"]}]")
    ENVIRON["DOD_ST_ORPHAN"] = "1"
    capture("sh -c " q("gawk -f " q(SELF) " -- remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o4") "; true") " 2>&1")
    delete ENVIRON["DOD_ST_ORPHAN"]
    st_check(st_count("ls -a " q(d "/o4") " | grep -c '^\\.remarks'") == 0, "review: the last jobs of a dead driver remove the job directory")
    s = "["
    for (i = 1; i <= 8; i++) s = s (i > 1 ? "," : "") "{\"file\": \"src/u" i ".c\", \"directory\": " json_quote(d) ", \"arguments\": [" json_quote(cc) ", \"-c\", \"src/u" i ".c\"]}"
    write_text(d "/compile_commands.json", s "]")
    must("rm -f " q(d "/mark") "/p*", "rm")
    ENVIRON["DOD_ST_WRAPPER"] = "1"
    capture("sh -c " q("LC_ALL= gawk -f " q(SELF) " -- remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o5") "; true") " 2>&1")
    delete ENVIRON["DOD_ST_WRAPPER"]
    marks = st_count("ls " q(d "/mark") " | wc -l")
    st_check(marks >= 1 && marks <= 3, "review: no further compile starts once the outer process is gone (" marks " started of 8)")
    must("mkdir -p " q(d "/o3/.remarks.999999999/claim.1"), "mkdir")
    s = st_run("remarks --root " q(d) " --project " q(d "/p.json") " --out " q(d "/o3"))
    st_check(STRC == 0 && !exists(d "/o3/.remarks.999999999"), "review: a job directory of a dead run is removed at the next start")
}

function st_flags(    d, s, o, run, key) {
    d = STD "/flags"
    must("mkdir -p " q(d "/blocked/a.c.opt.yaml/x"), "mkdir")
    write_text(d "/a.c", "struct pad { char a; long b; };\nlong a(struct pad* p) { return p->b; }\n")
    write_text(d "/p.json", "{}")
    write_text(d "/compile_commands.json", "[{\"file\": \"a.c\", \"directory\": " json_quote(d) ", \"arguments\": [\"clang\", \"-w\", \"-Werror\", \"-g\", \"-c\", \"a.c\", \"-MT\", \"tgt.o\", \"-MF\", \"never.d\", \"-o\", \"a.o\"]}]")
    run = "remarks --root " q(d) " --project " q(d "/p.json") " --out "
    o = d "/out"
    s = st_run(run q(o))
    key = exists(o "/a.c.key") ? slurp(o "/a.c.key") : ""
    st_check(STRC == 0 && st_done(s, 1, 0, 0) && st_has(slurp(o "/a.c.padded"), "padding struct") && key != "" && !st_has(key, "tgt.o") && !st_has(key, "/x:\"") && !exists(d "/a.o") && !exists(d "/never.d"), "commands: a unit's own -w, -Werror, -MT, -MF and -o do not reach the record compile")
    s = st_run(run q(d "/blocked"))
    st_check(STRC == 1 && st_done(s, 1, 0, 1) && !exists(d "/blocked/a.c.key"), "commands: records that cannot be moved into the output fail the unit and leave no key")
}

function st_inputs(    d, s, line, run) {
    d = STD "/inputs"
    must("mkdir -p " q(d), "mkdir")
    write_text(d "/a.c", "int a(int x) { return x; }\n")
    line = "echo 'clang -O2 -c a.c -o a.o'"
    run = "remarks --root " q(d) " --out " q(d "/out") " --project "
    write_text(d "/p.json", "{\"compile_hook\": " json_quote(line) "}")
    s = st_run(run q(d "/p.json"))
    st_check(STRC == 0 && st_has(s, "(1 entries)\n") && st_done(s, 1, 0, 0), "inputs: a compile hook with one command compiles it")
    write_text(d "/p.json", "{\"compile_hook\": " json_quote(line "; printf 'hook-%s\\n' broke >&2; exit 3") "}")
    s = st_run(run q(d "/p.json"))
    st_check(STRC == 1 && st_has(s, "compile hook failed (status 3): ") && st_has(s, "hook-broke") && !st_has(s, "remarks:"), "inputs: a failing compile hook is an error even when it printed commands")
    write_text(d "/p.json", "{\"compile_hook\": " json_quote("echo 'clang -v'") "}")
    s = st_run(run q(d "/p.json"))
    st_check(STRC == 1 && st_has(s, "compile hook gave no compile command") && !st_has(s, "remarks:"), "inputs: a compile hook that gives no command is an error")
    s = st_run("remarks --root " q(d "/nodir") " --out " q(d "/out"))
    st_check(STRC == 1 && st_has(s, "no such root directory: "), "inputs: a root that does not exist is an error")
    must("mkdir -p " q(d "/empty"), "mkdir")
    s = st_run("remarks --root " q(d "/empty") " --out " q(d "/out"))
    st_check(STRC == 1 && st_has(s, "no translation unit to compile under ") && !st_has(s, "remarks:"), "inputs: a root with no source is an error")
    s = st_run(run q(d "/mistyped.json"))
    st_check(STRC == 1 && st_has(s, "no such project file: ") && !st_has(s, "remarks:"), "inputs: a project file that does not exist is an error")
    s = st_run(run q(d))
    st_check(STRC == 1 && st_has(s, "no such project file: "), "inputs: a directory as the project file is an error")
    s = st_run("remarks --root " q(d) " --out " q(d "/out") " --project=")
    st_check(STRC == 1 && st_has(s, "no such project file: "), "inputs: an empty --project is an error")
}

function st_pick(s,    A, n) { n = split(s, A, "|"); return A[1 + int(rand() * n)] }
function st_any(s,    A, n) { n = split(s, A, "@"); return A[1 + int(rand() * n)] }

function st_yaml_doc(    s, i, n, k, head, order, A) {
    s = st_pick("--- !Passed|--- !Missed|--- !Missed|--- !Missed|--- !Analysis|--- !Analysis|--- !AnalysisFPCommute|--- !Missed  |---  !Passed|--- !Other") "\n"
    head[1] = st_pick("Pass:            loop-vectorize|Pass:            licm|Pass:            gvn|Pass:            gvn|Pass:            slp-vectorizer|Pass:            inline|Pass:            inline|Pass:            regalloc|Pass:            sroa|Pass:licm|Pass:   |Pass: gvn extra|Pass: licm\f")
    head[2] = st_pick("Name:            Vectorized|Name:            Interleaved|Name:            LoadClobbered|Name:            LoadClobbered|Name:            TooCostly|Name:            NeverInline|Name:            LoopSpillReloadCopies|Name:            Hoisted|Name: 'q'|Name: a-b|Name:|Notname: x")
    head[3] = st_pick("DebugLoc:        { File: './src/a.c', Line: 4, Column: 2 }|DebugLoc:        { File: './src/b.c', Line: 007, Column: 2 }|DebugLoc:        { File: './src/sp ace.c', Line: 9, Column: 2 }|DebugLoc: { File: src/n.c, Line: 5 }|DebugLoc:        { File: '" ROOT "/src/abs.c', Line: 6, Column: 1 }|DebugLoc:        { File: './src/../src/up.c', \n                    Line: 11, Column: 1 }|DebugLoc:        { File: './src/w.c', Line: 12, \n                    Column: 1 }|DebugLoc: { File: '', Line: 3 }|DebugLoc: { File:    , Line: 3 }|DebugLoc:{File:'x.c',Line:8}|DebugLoc: { File: 'a,b.c', Line: 3 }|DebugLoc:        { File: './src/a.c', Line: x }|DebugLoc:        { File: './src/t\tab.c', Line: 2, Column: 1 }|Nothing: here")
    head[4] = st_pick("Function:        f|Function:        g|Function:        'h'|Function:        ''|Function:        'i'x|Function: a b|Function: \\N|Function: x\\y|Function:|Function:        js_call")
    split("1 2 3 4", order, " ")
    if (rand() < 0.2) { k = 1 + int(rand() * 4); n = order[k]; order[k] = order[1]; order[1] = n }
    for (i = 1; i <= 4; i++) if (rand() < 0.95) s = s head[order[i]] "\n"
    if (rand() < 0.9) s = s "Args:\n"
    n = int(rand() * 9)
    for (i = 0; i < n; i++) {
        k = st_pick("ClobberedBy|Callee|Cost|Threshold|NumSpills|NumReloads|TotalSpillsCost|TotalReloadsCost|VectorizationFactor|InterleaveCount|String|String|String|String|Reason|Caller|Type")
        A[1] = st_pick("  - |  - |  - |  - |  - |-|  -  |\t- |  - |  -") k st_pick(":|:|:|:|:|:| :|") st_pick("          |          |          | | |")
        A[2] = st_pick("load|123|7|'123'|'y z'|' lead'|'trail '|'a''b'||'|\"q\"|'\"q\"'|  v  |tab\tin|'tab\tin'|back\\slash|'loop not vectorized: '|' '|value could not|caf\303\251|x\f|\v'x'|Cost:|'''")
        s = s A[1] A[2] "\n"
        if (rand() < 0.15) s = s "    DebugLoc:        { File: './src/nested.c', Line: 21, \n                       Column: 0 }\n"
    }
    if (rand() < 0.06) s = s st_pick("junk|\n|- Callee: col0|...x|---|Pass:            licm|DebugLoc: { File: './src/late.c', Line: 1 }|  Callee: no-dash") "\n"
    if (rand() < 0.93) s = s "...\n"
    return s
}

function st_padded_line(    p, n) {
    p = st_pick("./src/a.h|./src/a.h|src/b.c|" ROOT "/src/c.h|tests/x.c|./src/../src/d.h|./src/sp ace.h|./src/o:1:2: x.h|/usr/include/z.h")
    n = st_pick("struct A|struct B|union U|A|struct |struct (anonymous at a.c:1:1)|union |Odd name")
    return p ":" st_pick("3|12|007") ":" st_pick("1|5") ": warning: padding " st_pick("struct|struct|size of|class") " '" n "' with " st_pick("1|4|7|12") " byte" st_pick("s|") " to " st_pick("align 'f'|align 'g'|alignment boundary|align ''") st_pick(" [-Wpadded]||") st_pick("\n|\n|\r\n") (rand() < 0.2 ? "    3 | struct A {\n      |        ^\n1 warning generated.\n" : "")
}

function st_layout_block(    s, i, n, kw, nm) {
    kw = st_pick("struct|struct|struct|union|class")
    nm = st_pick("A|B|C|D|E|F|G|H|struct_x|(anonymous at a.c:1:1)|(unnamed at b.h:2:2)|A::B|  spaced  ")
    s = "*** Dumping AST Record Layout\n" st_any("         0 | @         0 | @         0 | @0 | @         10 | @\n         0 | ") kw " " nm "\n"
    n = int(rand() * 6)
    for (i = 0; i < n; i++) s = s st_any("         0 |   @         8 |   @     4:0-2 |   @        16 |     @           |   ") st_pick("int a|const char * str|char[8] name|void (*)(void *) __routine|struct S s|unsigned int bits|int|union U::(anonymous at a.c:3:3) u|long[2] |uint8_t[4][2] grid|x") "\n"
    s = s st_any("           | [sizeof=16, align=8]@           | [sizeof=4, align=4]@           | [sizeof=24, dsize=24, align=8,\n           |  nvsize=24, nvalign=8]@           | [sizeof=8]@           | [sizeof=8]\n           | [sizeof=12, align=4]@           |  nothing@           | [sizeof=, align=2]") "\n"
    return s st_pick("\n|\n|\n\n|")
}

function st_corpus(d, seed,    f, i, s, k) {
    srand(seed)
    must("mkdir -p " q(d), "mkdir")
    for (f = 1; f <= 4; f++) {
        s = ""
        for (i = 0; i < 400; i++) s = s st_yaml_doc()
        write_text(d "/u" f ".opt.yaml", s)
        s = ""
        for (i = 0; i < 80; i++) s = s st_padded_line()
        write_text(d "/u" f ".padded", s)
        s = (f % 2 ? "" : "\n")
        for (i = 0; i < 40; i++) s = s st_layout_block()
        if (f == 3) gsub(/\n/, "\r\n", s)
        write_text(d "/u" f ".layout", s)
    }
}

function st_records_run(d, kind, extra,    out) {
    out = capture("gawk -f " q(SELF) " -- records " kind " --root /dod/root " extra " " q(d) "/*." (kind == "remarks" ? "opt.yaml" : kind == "padded" ? "padded" : "layout") " 2>&1")
    STRC = CAPTURE_RC
    return out
}

function st_records(    d, s, y, want, save, a, b, c) {
    d = STD "/rec"
    must("mkdir -p " q(d), "mkdir")
    y = "--- !Missed\nPass:            gvn\nName:            LoadClobbered\nDebugLoc:        { File: '/dod/root/src/a.c', Line: 3, Column: 1 }\nFunction:        f\nArgs:\n  - String:          'load of type '\n  - ClobberedBy:     call\n    DebugLoc:        { File: './src/other.c', Line: 9, Column: 0 }\n...\n"
    y = y "--- !Passed\nPass:            licm\nName:            Hoisted\nDebugLoc: { File: src/a.c, Line: 4 }\n...\n" y
    y = y "--- !Analysis\nPass:            loop-vectorize\nName:            CantVectorize\nDebugLoc: { File: './src/a.c', Line: 5 }\nFunction: 'g'\nArgs:\n  - String:          'loop not vectorized: '\n  - String:          unsafe dependence\n...\n"
    y = y "--- !Analysis\nPass:            loop-vectorize\nName:            CantVectorize\nDebugLoc: { File: './src/a.c', Line: 5 }\nFunction: 'g'\nArgs:\n  - String:          'loop not vectorized: '\n  - String:          unsafe dependence\n...\n"
    y = y y
    write_text(d "/a.opt.yaml", y)
    write_text(d "/b.opt.yaml", "")
    s = st_records_run(d, "remarks")
    b = "\tAnalysis\tsrc/a.c\t5\tloop-vectorize\tCantVectorize\tg\t0\tloop not vectorized: unsafe dependence\n"
    want = "F\ta.opt.yaml\n4\tMissed\tsrc/a.c\t3\tgvn\tLoadClobbered\tf\t1\tcall\t\n2" b "2" b "F\tb.opt.yaml\n"
    st_check(STRC == 0 && s == want, "records: remarks keep, fold, run-length counts, arg mask, vectorizer text, empty file")
    write_text(d "/a.padded", "./src/h.h:4:7: warning: padding struct 'struct P' with 3 bytes to align 'x' [-Wpadded]\n./src/h.h:4:7: warning: padding struct 'struct P' with 3 bytes to align 'x' [-Wpadded]\n./src/h.h:9:1: warning: padding size of 'struct P' with 2 bytes to alignment boundary [-Wpadded]\ntests/t.c:1:1: warning: padding struct 'struct T' with 4 bytes to align 'x'\n")
    s = st_records_run(d, "padded")
    st_check(STRC == 0 && s == "P\t5\t1\t2\tsrc/h.h\t4\n", "records: padding rows deduplicate, split holes from tail and keep only src/")
    write_text(d "/a.layout", "*** Dumping AST Record Layout\n         0 | struct S\n         0 |   int a\n     4:0-2 |   unsigned int b\n         8 |   struct T t\n         8 |     int inner\n           | [sizeof=16, align=8]\n\n*** Dumping AST Record Layout\n         0 | struct S\n         0 |   char other\n           | [sizeof=1, align=1]\n*** Dumping AST Record Layout\n         0 | union (unnamed at x.h:1:1)\n           | [sizeof=4, align=4]\n")
    s = st_records_run(d, "layouts")
    st_check(STRC == 0 && s == "S\t16\t8\t0\t1\t3\t0\tint\ta\t4\tunsigned int\tb\t8\tstruct T\tt\n", "records: the first layout of a name wins, only depth-1 fields, bit fields flagged, anonymous skipped")
    s = st_run("records nothing x")
    st_check(STRC == 2, "records: an unknown record kind exits 2")
    s = st_run("records remarks " q(d "/none.opt.yaml"))
    st_check(STRC == 1 && st_has(s, "cannot read"), "records: a missing record file is an error")
    write_text(d "/cr.opt.yaml", "--- !Missed\r\nPass: licm\r\n")
    s = st_run("records remarks " q(d "/cr.opt.yaml"))
    st_check(STRC == 1 && st_has(s, "CR line endings"), "records: CR line endings are refused")
    write_text(d "/c.opt.yaml", "")
    s = st_run("records remarks " q(d "/a.opt.yaml") " " q(d "/none.opt.yaml") " " q(d "/b.opt.yaml"))
    st_check(STRC == 1 && st_has(s, "cannot read"), "records: a missing record file fails a parallel parse too")
    s = st_run("records remarks --root /dod/root " q(d "/a.opt.yaml") " " q(d "/cr.opt.yaml") " " q(d "/b.opt.yaml"))
    st_check(STRC == 1 && st_has(s, "CR line endings") && st_has(s, "a parse job failed"), "records: a failing parse job fails the command")
    save = ROOT
    ROOT = "/dod/root"
    st_corpus(d "/corpus", 7)
    ROOT = save
    a = st_records_run(d "/corpus", "remarks")
    b = st_records_run(d "/corpus", "padded")
    c = st_records_run(d "/corpus", "layouts")
    s = st_records_run(d "/corpus", "remarks", "--jobs 1")
    st_check(STRC == 0 && s == a, "records: one parse job and four give the same rows in the same order")
    write_text(d "/sum", a b c)
    s = capture("cksum < " q(d "/sum")); sub(/\n$/, "", s)
    st_check(s == "2358686644 17156", "records: a seeded adversarial corpus parses as verified against the JS tool (" s ")")
}

function dod_selftest(    cmd) {
    STBAD = 0
    pick_hashtool()
    STD = capture("mktemp -d \"${TMPDIR:-" HERE "/..}/dodawk.XXXXXX\""); sub(/\n$/, "", STD)
    if (CAPTURE_RC != 0 || STD == "") die("selftest: mktemp failed")
    cmd = "cd " q(STD) " && pwd -P"
    STD = capture(cmd); sub(/\n$/, "", STD)
    JOBDIR = STD
    st_units()
    st_hash()
    st_cache()
    st_errors()
    st_commands()
    st_harden()
    st_review()
    st_inputs()
    st_flags()
    st_records()
    say("selftest: " (STBAD ? STBAD " failure(s)" : "ok"))
    return STBAD
}
