// tests/term/bench_keys.js -- dyna:term keys from JS: decode throughput, ns per event, memory and encoder rates against a JS floor.
// Floor: TextDecoder over the same bytes (the least a JS consumer pays to look at them) and a JS loop counting ESC bytes. Events are
// JS objects, so the binding is bound by object creation; kinds as in bench_keys_core.c. Sizes N = 64 .. 1M events (a call takes at most
// 256 KiB, so large N is fed in chunks), a 1 GiB stream with the event arrays discarded, peak RSS before and after, and
// repeated-run growth (plateau check). Run: ./dynajs tests/term/bench_keys.js
import * as sys from "dyna:sys";
import { monotonicNano } from "dyna:time";
import { keys as K } from "dyna:term";

const ns = () => Number(monotonicNano());
const rss = () => sys.rusage().maxrss;
const dec = new TextDecoder();
const enc = new TextEncoder();
let seed = 88172645;
const rnd = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };
const words = ["the", "quick", "brown", "fox", "café", "€", "😀", "dog"];
const replies = ["\x1b[?62;4c", "\x1b[?2026;2$y", "\x1b[?0u", "\x1b[12;40R", "\x1b]11;rgb:1e1e/1e1e/2e2e\x1b\\", "\x1bP>|kitty(0.35)\x1b\\", "\x1b[?997;1n"];
const one = (kind) => {
    switch (kind) {
    case "type": return rnd(16) === 0 ? "\r" : rnd(8) === 0 ? "\x1b[" + "ABCD"[rnd(4)] : words[rnd(8)];
    case "kitty": return "\x1b[" + (97 + rnd(26)) + ":" + (65 + rnd(26)) + ";" + (1 + rnd(8)) + ":" + (1 + rnd(3)) + "u";
    case "mouse": return "\x1b[<" + (32 + rnd(3)) + ";" + (1 + rnd(250)) + ";" + (1 + rnd(80)) + "M";
    case "paste": return words[rnd(8)] + (rnd(10) ? " " : "\n");
    case "reply": return replies[rnd(7)];
    default: return one(["type", "kitty", "mouse", "reply"][rnd(4)]);
    }
};
const gen = (kind, events) => {
    const parts = [];
    for (let i = 0; i < events; i++) parts.push(one(kind));
    const s = parts.join("");
    return enc.encode(kind === "paste" ? "\x1b[200~" + s + "\x1b[201~" : s);
};
const time = (f, reps) => { const t0 = ns(); for (let i = 0; i < reps; i++) f(); return (ns() - t0) / reps / 1e9; };
const naive = (u) => { let c = 0; for (let i = 0; i < u.length; i++) if (u[i] === 0x1b) c++; return c; };
const fmt = (x) => x.toFixed(2).padStart(8);
const log = (s) => print(s);
const stamp = () => new Date().toISOString().replace("T", " ").slice(0, 19);
const MAX = K.maxFeedBytes;
const decodeAll = (u) => {
    if (u.length <= MAX) return K.parse(u);
    const d = new K.Decoder({ maxPaste: 1 << 26 });
    let n = 0;
    for (let at = 0; at < u.length; at += MAX) n += d.feed(u.subarray(at, at + MAX)).length;
    n += d.end().length;
    d.close();
    return { length: n };
};
const only = sys.getEnv("BENCH_ONLY");
const want = (p) => !only || only === p;
log(stamp() + " START bench_keys.js " + (only || "all"));
if (want("sweep")) for (const kind of ["type", "kitty", "mouse", "paste", "reply", "mixed"]) {
    for (const events of [64, 512, 4096, 16384, 262144, 1048576]) {
        const u = gen(kind, events);
        const reps = Math.max(2, Math.floor(2e7 / (u.length + 64)));
        const r0 = rss();
        let ev = 0;
        const tp = time(() => { ev = decodeAll(u).length; }, reps);
        const tf = time(() => dec.decode(u), reps);
        const tn = time(() => naive(u), Math.max(2, reps >> 2));
        log(`decode ${kind.padEnd(5)} N=${String(events).padEnd(8)} bytes=${String(u.length).padEnd(9)} decode ${fmt(u.length / tp / 1e6)} MB/s ${fmt(tp * 1e9 / Math.max(1, ev))} ns/event (${ev} events) | TextDecoder ${fmt(u.length / tf / 1e6)} MB/s | JS ESC scan ${fmt(u.length / tn / 1e6)} MB/s | RSS +${((rss() - r0) / 1024).toFixed(0)} KB`);
    }
}
const keyset = [{ key: "a" }, { key: "a", mods: 4 }, { key: "up", mods: 4 }, { key: "f5" }, { key: "enter" }];
if (want("calls")) for (const [name, f] of [
    ["encodeKey legacy", () => K.encodeKey(keyset[2])], ["encodeKey kitty 31", () => K.encodeKey(keyset[1], { kitty: 31 })],
    ["encodeMouse", () => K.encodeMouse({ action: "drag", button: 1, x: 40, y: 12 })], ["encodeFocus", () => K.encodeFocus(true)],
    ["encodeResize", () => K.encodeResize(24, 80, 640, 480)], ["encodePaste 64B", () => K.encodePaste("hello world ".repeat(5))],
    ["parse one key", () => K.parse("a")], ["Decoder.feed one key", ((d) => () => d.feed("a"))(new K.Decoder())],
]) log(`call ${name.padEnd(22)} ${fmt(time(f, 200000) * 1e9)} ns/call`);
if (want("stream")) {
    const chunk = gen("mixed", 8000).subarray(0, 262144);
    const total = 1 << 30;
    const feeds = Math.floor(total / chunk.length);
    const d = new K.Decoder();
    const r0 = rss();
    let events = 0;
    const t0 = ns();
    for (let i = 0; i < feeds; i++) events += d.feed(chunk).length;
    events += d.end().length;
    const t = (ns() - t0) / 1e9;
    d.close();
    log(`stream 1 GiB mixed in ${chunk.length}-byte feeds: ${t.toFixed(2)} s = ${fmt(feeds * chunk.length / t / 1e6)} MB/s, ${events} events, peak RSS ${(r0 / 1048576).toFixed(0)} MB -> ${(rss() / 1048576).toFixed(0)} MB`);
}
if (want("paste")) {
    const chunk = gen("paste", 40000).subarray(0, 262144);
    const total = 1 << 30;
    const feeds = Math.floor(total / chunk.length);
    const d = new K.Decoder({ maxPaste: 1 << 28 });
    d.feed("\x1b[200~");
    const r0 = rss();
    const t0 = ns();
    let n = 0;
    for (let i = 0; i < 64; i++) n += d.feed(chunk.subarray(6, chunk.length - 6)).length;
    n += d.end().length;
    const t = (ns() - t0) / 1e9;
    d.close();
    log(`paste 16 MiB in ${chunk.length - 12}-byte feeds: ${t.toFixed(3)} s = ${fmt(64 * (chunk.length - 12) / t / 1e6)} MB/s, ${n} events, peak RSS +${((rss() - r0) / 1048576).toFixed(0)} MB (one buffer up to the paste limit)`);
}
if (want("growth")) {
    const chunk = gen("mixed", 8000).subarray(0, 262144);
    const marks = [];
    for (let r = 0; r < 100; r++) {
        const d = new K.Decoder();
        for (let i = 0; i < 4; i++) d.feed(chunk);
        d.close();
        if (r === 0 || r === 24 || r === 49 || r === 74 || r === 99) marks.push((rss() / 1048576).toFixed(0));
    }
    log(`repeated-run growth (100 rounds x 1 MiB): peak RSS MB at rounds 1, 25, 50, 75, 100 = ${marks.join(", ")}`);
}
log(stamp() + " END bench_keys.js");
