// covers: contract dyna:pop3.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as POP from "dyna:pop3";

const t = suite("pop3-parametric");
const tr = createTracker("pop3");

t.test("Pop3Client option matrix, pre-connect/closed command rejections, and argument validation", async (a) => {
    const rng = makeRng(4405);
    const badOpts = [
        { host: 123, user: "u", pass: "p" },
        { host: "a\rb", user: "u", pass: "p" },
        { host: "a\0b", user: "u", pass: "p" },
        { host: "127.0.0.1", user: "u" },
        { host: "127.0.0.1", user: "u", pass: "p", port: 0 },
        { host: "127.0.0.1", user: "u", pass: "p", port: 70000 },
        { host: "127.0.0.1", user: "u", pass: "p", tls: "bogus" },
        { host: "127.0.0.1", user: "u", pass: "p", mechanisms: [] },
        { host: "127.0.0.1", user: "u", pass: "p", connectTimeoutMs: 0 },
        { host: "127.0.0.1", user: "u", pass: "p", commandTimeoutMs: 0 },
        { host: "127.0.0.1", user: "u", pass: "p", scramMaxIterations: 10 },
        { host: "127.0.0.1", user: "u", pass: "p", limits: { lineBytes: 10 } },
        { host: "127.0.0.1", user: "u", pass: "p", bogus: 1 },
        { host: "127.0.0.1", user: "u", pass: "p", dyna: { bogus: 1 } }
    ];
    for (let i = 0; i < sanScale(180, 60); i++) {
        a.throws(() => new POP.Pop3Client(badOpts[rng.int(badOpts.length)]), Error);
        tr.hitN("error", 2, "Pop3Client.badOpts");
    }

    const c = new POP.Pop3Client({
        host: "127.0.0.1",
        port: 110,
        tls: "none",
        user: "alice",
        pass: "secret",
        insecureAuth: true,
        mechanisms: ["PLAIN", "USER"],
        connectTimeoutMs: 100,
        commandTimeoutMs: 100,
        limits: { lineBytes: 4096, messageBytes: 65536 },
        dyna: { pipelining: true, utf8: true }
    });
    a.eq(c.closed, false);
    a.eq(c.capabilities, null);
    a.eq(c.stats().commands, 0);

    for (let i = 0; i < sanScale(40, 15); i++) {
        a.throws(() => c.list(0), RangeError);
        a.throws(() => c.list("1"), TypeError);
        a.throws(() => c.uidl(0), RangeError);
        a.throws(() => c.retr(0), RangeError);
        a.throws(() => c.top(0, 10), RangeError);
        a.throws(() => c.top(1, -1), RangeError);
        a.throws(() => c.dele(0), RangeError);
        a.throws(() => c.lang("bad lang!"), RangeError);
        tr.hitN("error", 4, "Pop3Client.badArgs");
    }

    await a.rejects(c.stat(), Error);
    await a.rejects(c.list(), Error);
    await a.rejects(c.list(1), Error);
    await a.rejects(c.uidl(), Error);
    await a.rejects(c.uidl(1), Error);
    await a.rejects(c.retr(1), Error);
    await a.rejects(c.top(1, 5), Error);
    await a.rejects(c.lang(), Error);
    await a.rejects(c.lang("*"), Error);
    await a.rejects(c.dele(1), Error);
    await a.rejects(c.noop(), Error);
    await a.rejects(c.rset(), Error);

    c.dispose();
    a.eq(c.closed, true);
    await c.close();
    tr.hitN("edge", 25, "Pop3Client.methods");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
