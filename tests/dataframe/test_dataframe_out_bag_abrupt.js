// The {out} option-bag probe runs Proxy traps; whatever a trap throws must reach the caller unchanged.
import { suite } from "../lib/kit.js";
import { DataFrame } from "dyna:dataframe";

const t = suite("dataframe-out-bag-abrupt");
const mk = () => new DataFrame({ v: Float64Array.from({ length: 64 }, (_, i) => i + 1), w: new Float64Array(64) });
const verbs = {
    "ADD": (df, b) => df.ADD("v", b),
    "FILL_NA": (df, b) => df.FILL_NA("v", b),
    "EMA scalar slot": (df, b) => df.EMA("v", b),
    "EMA tail slot": (df, b) => df.EMA("v", 0.5, b),
    "ZSCORE": (df, b) => df.ZSCORE("v", b),
    "PCT_CHANGE scalar slot": (df, b) => df.PCT_CHANGE("v", b),
    "PCT_CHANGE tail slot": (df, b) => df.PCT_CHANGE("v", 2, b),
    "ROLLING_MEAN": (df, b) => df.ROLLING_MEAN("v", 4, b),
    "ROLLING_STD": (df, b) => df.ROLLING_STD("v", 4, b),
};

for (const [name, run] of Object.entries(verbs)) {
    t.test(name + ": a throwing ownKeys trap propagates at every probe", (a) => {
        let threwAt = 0;
        for (let k = 1; k <= 8; k++) {
            let calls = 0, threw = false, err = null;
            const bag = new Proxy({ out: "w" }, {
                ownKeys(o) { if (++calls === k) { threw = true; throw new SyntaxError("trap " + k); } return Reflect.ownKeys(o); },
            });
            try { run(mk(), bag); } catch (e) { err = e; }
            if (!threw) continue;
            threwAt++;
            a.ok(err instanceof SyntaxError && err.message === "trap " + k, "call " + k + ": " + (err ? err.constructor.name + ": " + err.message : "no error"));
        }
        a.ok(threwAt > 0, "a trap ran");
    });

    t.test(name + ": a revoked proxy is a TypeError about the proxy", (a) => {
        const { proxy, revoke } = Proxy.revocable({ out: "w" }, {});
        revoke();
        a.throws(() => run(mk(), proxy), /revoked/);
    });
}

t.test("PCT_CHANGE with only a bag keeps periods = 1", (a) => {
    const want = mk().PCT_CHANGE("v");
    const df = mk();
    df.PCT_CHANGE("v", { out: "w" });
    const got = df.TO_COLUMNS().w;
    a.eq(got[1], want[1]);
    a.eq(got[10], want[10]);
    const two = mk();
    two.PCT_CHANGE("v", 2, { out: "w" });
    a.eq(two.TO_COLUMNS().w[10], mk().PCT_CHANGE("v", 2)[10]);
});

t.test("a bag in a required scalar slot still reports the missing scalar", (a) => {
    a.throws(() => mk().EMA("v", { out: "w" }), /alpha/);
    a.throws(() => mk().ROLLING_STD("v", { out: "w" }), /window/);
});

await t.run();
