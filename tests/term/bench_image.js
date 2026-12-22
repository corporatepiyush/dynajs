// tests/term/bench_image.js -- the dyna:term image binding from JS: sync cost per size, offload hop cost and the measured crossover, peak RSS and repeated-run growth.
// Floor: a typed-array copy of the pixels (what a JS implementation pays before encoding anything). Offload columns: "block" is the time the JS thread is held by
// offload() (input copy + hand-off), "total" the await latency; the crossover is the smallest size where the sync call holds the thread longer than the offload hand-off.
// Run: ./dynajs tests/term/bench_image.js [sweep|offload|growth|all]
import * as sys from "dyna:sys";
import { monotonicNano } from "dyna:time";
import { offload } from "dyna:async";
import { image as I } from "dyna:term";

const ns = () => Number(monotonicNano());
const rss = () => sys.rusage().maxrss / 1048576;
const stamp = () => new Date().toISOString().replace("T", " ").slice(0, 19);
const log = (s) => print(s);
const fmt = (x, w = 9, d = 3) => x.toFixed(d).padStart(w);
let seed = 88172645;
const rnd = (n) => { seed ^= seed << 13; seed >>>= 0; seed ^= seed >> 17; seed ^= seed << 5; seed >>>= 0; return seed % n; };
const photo = (n) => {
    const w = Math.max(1, Math.floor(Math.sqrt(n))), h = Math.max(1, Math.floor(n / w));
    const d = new Uint8Array(w * h * 4);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) {
        const o = (y * w + x) * 4;
        d[o] = (127 + 127 * Math.sin(6 * x / w + 2 * y / h) + rnd(24) - 12) & 255;
        d[o + 1] = (255 * (y / h) * (1 - x / w) + rnd(24) - 12) & 255;
        d[o + 2] = (255 * (x / w) * (y / h) + rnd(24) - 12) & 255;
        d[o + 3] = 255;
    }
    return { width: w, height: h, data: d };
};
const best = (f, minSecs = 0.2, maxReps = 100000) => {
    let b = Infinity, total = 0, reps = 0;
    while ((total < minSecs || reps < 3) && reps < maxReps) {
        const t0 = ns();
        f();
        const dt = (ns() - t0) / 1e9;
        total += dt;
        reps++;
        if (dt < b) b = dt;
    }
    return b;
};
const median = (a) => a.sort((x, y) => x - y)[a.length >> 1];
const mode = process_arg();
function process_arg() { return (typeof scriptArgs !== "undefined" && scriptArgs[1]) || "all"; }
log(stamp() + " START bench_image.js " + mode);

if (mode === "sweep" || mode === "all") {
    for (const n of [64, 512, 4096, 16384, 262144, 1048576, 4194304, 16777216]) {
        const im = photo(n);
        const fl = best(() => new Uint8Array(im.data), 0.1);
        const ops = [
            ["sixel-median", () => I.sixel(im)],
            ["sixel-fixed", () => I.sixel(im, { method: "fixed" })],
            ["cells-half", () => I.cells(im, { columns: n > 1048576 ? 1000 : 0 })],
            ["cells-braille", () => I.cells(im, { mode: "braille", columns: n > 262144 ? 1000 : 0 })],
            ["kitty", () => I.kitty.transmit(im.data, { width: im.width, height: im.height })],
        ];
        let line = `N=${String(im.width * im.height).padEnd(9)} floor-copy ${fmt(fl * 1e3)} ms |`;
        for (const [name, f] of ops) {
            const t = best(f, n >= 4194304 ? 0 : 0.2, n >= 4194304 ? 2 : 100000);
            line += ` ${name} ${fmt(t * 1e3)} ms ${fmt(im.width * im.height / t / 1e6, 7, 1)} Mpx/s |`;
        }
        log(line + ` rss ${rss().toFixed(0)} MB`);
    }
}

if (mode === "offload" || mode === "all") {
    const kinds = [["sixel", (im) => [I.sixel, im]], ["cells", (im) => [I.cells, im, { mode: "braille", columns: 60 }]], ["kitty", (im) => [I.kitty.transmit, im.data, { width: im.width, height: im.height }]]];
    for (const [kind, mk] of kinds) {
        for (const n of [4, 16, 64, 256, 1024, 4096, 16384, 65536, 262144, 1048576]) {
            const im = photo(n);
            const [fn, ...args] = mk(im);
            const sync = best(() => fn(...args), 0.1);
            const blocks = [], totals = [];
            for (let r = 0; r < 25; r++) {
                const t0 = ns();
                const p = offload(fn, ...args);
                const t1 = ns();
                await p;
                const t2 = ns();
                blocks.push((t1 - t0) / 1e3);
                totals.push((t2 - t0) / 1e3);
            }
            const b = median(blocks), t = median(totals);
            log(`offload ${kind.padEnd(5)} N=${String(im.width * im.height).padEnd(8)} bytes=${String(im.data.length).padEnd(9)} sync ${fmt(sync * 1e6, 10, 1)} us | offload block ${fmt(b, 8, 1)} us total ${fmt(t, 10, 1)} us | ${sync * 1e6 > b ? "OFFLOAD holds the thread less" : "sync holds the thread less"}`);
        }
    }
}

if (mode === "growth" || mode === "all") {
    for (const [name, mk] of [["sixel-median", (im) => () => I.sixel(im, { dither: "floyd" })], ["cells-quad", (im) => () => I.cells(im, { mode: "quadrant" })], ["kitty", (im) => () => I.kitty.transmit(im.data, { width: im.width, height: im.height })]]) {
        const im = photo(1048576);
        const f = mk(im);
        const marks = [];
        for (let r = 1; r <= 40; r++) {
            f();
            if (r === 1 || r === 2 || r === 5 || r === 10 || r === 20 || r === 40) marks.push(`call ${r}: ${rss().toFixed(0)} MB`);
        }
        if (typeof gc === "function") gc();
        log(`growth ${name.padEnd(13)} 1M px: ${marks.join("  ")}  native ${(sys.memoryUsage().nativeSize / 1048576).toFixed(1)} MB`);
    }
}
log(stamp() + " END bench_image.js " + mode);
