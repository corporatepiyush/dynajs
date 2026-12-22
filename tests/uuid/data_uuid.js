// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { createHash } from "../lib/digests.js";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0x0171d);
const canon = (u) => { const h = u.toHex(); return `${h.slice(0, 8)}-${h.slice(8, 12)}-${h.slice(12, 16)}-${h.slice(16, 20)}-${h.slice(20)}`; };
const named = (alg, ver, ns, name) => {
    const d = createHash(alg).update(ns).update(name).digest().subarray(0, 16);
    d[6] = (d[6] & 0x0f) | (ver << 4);
    d[8] = (d[8] & 0x3f) | 0x80;
    return canon(d);
};
const cases = Array.from({ length: 2000 }, (_, i) => {
    const ns = Buffer.from(Array.from({ length: 16 }, () => r() & 255));
    const name = Buffer.from(Array.from({ length: i < 200 ? i : r.int(300) }, () => r() & 255));
    const variant = ns[8] < 0x80 ? "NCS" : ns[8] < 0xc0 ? "RFC4122" : ns[8] < 0xe0 ? "Microsoft" : "Future";
    return { ns: canon(ns), raw: b64(ns), name: b64(name), v3: named("md5", 3, ns, name), v5: named("sha1", 5, ns, name), version: ns[6] >> 4, variant };
});
put("uuid/uuid", ({ cases }));
