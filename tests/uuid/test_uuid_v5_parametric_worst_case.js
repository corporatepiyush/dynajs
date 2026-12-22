// covers: dyna:uuid.v5
import { suite } from "../lib/kit.js";
import { makeRng, sanScale } from "../lib/parametric.js";
import * as M from "dyna:uuid";
import { sha1 } from "../lib/digests.js";

const t = suite("uuid-worst-v5");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("v5 is SHA1 over namespace bytes then name, with version and variant set", (a) => {
    const rng = makeRng(86), enc = new TextEncoder();
    for (let i = 0; i < sanScale(2000, 200); i++) {
        const ns = i % 3 === 0 ? M.NAMESPACE_DNS : dashed(hex(randomBytes(rng, 16)));
        const name = Array.from({ length: rng.int(i % 50 === 0 ? 3000 : 70) }, () => ["a", "é", "漢", "\0", ".", "😀"][rng.int(6)]).join("");
        const nsBytes = M.bytes(ns), body = enc.encode(name), input = new Uint8Array(16 + body.length);
        input.set(nsBytes);
        input.set(body, 16);
        {
            const [fn, algo, version] = ["v5", sha1, 5];
            const d = Uint8Array.fromHex(algo(input).slice(0, 32));
            d[6] = (d[6] & 15) | (version << 4);
            d[8] = (d[8] & 63) | 0x80;
            const want = dashed(hex(d));
            if (M[fn](ns, name) !== want || M[fn](nsBytes, body) !== want) a.ok(false, fn + " " + ns + " " + JSON.stringify(name.slice(0, 20)));
        }
    }
    a.ok(true);
    for (const f of [M.v5]) {
        for (const ns of ["", "not-a-uuid", new Uint8Array(15), new Uint8Array(17), 1, null]) a.throws(() => f(ns, "x"), undefined, "namespace " + String(ns));
        for (const name of [1, null, undefined, {}]) a.throws(() => f(M.NIL, name), TypeError, "name " + String(name));
    }
});

await t.run();
