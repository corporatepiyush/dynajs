// Usage: library imported by tools/mutate.js (the per-mutant task run on a WorkerPool thread: compile one file, link a scratch binary, run its specs).
import * as sys from "dyna:sys";
import * as file from "dyna:file";

const sh = (script, args = [], timeoutMs = 900000) => sys.exec("sh", ["-c", script, "sh", ...args], { timeoutMs, stdin: "ignore", encoding: "utf8" });

export default async function (job) {
    const t0 = Date.now();
    const dir = `${job.scratch}/${job.id}`, src = `${dir}/${job.base}`, obj = `${dir}/mutant.o`, bin = `${dir}/dynajs`;
    const done = (status, detail = "") => { file.removeAll(dir); return { name: job.name, file: job.file, status, detail, secs: (Date.now() - t0) / 1000 }; };
    file.makeDir(new file.Path(dir), { recursive: true });
    file.writeFile(src, job.text);
    const cc = sh(`${job.cmd} -I${job.dir} -c -o ${obj} ${src}`);
    if (cc.code !== 0) return done("BUILD FAILED", String(cc.stderr).split("\n").find((l) => l.includes("error")) || String(cc.stderr).slice(0, 200));
    const objs = job.objs.map((o) => (o === job.objPath ? obj : o));
    const ln = sh(`. ${job.flavor}/flags.env; out=$1; shift; exec $CC $LDF -o "$out" "$@" $LIBS`, [bin, ...objs]);
    if (ln.code !== 0) return done("BUILD FAILED", "link: " + String(ln.stderr).slice(0, 200));
    const fails = [];
    for (const spec of job.specs) {
        const r = sys.exec(bin, [spec], { timeoutMs: job.timeoutMs, stdin: "ignore", encoding: "utf8" });
        const out = String(r.stdout) + String(r.stderr);
        let sumFail = 0, seen = 0;
        for (const m of out.matchAll(/(\d+) passed, (\d+) failed/g)) { seen++; sumFail += Number(m[2]); }
        fails.push(seen > 0 ? (sumFail > 0 ? sumFail : (r.code === null || r.code !== 0 ? -1 : 0))
            : (r.code === null || r.code !== 0 ? -1 : 0));
    }
    const killed = fails.some((x) => x !== 0);
    return done(killed ? "killed" : "SURVIVED", fails.map((x, i) => `${job.specs[i].split("/").pop()}:${x < 0 ? "crash" : x}`).join(" "));
}
