@load "readdir"
@load "filefuncs"
@load "time"

BEGIN {
    if (ENVIRON["SWEEP_SELF"] == "") exit sweep_exec()
    rc = sweep_main()
    exit rc
}

function sweep_exec(   i, a, self, dir, cmd, rc, gawk_, A, n) {
    for (i = 1; i in PROCINFO["argv"]; i++) {
        a = PROCINFO["argv"][i]
        if (a == "-f") a = PROCINFO["argv"][i + 1]
        else if (a ~ /^-f./) a = substr(a, 3)
        else continue
        if (a ~ /(^|\/)sweep\.awk$/) { self = a; break }
    }
    if (self == "") { print "sweep: run as gawk -f tools/sweep.awk -- args" > "/dev/stderr"; return 2 }
    dir = self
    if (!sub(/\/[^\/]*$/, "", dir)) dir = "."
    if (substr(dir, 1, 1) != "/") dir = cwd() "/" dir
    gawk_ = PROCINFO["argv"][0]
    cmd = "LC_ALL=C SWEEP_SELF=" shq(dir) " " shq(gawk_)
    n = split("lib rules joins report patch drive", A, " ")
    for (i = 1; i <= n; i++) cmd = cmd " -f " shq(dir "/sweep/" A[i] ".awk")
    cmd = cmd " -f " shq(dir "/sweep.awk") " --"
    for (i = 1; i < ARGC; i++) cmd = cmd " " shq(ARGV[i])
    fflush("")
    rc = system(cmd)
    return rc >= 256 || rc < 0 ? 2 : rc
}
function shq(s) { gsub(/'/, "'\\''", s); return "'" s "'" }
function cwd(   c, l) {
    c = "pwd -P"
    if ((c | getline l) <= 0 || close(c) != 0) { print "sweep: cannot read the current directory" > "/dev/stderr"; exit 2 }
    return l
}
