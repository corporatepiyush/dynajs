// covers: dyna:async.offload dyna:hash.BLAKE3 dyna:dkim.verify c:src/dyna-fiber.inc.c c:src/vm/tailcall.inc.c c:src/builtins/builtin-iterator.c
// test_fiber_value_stack.js -- JS that runs inside an offloaded call (an option getter) and suspends it keeps its frames:
// the host returning, recursing and running timers meanwhile never overwrites them, an iterator helper run from there never
// uses the host's prepared frame, and a patched then() cannot reach a finished await. All cases segfaulted or read freed
// memory before fibers had their own value stacks. Suspension needs the io pool: under --io-threads 0 everything is inline
// and the re-entry cases, which need the host to run during a getter, are skipped.
import { offload } from "dyna:async";
import * as H from "dyna:hash";
import { sign, verify } from "dyna:dkim";
import { Exec, args } from "dyna:sys";
import { suite } from "../lib/kit.js";

const t = suite("test_fiber_value_stack");
const big = new Uint8Array(4 << 20).fill(7);
const key = new Uint8Array(32).fill(3);
const BIG = H.SHA256(big).join();
const KEYED = H.BLAKE3(big, { key }).join();

function churn(n, x, y, z) {
    const q = [x, y, z];
    return n ? churn(n - 1, x + 1, y + 1, z + 1) + q[0] : q[1] + q[2];
}
const slow = () => H.SHA256(big).join();

let returned = false, inline = false;
const probe = offload(H.BLAKE3, big, { get key() { slow(); inline = !returned; return key; } });
returned = true;
await probe;

function launch(i, log) {
    const pad = [i, i + 1, i + 2];
    const p = offload(H.BLAKE3, big, {
        get key() {
            const a = "alpha" + i, b = { n: i }, c = [a, b];
            const keep = () => c[0] + c[1].n;
            const same = [1, 2].map((v) => { const s = v * i; const d = slow(); return d === BIG && s === v * i; });
            log.push(keep() === "alpha" + i + i && b.n === i && same.every(Boolean) && pad[2] === i + 2);
            return key;
        },
    });
    return pad.length ? p : null;
}

t.test("a getter that suspends keeps its frames while the launcher returns and timers run", async (a) => {
    const log = [];
    let ticks = 0, stop = false;
    const tick = () => { churn(60, 1, 2, 3); if (!stop) { ticks++; setTimeout(tick, 0); } };
    setTimeout(tick, 0);
    const p = launch(1, log);
    churn(120, 4, 5, 6);
    const r = await p;
    stop = true;
    a.eq(r.join(), KEYED, "the keyed digest");
    a.deep(log, [true], "the getter's locals");
});

t.test("sixty four suspended getters finish in any order", async (a) => {
    const log = [], ps = [];
    for (let i = 0; i < 64; i++) {
        ps.push(launch(i, log));
        churn(20 + (i % 40), 1, 2, 3);
    }
    const out = await Promise.all(ps);
    a.ok(out.every((r) => r.join() === KEYED), "every digest");
    a.ok(log.length === 64 && log.every(Boolean), "every getter's locals: " + log.filter((v) => !v).length + " bad of " + log.length);
});

for (const [kind, make, first, got] of [
    ["map", (src, fn) => src.map(fn), "1m", "2m"],
    ["filter", (src, fn) => src.filter((v) => fn(v) !== ""), "1", "2"],
    ["flatMap", (src, fn) => src.flatMap((v) => [fn(v)]), "1m", "2m"],
]) {
    t.test("an offloaded getter that drives the caller's " + kind + " helper does not use its prepared frame", async (a) => {
        if (inline) a.skip("offload runs inline here: the getter cannot suspend");
        let suspend = false, p, thrown = "", seen = "";
        const helper = make([1, 2, 3, 4].values(), (v) => {
            const s = "alpha" + v, o = { v };
            if (suspend) {
                suspend = false;
                slow();
                seen = s + ":" + o.v;
            }
            return v + "m";
        });
        const start = () => {
            try {
                helper.forEach(function cb(v) {
                    if (String(v) === first && !p)
                        p = offload(H.BLAKE3, big, { get key() { suspend = true; a.eq(String(helper.next().value), got, "value"); return key; } });
                });
            } catch (e) { thrown = e.constructor.name; }
        };
        start();
        churn(120, 9, 9, 9);
        a.eq(thrown, "TypeError", "the running helper is refused");
        a.eq((await p).join(), KEYED, "digest");
        a.eq(seen, "alpha2:2", "helper locals after the suspension");
    });
}

const SEED = new Uint8Array(32).fill(5);
const MSG = "From: a@example.com\r\nSubject: x\r\n\r\nhi\r\n";
const RECORD = "v=DKIM1; k=ed25519; p=";

t.test("a then() callback kept past the await it belongs to does nothing", async (a) => {
    const sig = await sign(MSG, { domain: "example.com", selector: "s", privateKey: SEED });
    const kept = [];
    let resolve;
    const lookup = () => {
        const p = new Promise((r) => { resolve = r; });
        p.then = function (x, y) { kept.push(x, y); return Promise.prototype.then.call(this, x, y); };
        return p;
    };
    const v = verify(sig + MSG, { lookup });
    setTimeout(() => resolve(RECORD), 5);
    a.eq((await v)[0].status, "permerror", "verify result");
    for (let i = 0; i < 3; i++) for (const f of kept) f("late");
    a.ok(kept.length === 2, "both callbacks were kept and called after the verify");
});

t.test("a then() that delivers synchronously and then throws resolves once", async (a) => {
    const sig = await sign(MSG, { domain: "example.com", selector: "s", privateKey: SEED });
    const lookup = () => {
        const p = new Promise(() => {});
        p.then = function (x) { x(RECORD); throw new Error("then threw"); };
        return p;
    };
    a.eq((await verify(sig + MSG, { lookup }))[0].status, "permerror", "verify result");
});

const PRE = `
import { offload } from "dyna:async";
import * as H from "dyna:hash";
import { exit } from "dyna:sys";
const big = new Uint8Array(4 << 20).fill(7);
const key = new Uint8Array(32);
const start = (body) => offload(H.BLAKE3, big, { get key() { const s = "kept"; H.SHA256(big); body(s); return key; } });
`;
const child = (body, flags = []) => Exec(args()[0], [...flags, "--io-threads", "4", "-m", "-e", PRE + body]);

t.test("the process ends cleanly with suspended frames: exit, interrupt, uncaught error", (a) => {
    for (const [name, body, flags, code] of [
        ["exit from inside a suspended frame", "for (let i = 0; i < 8; i++) start((s) => { if (i === 3 && s === 'kept') exit(7); });", [], 7],
        ["exit from the host", "for (let i = 0; i < 8; i++) start(() => {}); exit(5);", [], 5],
        ["uncaught error at the host", "for (let i = 0; i < 8; i++) start(() => {}); setTimeout(() => { throw new Error('host'); }, 0);", [], 1],
        ["script end", "for (let i = 0; i < 8; i++) start((s) => { if (s !== 'kept') exit(9); });", [], 0],
        ["interrupt inside a resumed frame", "for (let i = 0; i < 4; i++) start(() => { [1].map(() => { for (;;) {} }); });", ["--timeout-ms", "300"], null],
    ]) {
        const r = child(body, flags);
        a.eq(r.signal, null, name + ": no signal; stderr " + String(r.stderr).slice(0, 400));
        if (code !== null) a.eq(r.code, code, name + ": exit code");
        else a.ok(r.code !== 0 && r.code !== 134 && r.code !== 139, name + ": fails without crashing, code " + r.code);
        a.ok(!/AddressSanitizer|runtime error:/.test(String(r.stderr)), name + ": sanitizer clean");
    }
});

await t.run();
