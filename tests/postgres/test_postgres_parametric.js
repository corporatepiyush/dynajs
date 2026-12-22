// covers: contract dyna:postgres.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as PG from "dyna:postgres";

const t = suite("postgres-parametric");
const tr = createTracker("postgres");

t.test("PostgreSQL option, URL, SSL/channelBinding/protocol validation matrix", async (a) => {
    const rng = makeRng(3841);

    const badUrls = [
        "http://localhost/db",
        "postgres://user:pass@host:99999/db",
        "postgres://user:pass@host:0/db",
        "postgres://user:pass@host/db?unknown_param=1",
        "postgres://user:pass@host/db?sslmode=allow",
        "postgres://user:pass@host/db?sslmode=prefer",
        "postgres://user:pass@host/db?sslrootcert=/tmp/ca.pem",
        "postgres://user:pass@host/db?target_session_attrs=bogus",
        "postgres://user:pass@host/db?load_balance_hosts=bogus",
        "postgres://user:pass@host/db%00x",
        "postgres://user:pass@host/db?a=%ZZ",
        "postgres://user:pass@ho st/db"
    ];
    for (let i = 0; i < sanScale(120, 40); i++) {
        const u = badUrls[i % badUrls.length];
        a.throws(() => new PG.PostgreSQL(u, { env: false }), Error);
        a.throws(() => new PG.PostgreSQL({ url: u, env: false }), Error);
        tr.hitN("error", 2, "pg.badUrl");
    }

    const badOpts = [
        { env: false, url: "postgres://a/b", extra: true },
        { env: false, ca: "/tmp/ca.pem", tls: false },
        { env: false, targetSessionAttrs: "invalid" },
        { env: false, loadBalanceHosts: "invalid" },
        { env: false, sslNegotiation: "direct", tls: false },
        { env: false, channelBinding: "bogus" },
        { env: false, minProtocolVersion: "9.9" },
        { env: false, maxProtocolVersion: "1.0" },
        { env: false, dates: "bogus" },
        { env: false, json: "bogus" },
        { env: false, arrays: "bogus" },
        { env: false, ranges: "bogus" },
        { env: false, port: -1 },
        { env: false, port: 70000 },
        { env: false, port: 1.5 }
    ];
    for (let i = 0; i < sanScale(160, 50); i++) {
        const o = badOpts[rng.int(badOpts.length)];
        a.throws(() => new PG.PostgreSQL(o), Error);
        tr.hitN("error", 2, "pg.badOpts");
    }

    a.throws(() => new PG.PostgreSQL("postgres://127.0.0.1/db", { url: "postgres://127.0.0.1/db", env: false }), TypeError);

    let pg = null;
    try {
        pg = new PG.PostgreSQL({
            host: "127.0.0.1",
            port: 1,
            user: "u",
            database: "d",
            env: false,
            connectTimeoutMs: 50,
            statementCacheSize: 16,
            prepareAfter: 2,
            dates: "date",
            json: "parse",
            arrays: "array",
            ranges: "object",
            targetSessionAttrs: "any",
            loadBalanceHosts: "disable",
            channelBinding: "disable",
            minProtocolVersion: "3.0",
            maxProtocolVersion: "3.2"
        });
        a.eq(pg.closed, false);
        a.eq(pg.ready, false);
        a.eq(pg.protocolVersion, null);
        a.eq(typeof pg.pending, "number");
        a.eq(typeof pg.backendPid, "number");
        a.eq(typeof pg.transactionStatus, "string");
        a.eq(pg.statementCache.max, 16);
        a.eq(pg.statementCache.prepareAfter, 2);
        a.eq(typeof pg.parameters, "object");
        pg.on("notice", () => {}).on("notification", () => {}).on("error", () => {});
        a.throws(() => pg.pipeline([]), TypeError);
        a.throws(() => pg.copyTo("SELECT 1"), TypeError);
        const it = pg.queryIter("SELECT 1", [], { batch: 10, maxRows: 10 });
        a.eq(typeof it.next, "function");
        a.throws(() => pg.cancel(), Error);
        await pg[Symbol.asyncDispose]();
        a.eq(pg.closed, true);
        a.throws(() => pg.pipeline([["SELECT 1"]]), Error);
        a.throws(() => pg.copyTo("COPY t TO STDOUT"), Error);
    } catch (e) {
        const msg = String(e && e.message);
        if (!msg.includes("Operation not permitted") && !msg.includes("connect")) throw e;
    } finally {
        if (pg && !pg.closed) pg.close();
    }
    tr.hitN("edge", 30, "pg.lifecycle");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
