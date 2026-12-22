// covers: contract dyna:uuid.* -- the published constants
import { suite } from "../lib/kit.js";
import * as M from "dyna:uuid";

const t = suite("uuid-worst-nil");
const hex = (u) => Array.from(u, (b) => b.toString(16).padStart(2, "0")).join("");
const dashed = (h) => [h.slice(0, 8), h.slice(8, 12), h.slice(12, 16), h.slice(16, 20), h.slice(20)].join("-");
const CANON = /^[0-9a-f]{8}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{4}-[0-9a-f]{12}$/;
const randomBytes = (rng, n) => Uint8Array.from({ length: n }, () => rng.int(256));

t.test("the constants are the RFC values", (a) => {
    a.eq(M.NIL, "00000000-0000-0000-0000-000000000000");
    a.eq(M.MAX, "ffffffff-ffff-ffff-ffff-ffffffffffff");
    for (const [name, n] of [["NAMESPACE_DNS", "10"], ["NAMESPACE_URL", "11"], ["NAMESPACE_OID", "12"], ["NAMESPACE_X500", "14"]]) a.eq(M[name], "6ba7b8" + n + "-9dad-11d1-80b4-00c04fd430c8", name);
});

await t.run();
