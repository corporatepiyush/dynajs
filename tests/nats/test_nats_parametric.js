// covers: contract dyna:nats.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as NATS from "dyna:nats";

const t = suite("nats-parametric");
const tr = createTracker("nats");

t.test("subjectMatch, isValidSubject, isValidPattern parametric sweeps", (a) => {
    a.eq(NATS.isValidSubject("foo.bar.baz"), true);
    a.eq(NATS.isValidSubject(""), false);
    a.eq(NATS.isValidSubject("foo.*.baz"), false);
    a.eq(NATS.isValidSubject("foo.>"), false);
    a.eq(NATS.isValidSubject("foo..bar"), false);
    a.eq(NATS.isValidSubject("foo bar"), false);

    a.eq(NATS.isValidPattern("foo.*.baz"), true);
    a.eq(NATS.isValidPattern("foo.>"), true);
    a.eq(NATS.isValidPattern(">"), true);
    a.eq(NATS.isValidPattern("foo.>.bar"), false);
    a.eq(NATS.isValidPattern("foo.*bar"), false);
    a.eq(NATS.isValidPattern(""), false);

    const rng = makeRng(21572);
    const toks = ["orders", "us", "eu", "created", "updated", "v1", "v2", "metrics"];
    for (let i = 0; i < sanScale(180, 60); i++) {
        const depth = 1 + rng.int(5);
        const parts = Array.from({ length: depth }, () => toks[rng.int(toks.length)]);
        const subj = parts.join(".");
        a.eq(NATS.isValidSubject(subj), true);
        a.eq(NATS.isValidPattern(subj), true);
        a.eq(NATS.subjectMatch(subj, subj), true);
        a.eq(NATS.subjectMatch(">", subj), true);

        const idx = rng.int(depth);
        const starParts = parts.slice();
        starParts[idx] = "*";
        const starPat = starParts.join(".");
        a.eq(NATS.isValidPattern(starPat), true);
        a.eq(NATS.subjectMatch(starPat, subj), true);
        a.eq(NATS.subjectMatch(starPat, subj + ".extra"), false);

        const gtPat = parts.slice(0, idx).concat(">").join(".");
        a.eq(NATS.isValidPattern(gtPat), true);
        a.eq(NATS.subjectMatch(gtPat, subj), true);
        tr.hitN("random", 3, "nats.subjectMatch");
    }
});

t.test("NATSError and NATSClient constructor, listeners, and closed/invalid error matrix", async (a) => {
    const err = new NATS.NATSError("no responders", "503");
    a.ok(err instanceof Error);
    a.eq(err.code, "503");

    const c = new NATS.NATSClient("nats://127.0.0.1:4222", {
        name: "param-nats",
        headers: true,
        noResponders: true,
        echo: true,
        connectTimeoutMs: 50,
        maxPayload: 65536
    });
    a.eq(c.closed, false);
    a.eq(c.connected, false);
    const fn = () => {};
    c.on("error", fn).on("close", fn).off("error", fn).off("close");

    a.throws(() => c.publish("bad subject", "x"), Error);
    a.throws(() => c.subscribe("bad.>.pat", () => {}), Error);
    a.throws(() => c.request("a.b", "hi", { timeoutMs: 50 }), NATS.NATSError);
    a.throws(() => c.flush(), NATS.NATSError);
    await c[Symbol.asyncDispose]();
    a.eq(c.closed, true);

    a.throws(() => new NATS.NATSClient({ port: 70000 }), RangeError);
    a.throws(() => new NATS.NATSClient({ port: -1 }), RangeError);
    tr.hitN("error", 20, "NATSClient.validation");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
