// tests/lib/check_reentry.js -- reentrancy sweep: user code that runs inside a native call (getters, coercions,
// callbacks, handler results, accessors, Object.prototype "then") closes, mutates or detaches what the call holds.
//
// A scenario is an async setup(h) returning { run, close?, actions?, cleanup?, expect? }. run() consumes the hostile
// values; each returns the VALID value, so the native goes on with stale state after the trap:
//   h.w(site, v)     v with every own field (recursively), array index and function counted as a trap site
//   h.str/h.num      an object coercing to the value
//   h.buf(u8)        registers a buffer the "detach" action transfers
//   h.slot(site, obj, name)   accessor over obj[name] (instance or prototype slot)
//   h.hit(site)      a manual trap inside a callback
//   h.armThen()      Object.prototype "then" getter for the rest of the call
// A dry run counts the traps per site; then every site x action x N (N-th trap, at most DYNA_REENTRY_N) runs on a
// fresh setup. Oracles: no crash (the last "reentry:" line on stderr names the variant; run under Guard Malloc or
// ASan for stale reads), every throw is an Error, the call settles inside the budget, every `expect` site is reached
// and the dry run succeeds. DYNA_REENTRY_ONLY="site|action|n" replays one variant.
import { suite } from "./kit.js";
import { writeErr } from "./sysio.js";
import * as sys from "dyna:sys";

const MAX_N = +(sys.getEnv("DYNA_REENTRY_N") || 3);
const BUDGET_MS = +(sys.getEnv("DYNA_REENTRY_BUDGET_MS") || 1500);
const ONLY = sys.getEnv("DYNA_REENTRY_ONLY") || "";
const QUIET = sys.getEnv("DYNA_REENTRY_QUIET") === "1";

function harness(plan) {
    const h = { counts: new Map(), fired: false, bufs: [], env: null, slots: [], armed: false, running: false };
    const act = () => {
        h.fired = true;
        if (plan.action === "throw") throw new Error("reentry-throw");
        const env = h.env;
        if (plan.action === "detach") {
            for (const b of h.bufs) { try { b.buffer.transfer(); } catch (e) {} }
            return;
        }
        const fn = plan.action === "close" ? env.close : env.actions[plan.action];
        try { const r = fn(); if (r && typeof r.then === "function") r.then(undefined, () => {}); } catch (e) {}
    };
    h.hit = (site) => {
        if (!h.running) return;
        const c = (h.counts.get(site) || 0) + 1;
        h.counts.set(site, c);
        if (plan && plan.site === site && plan.n === c) act();
    };
    h.w = (site, v) => {
        if (typeof v === "function") return function (...a) { h.hit(site); return v.apply(this, a); };
        if (Array.isArray(v)) {
            const inner = v.map((x, i) => h.w(site + "." + i, x));
            return new Proxy(inner, { get(t, p, r) { if (typeof p === "string" && (p === "length" || /^\d+$/.test(p))) h.hit(site + "[]"); return Reflect.get(t, p, r); } });
        }
        if (v === null || typeof v !== "object") return v;
        const proto = Object.getPrototypeOf(v);
        if (proto !== Object.prototype && proto !== null) return v;
        const o = {};
        for (const k of Object.keys(v)) {
            const inner = h.w(site + "." + k, v[k]);
            Object.defineProperty(o, k, { enumerable: true, configurable: true, get() { h.hit(site + "." + k); return inner; } });
        }
        return o;
    };
    h.str = (site, v) => ({ toString() { h.hit(site); return String(v); }, valueOf() { h.hit(site); return v; } });
    h.num = (site, v) => ({ valueOf() { h.hit(site); return v; }, toString() { h.hit(site); return String(v); } });
    h.buf = (u8) => { h.bufs.push(u8); return u8; };
    h.slot = (site, obj, name) => {
        let cur = obj[name];
        Object.defineProperty(obj, name, { configurable: true, get() { h.hit(site); return cur; }, set(v) { cur = v; } });
    };
    h.armThen = () => {
        h.armed = true;
        let busy = false;
        Object.defineProperty(Object.prototype, "then", { configurable: true, get() {
            if (!busy) { busy = true; try { h.hit("then"); } finally { busy = false; } }
            return undefined;
        }, set(v) { Object.defineProperty(this, "then", { configurable: true, writable: true, enumerable: true, value: v }); } });
    };
    h.disarm = () => { if (h.armed) delete Object.prototype.then; h.armed = false; };
    return h;
}

const pause = (ms) => new Promise((r) => setTimeout(r, ms));

async function once(setup, plan) {
    const h = harness(plan);
    const env = await setup(h);
    env.actions = env.actions || {};
    env.close = env.close || (() => {});
    h.env = env;
    let threw = null, timeout = false, value;
    let timer;
    h.running = true;
    try {
        const r = env.run();
        if (r !== null && typeof r === "object" && typeof r.then === "function") {
            const got = await Promise.race([
                r.then((v) => ({ v }), (e) => ({ e })),
                new Promise((res) => { timer = setTimeout(() => res({ timeout: true }), BUDGET_MS); }),
            ]);
            if (got.timeout) timeout = true; else if ("e" in got) threw = got.e; else value = got.v;
        } else value = r;
    } catch (e) { threw = e === null ? "null" : e; }
    finally { clearTimeout(timer); }
    await pause(plan ? 2 : 20);
    h.running = false;
    h.disarm();
    try { await (env.cleanup || env.close)(); } catch (e) {}
    return { h, env, threw, timeout, value };
}

const describe = (e) => (e instanceof Error ? e.name + ": " + e.message : String(e));

export async function reentry(suiteName, scenarios, opts = {}) {
    const t = suite(suiteName);
    if (opts.before) t.before(opts.before);
    if (opts.after) t.after(opts.after);
    for (const [name, setup] of Object.entries(scenarios)) t.test(name, async (a) => {
        if (opts.skip) { const why = opts.skip(); if (why) a.skip(why); }
        writeErr(`reentry: ${name} dry\n`);
        const dry = await once(setup, null);
        a.ok(!dry.timeout, "the dry run did not settle");
        a.ok(dry.threw === null, "the dry run failed: " + describe(dry.threw));
        a.ok(dry.h.counts.size > 0, "no hostile site was reached");
        const missing = (dry.env.expect || []).filter((s) => !dry.h.counts.has(s));
        a.eq(missing.join(" "), "", "expected sites never reached (" + [...dry.h.counts.keys()].join(" ") + ")");
        const actions = ["close", "throw", ...Object.keys(dry.env.actions), ...(dry.h.bufs.length ? ["detach"] : [])];
        const defects = [];
        let variants = 0, fired = 0;
        for (const [site, count] of dry.h.counts) for (const action of actions) for (let n = 1; n <= Math.min(count, MAX_N); n++) {
            const key = `${site}|${action}|${n}`;
            if (ONLY && key !== ONLY) continue;
            if (!QUIET) writeErr(`reentry: ${name} ${key}\n`);
            const r = await once(setup, { site, action, n });
            variants++;
            if (r.h.fired) fired++;
            if (r.timeout) defects.push(key + ": did not settle in " + BUDGET_MS + " ms");
            else if (r.threw !== null && !(r.threw instanceof Error)) defects.push(key + ": threw a non-Error " + describe(r.threw));
        }
        console.log(`  ${name}: ${dry.h.counts.size} sites, ${variants} variants, ${fired} fired`);
        a.eq(defects.join("; "), "", "defects");
        if (!ONLY) a.ok(fired > 0, "no variant fired its action");
    });
    await t.run();
}
