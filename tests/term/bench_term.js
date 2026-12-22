// tests/term/bench_term.js -- the dyna:term binding from JS: throughput and memory against a JS-level floor and a naive model.
// Floor: TextDecoder over the same bytes (the least any JS consumer pays to look at them). Naive model: a JS loop over the bytes
// counting ESC introducers. Sizes N = 64 .. 256 KiB per call (the feed limit), then a 1 GiB stream in 256 KiB feeds with the
// event arrays discarded, peak RSS before and after, and repeated-run growth (plateau check). Run: ./dynajs tests/term/bench_term.js
import * as sys from "dyna:sys";
import { monotonicNano } from "dyna:time";
import { ansi as A, vtparse as V } from "dyna:term";

const ns = () => Number(monotonicNano());
const rss = () => sys.rusage().maxrss;
const dec = new TextDecoder();
const enc = new TextEncoder();
let seed = 88172645;
const rnd = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };
const words = ["the ", "quick ", "brown ", "fox ", "jumps ", "over ", "lazy ", "dog ", "terminal ", "render ", "frame "];
const gen = (kind, n) => {
    let s = "";
    while (s.length < n) {
        if (kind === "text") s += words[rnd(11)];
        else if (kind === "sgr") s += rnd(3) === 0 ? "\x1b[" + rnd(8) + ";" + (30 + rnd(8)) + "m" : "abcdef ";
        else if (kind === "tui") s += "\x1b[" + (1 + rnd(50)) + ";" + (1 + rnd(200)) + "H" + String.fromCharCode(97 + rnd(26));
        else if (kind === "utf8") s += rnd(2) ? ["é", "€", "日本", "😀", "αβ"][rnd(5)] : "ab ";
        else s += rnd(4) === 0 ? "\x1b]8;;http://e.x/" + rnd(1000) + "\x1b\\link\x1b]8;;\x1b\\" : "text ";
    }
    return enc.encode(s.slice(0, n));
};
const time = (f, reps) => { const t0 = ns(); for (let i = 0; i < reps; i++) f(); return (ns() - t0) / reps / 1e9; };
const naive = (u) => { let c = 0; for (let i = 0; i < u.length; i++) if (u[i] === 0x1b) c++; return c; };
const fmt = (x) => x.toFixed(2).padStart(7);
const log = (s) => print(s);
const stamp = () => new Date().toISOString().replace("T", " ").slice(0, 19);
log(stamp() + " START bench_term.js");
for (const kind of ["text", "sgr", "tui", "utf8", "osc"]) {
    for (const n of [64, 512, 4096, 16384, 65536, 262144]) {
        const g = gen(kind, n);
        const u = g.length > 262144 ? g.subarray(0, 262144) : g;
        const reps = Math.max(5, Math.floor(4e7 / (n + 64)));
        let ev = 0;
        const tp = time(() => { ev = V.parse(u).length; }, reps);
        const tf = time(() => dec.decode(u), reps);
        const tn = time(() => naive(u), Math.max(3, reps >> 2));
        log(`parse ${kind.padEnd(5)} N=${String(u.length).padEnd(7)} parse ${fmt(u.length / tp / 1e6)} MB/s ${fmt(tp * 1e9 / Math.max(1, ev))} ns/event (${ev} events) | TextDecoder ${fmt(u.length / tf / 1e6)} MB/s | JS ESC scan ${fmt(u.length / tn / 1e6)} MB/s`);
    }
}
for (const n of [64, 512, 4096, 65536, 1 << 20, 16 << 20]) {
    const t = "hello wörld \x1b[31m ".repeat(Math.ceil(n / 20)).slice(0, n);
    const reps = Math.max(3, Math.floor(2e7 / (n + 64)));
    const ts = time(() => A.sanitize(t), reps);
    const tr = time(() => t.replace(/[\x00-\x1f\x7f-\x9f]/g, ""), reps);
    const tp = time(() => A.paint(t, { fg: "#10c81e", bold: true }), reps);
    const tl = time(() => A.link(t, "https://example.com/x"), reps);
    log(`sanitize N=${String(n).padEnd(9)} sanitize ${fmt(n / ts / 1e6)} MB/s | regex replace ${fmt(n / tr / 1e6)} MB/s | paint ${fmt(n / tp / 1e6)} MB/s | link ${fmt(n / tl / 1e6)} MB/s`);
}
const calls = [["cursorTo", () => A.cursorTo(5, 9)], ["sgr", () => A.sgr({ fg: "#10c81e", bold: true, underline: "curly" })], ["hyperlink", () => A.hyperlink("https://example.com/a?b=1", { id: "x" })], ["mode", () => A.mode("altScreen", true)], ["downsample", () => A.downsample("#10c81e", 8)], ["clipboard", () => A.clipboard("hello world")]];
for (const [name, f] of calls) log(`call ${name.padEnd(10)} ${fmt(time(f, 200000) * 1e9)} ns/call`);
{
    const chunk = gen("sgr", 262144);
    const total = 1 << 30;
    const feeds = total / chunk.length;
    const p = new V.Parser();
    const r0 = rss();
    let events = 0;
    const t0 = ns();
    for (let i = 0; i < feeds; i++) events += p.feed(chunk).length;
    events += p.end().length;
    const t = (ns() - t0) / 1e9;
    p.close();
    log(`stream 1 GiB sgr in 256 KiB feeds: ${t.toFixed(2)} s = ${fmt(total / t / 1e6)} MB/s, ${events} events, peak RSS ${(r0 / 1048576).toFixed(0)} MB -> ${(rss() / 1048576).toFixed(0)} MB`);
}
{
    const chunk = gen("sgr", 262144);
    const marks = [];
    for (let r = 0; r < 100; r++) {
        const p = new V.Parser();
        for (let i = 0; i < 4; i++) p.feed(chunk);
        p.close();
        if (r === 0 || r === 24 || r === 49 || r === 74 || r === 99) marks.push((rss() / 1048576).toFixed(0));
    }
    log(`repeated-run growth (100 rounds x 1 MiB): peak RSS MB at rounds 1, 25, 50, 75, 100 = ${marks.join(", ")}`);
}
log(stamp() + " END bench_term.js");
