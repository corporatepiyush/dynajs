// covers: contract dyna:kv.KV -- saved operation histories replayed on real stores across tuning options, with reopen and snapshots
import "./data_kv.js";
import { load } from "../lib/memory.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, sameBytes } from "../lib/worstcase.js";
import { KV } from "dyna:kv";
import * as F from "dyna:file";

const t = suite("kv-vectors-parametric-KV");
const D = load("kv/kv");
const op = ([type, key, value]) => (type === "put" ? { type, key: unb64(key), value: unb64(value) } : { type, key: unb64(key) });
const options = (o) => Object.fromEntries(Object.entries(o).map(([k, v]) => [k, v && v.b !== undefined ? unb64(v.b) : v]));
const same = (got, want) => got.length === want.length && want.every(([k, v], i) => sameBytes(got[i].key, unb64(k)) && sameBytes(got[i].value, unb64(v)));

for (const [n, run] of D.runs.slice(0, sanScale(D.runs.length, 6)).entries()) {
    t.test("history " + n + " " + JSON.stringify(run.opts), async (a) => {
        const dir = F.makeTempDir("dyna-param-kv-");
        let db = await KV.open(dir, run.opts), snaps = [];
        try {
            for (const [i, s] of run.steps.entries()) {
                const m = "step " + i + " " + s[0];
                if (s[0] === "put") await db.put(unb64(s[1]), unb64(s[2]));
                else if (s[0] === "del") await db.del(unb64(s[1]));
                else if (s[0] === "batch") await db.batch(s[1].map(op));
                else if (s[0] === "get") {
                    const got = await db.get(unb64(s[1]));
                    if (!a.ok(s[2] === null ? got === undefined : got !== undefined && sameBytes(got, unb64(s[2])), m)) break;
                    a.eq(await db.has(unb64(s[1])), s[2] !== null, "has " + m);
                } else if (s[0] === "scan") { if (!a.ok(same(await db.scan(options(s[1])), s[2]), m + " " + JSON.stringify(s[1]).slice(0, 160))) break; }
                else if (s[0] === "snap") snaps.push(await db.snapshot());
                else if (s[0] === "snapscan") { if (!a.ok(same(await snaps[s[1]].range(options(s[2])), s[3]), m + " " + JSON.stringify(s[2]).slice(0, 160))) break; }
                else if (s[0] === "flush") await db.flush();
                else if (s[0] === "compact") await db.compact();
                else { await db.close(); snaps = []; db = await KV.open(dir, run.opts); }
            }
        } finally {
            await db.close();
            F.removeAll(dir);
        }
    });
}

await t.run();
