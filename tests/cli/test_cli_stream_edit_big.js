// covers: integration c:src/dyna-cli.c -- the dynajs command line, stream-edit on large files: line mode streams with bounded memory (RSS plateau across sizes), no quadratic time, exact output
// Oracle: the expected bytes computed in JS; peak RSS from /usr/bin/time (-l on darwin, -v on linux); a size sweep proves growth is flat.
import { suite, SAN } from "../lib/kit.js";
import * as sys from "dyna:sys";
import { makeTempDir, removeAll, writeFile, readBytes } from "dyna:file";

const t = suite("cli-stream-edit-big");
const BIN = sys.getEnv("DYNAJS") || "./dynajs";
const root = makeTempDir("stredit_big_").toString();
t.after(() => removeAll(root));
const enc = new TextEncoder(), dec = new TextDecoder();
const LINE = "the quick brown fox 12345 jumps over the lazy dog\n";
const make = (mib) => { const unit = enc.encode(LINE), n = Math.floor((mib << 20) / unit.length), b = new Uint8Array(n * unit.length); for (let i = 0; i < n; i++) b.set(unit, i * unit.length); return b; };
const timeTool = sys.Which("time") || (sys.exists && sys.exists("/usr/bin/time") ? "/usr/bin/time" : null) || "/usr/bin/time";
const rss = (args) => {
    const flag = sys.platform() === "darwin" ? "-l" : "-v";
    const t0 = Date.now();
    const r = sys.Exec(timeTool, [flag, BIN, ...args], { encoding: "utf8", timeoutMs: 120000, maxBuffer: 1 << 28 });
    const ms = Date.now() - t0;
    const m = sys.platform() === "darwin" ? /(\d+)\s+maximum resident set size/.exec(r.stderr) : /Maximum resident set size \(kbytes\): (\d+)/.exec(r.stderr);
    if (!m) return { r, ms, kb: null };
    return { r, ms, kb: sys.platform() === "darwin" ? Math.round(Number(m[1]) / 1048576) : Math.round(Number(m[1]) / 1024) };
};

t.test("--in-place on 8, 16, 32 and 64 MiB of lines: exact result, flat RSS, linear time", (a) => {
    const sizes = [8, 16, 32, 64], res = [];
    for (const mib of sizes) {
        const f = root + "/f" + mib; const src = make(mib); writeFile(f, src);
        const { r, ms, kb } = rss(["-p", "--in-place", "-e", "$_ = $_.replace('fox', 'cat')", f]);
        a.eq(r.code, 0, "exit " + mib + " MiB: " + String(r.stderr).slice(0, 200));
        const want = dec.decode(src).replaceAll("fox", "cat");
        a.ok(dec.decode(readBytes(f)) === want, "content " + mib + " MiB");
        res.push({ mib, ms, kb });
        a.note(mib + " MiB: " + ms + " ms, RSS " + kb + " MiB");
    }
    if (SAN || res.some((x) => x.kb === null)) a.skip("no /usr/bin/time RSS report");
    a.ok(res[3].kb < 60, "64 MiB file peaks under 60 MiB RSS: " + res[3].kb);
    a.ok(res[3].kb - res[0].kb < 8, "RSS plateau: 8 MiB " + res[0].kb + " vs 64 MiB " + res[3].kb);
    a.ok(res[3].ms < res[0].ms * 8 * 4 + 2000, "time scales linearly: " + res.map((x) => x.ms).join("/"));
});
t.test("repeated runs on the same file do not grow the file or the memory", (a) => {
    const f = root + "/rep"; writeFile(f, make(4));
    const sz = readBytes(f).length; let last = null;
    for (let i = 0; i < 6; i++) {
        const { r, kb } = rss(["-p", "--in-place", "-e", "1", f]);
        a.eq(r.code, 0);
        a.eq(readBytes(f).length, sz);
        if (kb !== null) { if (last !== null) a.ok(Math.abs(kb - last) < 3, "RSS steady " + last + " -> " + kb); last = kb; }
    }
});
t.test("one 48 MiB record (-0777) is processed whole and byte-exact", (a) => {
    const f = root + "/slurp"; const src = make(48); writeFile(f, src);
    const r = sys.Exec(BIN, ["-0777", "-p", "--in-place", "-e", "$_ = $_.length + ':' + $N", f], { timeoutMs: 120000, encoding: "utf8" });
    a.eq(r.code, 0, String(r.stderr));
    a.eq(dec.decode(readBytes(f)), src.length + ":1");
});
t.test("a single line larger than the limit-less buffer (2 MiB without newline) round-trips", (a) => {
    const f = root + "/oneline"; const b = new Uint8Array(2 << 20).fill(0x78); writeFile(f, b);
    const r = sys.Exec(BIN, ["-p", "--in-place", "-e", "$_ = $_.toUpperCase()", f], { timeoutMs: 60000 });
    a.eq(r.code, 0);
    const back = readBytes(f); a.ok(back.length === b.length && back.every((x) => x === 0x58));
});
await t.run();
