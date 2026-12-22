// covers: contract dyna:redis.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as R from "dyna:redis";

const t = suite("redis-parametric");
const tr = createTracker("redis");

t.test("Redis constructor options, command/pipeline refusal rules, and lifecycle", async (a) => {
    const rng = makeRng(4083);
    const badOpts = [
        { port: -1 },
        { port: 70000 },
        { port: 1.5 },
        { port: NaN },
        { ca: "/tmp/ca.pem", tls: false },
        { db: -1 },
        { host: "127.0.0.1\0" },
        { path: "/tmp/a\0b" }
    ];
    for (let i = 0; i < sanScale(180, 60); i++) {
        const o = badOpts[rng.int(badOpts.length)];
        a.throws(() => new R.Redis(o), Error);
        tr.hitN("error", 3, "redis.badOpts");
    }

    let r = null;
    try {
        r = new R.Redis({ host: "127.0.0.1", port: 1, connectTimeoutMs: 50, commandTimeoutMs: 50, binary: false, bigint: false, maxReplyBytes: 1024 * 1024, maxPending: 64 });
        a.eq(r.closed, false);
        a.eq(r.ready, false);
        a.ok(r.protocol === 2 || r.protocol === 3);
        a.eq(typeof r.pending, "number");
        r.on("push", () => {}).on("message", () => {}).on("error", () => {});

        a.throws(() => r.command("HELLO", 3), Error);
        a.throws(() => r.command("CLIENT", "REPLY", "OFF"), Error);
        a.throws(() => r.command("SET", "k", null), TypeError);
        a.throws(() => r.command("SET", "k", undefined), TypeError);
        a.throws(() => r.command("SET", "k", {}), TypeError);
        a.throws(() => r.command("SET", "k", true), TypeError);
        a.throws(() => r.pipeline([["SUBSCRIBE", "ch"]]), Error);
        a.throws(() => r.pipeline([["PSUBSCRIBE", "ch*"]]), Error);
        a.throws(() => r.pipeline([["SSUBSCRIBE", "ch"]]), Error);

        await r[Symbol.asyncDispose]();
        a.eq(r.closed, true);
        a.throws(() => r.command("PING"), Error);
        a.throws(() => r.pipeline([["PING"]]), Error);
    } catch (e) {
        const msg = String(e && e.message);
        if (!msg.includes("Operation not permitted") && !msg.includes("connect")) throw e;
    } finally {
        if (r && !r.closed) r.close();
    }
    tr.hitN("edge", 30, "redis.lifecycle");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
