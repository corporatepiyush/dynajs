// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x154d);
const pick = (a) => a[r.int(a.length)];
const bytes = (n) => Buffer.from(Array.from({ length: n }, () => pick([0, 1, 97, 98, 99, 254, 255])));
const runs = [];
for (let run = 0; run < 24; run++) {
    const pool = Array.from({ length: 30 + r.int(150) }, () => bytes(r.int(run % 5 === 0 ? 200 : 6)));
    pool.push(Buffer.alloc(0), Buffer.from([255]), Buffer.from([255, 255, 255]), Buffer.alloc(run % 6 === 0 ? 65535 : 40, 255));
    const map = new Map(), steps = [];
    const key = () => pick(pool), val = () => bytes(r.int(r.int(20) === 0 ? 5000 : 40));
    const apply = (op) => { if (op[0] === "put") map.set(op[1].toString("hex"), op[2]); else map.delete(op[1].toString("hex")); };
    const enc = (op) => [op[0], b64(op[1]), ...(op[0] === "put" ? [b64(op[2])] : [])];
    const one = () => (r.int(3) ? ["put", key(), val()] : ["del", key()]);
    const scan = () => {
        const o = {};
        if (r.int(3) === 0) o.prefix = key().subarray(0, r.int(3));
        if (r.int(3) === 0) o.start = key();
        if (r.int(3) === 0) o.end = key();
        if (r.int(3) === 0) o.limit = r.int(8);
        if (r.int(3) === 0) o.reverse = true;
        let keys = [...map.keys()].map((h) => Buffer.from(h, "hex")).filter((k) => (!o.prefix || k.subarray(0, o.prefix.length).equals(o.prefix))
            && (!o.start || Buffer.compare(k, o.start) >= 0) && (!o.end || Buffer.compare(k, o.end) < 0)).sort(Buffer.compare);
        if (o.reverse) keys.reverse();
        if (o.limit !== undefined) keys = keys.slice(0, o.limit);
        const opts = Object.fromEntries(Object.entries(o).map(([k, v]) => [k, Buffer.isBuffer(v) ? { b: b64(v) } : v]));
        return [opts, keys.map((k) => [b64(k), b64(map.get(k.toString("hex")))])];
    };
    const snaps = [];
    for (let i = 0; i < 130; i++) {
        const k = r.int(16);
        if (k < 7) { const op = one(); apply(op); steps.push(enc(op)); }
        else if (k === 7) { const ops = Array.from({ length: r.int(12) }, one); ops.forEach(apply); steps.push(["batch", ops.map(enc)]); }
        else if (k === 8) { const x = key(); const v = map.get(x.toString("hex")); steps.push(["get", b64(x), v ? b64(v) : null]); }
        else if (k === 9) steps.push(["scan", ...scan()]);
        else if (k === 10) { const what = pick(["flush", "flush", "compact", "reopen"]); if (what === "reopen") snaps.length = 0; steps.push([what]); }
        else if (k === 11 && snaps.length < 3) { snaps.push(new Map(map)); steps.push(["snap"]); }
        else if (k === 12 && snaps.length) {
            const at = r.int(snaps.length), live = new Map(map);
            map.clear(); for (const [a, b] of snaps[at]) map.set(a, b);
            const s = scan();
            map.clear(); for (const [a, b] of live) map.set(a, b);
            steps.push(["snapscan", at, ...s]);
        }
    }
    runs.push({ opts: pick([{}, { flushBytes: 256, l0Trigger: 2 }, { flushBytes: 1024, partitionSize: 65536, bloomBits: 0 }, { flushBytes: 512, valueThreshold: 64, levelMult: 2 }, { flushBytes: 300, background: true }]), steps });
}
put("kv/kv", ({ runs }));
