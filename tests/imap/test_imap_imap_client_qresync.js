// covers: dyna:imap.ImapClient
// test_imap_imap_client_qresync.js -- CONDSTORE/QRESYNC (RFC 7162) against imap_fake.js.
// Oracles: RFC 7162 3.2.5.1 example (SELECT with QRESYNC, VANISHED (EARLIER), FETCH with MODSEQ), 3.2.7 CLOSED,
// 3.2.10 VANISHED decrements EXISTS, 3.2.6 UID FETCH (CHANGEDSINCE n VANISHED), the I2b CONDSTORE gates and limits.items.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep, CAPS } from "./imap_fake.js";

const t = suite("test_imap_imap_client_qresync");
const QCAPS = CAPS + " QRESYNC";
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, enable: ["QRESYNC"], ...o });
const collect = async (it) => { const out = []; for await (const m of it) out.push(m); return out; };
const last = (f, re) => f.st.cmds.filter((x) => re.test(x)).pop();
const SEL = "* 314 EXISTS\r\n* OK [UIDVALIDITY 67890007] UIDVALIDITY\r\n* OK [UIDNEXT 567] Predicted next UID\r\n"
    + "* FLAGS (\\Answered \\Flagged \\Draft \\Deleted \\Seen)\r\n* OK [PERMANENTFLAGS (\\Answered \\Flagged \\Draft \\Deleted \\Seen \\*)] Permanent flags\r\n"
    + "* OK [HIGHESTMODSEQ 20060128194045007] Highest mailbox mod-sequence\r\n";

t.test("RFC 7162 3.2.5.1: SELECT (QRESYNC ...) wire, VANISHED (EARLIER) into selected.vanished, FETCH to onEvent", async (a) => {
    const f = fakeImap({ caps: QCAPS, on(cmd) {
        if (cmd.verb === "SELECT") return SEL + "* VANISHED (EARLIER) 41,43:116,118,120:211,214:540\r\n"
            + "* 49 FETCH (UID 117 FLAGS (\\Seen \\Answered) MODSEQ (20050817194045000))\r\n"
            + "* 50 FETCH (UID 119 FLAGS (\\Draft $MDNSent) MODSEQ (20050817194045000))\r\n"
            + "* 51 FETCH (UID 541 FLAGS (\\Seen $Forwarded) MODSEQ (20050817194045000))\r\n$T OK [READ-WRITE] mailbox selected";
    } });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    a.ok(f.st.enabled.includes("QRESYNC") && !f.st.enabled.includes("CONDSTORE"), "ENABLE QRESYNC (implies CONDSTORE): " + f.st.enabled);
    const s = await c.select("INBOX", { qresync: { uidValidity: 67890007, modseq: 20050715194045000n, knownUids: "41,43:211,214:541" } });
    a.match(last(f, /SELECT/), / SELECT INBOX \(QRESYNC \(67890007 20050715194045000 41,43:211,214:541\)\)$/);
    a.eq(s.exists, 314);
    a.eq(s.uidValidity, 67890007);
    a.eq(s.uidNext, 567);
    a.eq(s.highestModseq, 20060128194045007n);
    a.ok(s.vanished instanceof Uint32Array, "vanished is a Uint32Array");
    a.eq(s.vanished.length, 1 + 74 + 1 + 92 + 327, "41, 43:116, 118, 120:211, 214:540");
    a.deep([s.vanished[0], s.vanished[1], s.vanished[74], s.vanished[75], s.vanished[76], s.vanished.at(-1)], [41, 43, 116, 118, 120, 540]);
    a.deep(ev.map((e) => e.type), ["fetch", "fetch", "fetch"], "no vanished event during the qresync SELECT");
    a.deep(ev.map((e) => [e.message.seq, e.message.uid, e.message.modseq]), [[49, 117, 20050817194045000n], [50, 119, 20050817194045000n], [51, 541, 20050817194045000n]]);
    await c.close();
    f.close();
});

t.test("seqMatch wire and argument edges", async (a) => {
    const f = fakeImap({ caps: QCAPS, on(cmd) { if (cmd.verb === "SELECT" || cmd.verb === "EXAMINE") return SEL + "$T OK [READ-WRITE] ok"; } });
    const c = client(f);
    await c.connect();
    await c.select("INBOX", { readOnly: true, qresync: { uidValidity: 1, modseq: 2, knownUids: [5, 1, 3], seqMatch: { seqs: "1,3", uids: [10, 12] } } });
    a.match(last(f, /EXAMINE/), / EXAMINE INBOX \(QRESYNC \(1 2 1,3,5 \(1,3 10,12\)\)\)$/);
    await c.select("INBOX", { qresync: { uidValidity: 4294967295, modseq: 2n ** 63n - 1n } });
    a.match(last(f, /SELECT/), / SELECT INBOX \(QRESYNC \(4294967295 9223372036854775807\)\)$/);
    const q = (o) => () => c.select("INBOX", { qresync: { uidValidity: 1, modseq: 1, ...o } });
    for (const v of [0, 4294967296, 1.5, -1, NaN]) a.throws(q({ uidValidity: v }), RangeError, "uidValidity " + v);
    for (const v of [0, 0n, -1n, 2n ** 63n, 1.5]) a.throws(q({ modseq: v }), RangeError, "modseq " + v);
    a.throws(q({ bogus: 1 }), TypeError, "unknown key");
    a.throws(() => c.select("INBOX", { qresync: 5 }), TypeError);
    a.throws(() => c.select("INBOX", { qresync: { modseq: 1 } }), RangeError, "uidValidity missing");
    a.throws(q({ knownUids: "1:*" }), TypeError, "known-uids has no *");
    a.throws(q({ knownUids: "$" }), TypeError, "no $");
    a.throws(q({ seqMatch: { seqs: "3,1", uids: "5,6" } }), RangeError, "seq-match ascending");
    a.throws(q({ seqMatch: { seqs: "1:3", uids: "6:5" } }), RangeError, "ranges ascending");
    a.throws(q({ seqMatch: { seqs: "1" } }), TypeError, "uids missing");
    a.throws(q({ seqMatch: { seqs: "1", uids: "2", x: 1 } }), TypeError, "unknown seqMatch key");
    a.throws(q({ seqMatch: 3 }), TypeError);
    const boom = { get() { throw new RangeError("boom"); }, enumerable: true };
    for (const k of ["uidValidity", "modseq", "knownUids", "seqMatch"]) a.throws(() => c.select("INBOX", { qresync: Object.defineProperty({ uidValidity: 1, modseq: 1 }, k, boom) }), /boom/, "getter " + k);
    a.throws(() => c.select("INBOX", { qresync: new Proxy({}, { ownKeys() { throw new Error("trap"); } }) }), /trap/);
    a.throws(q({ uidValidity: { valueOf() { throw new Error("vo"); } } }), /vo/);
    a.eq(f.st.cmds.filter((x) => / (SELECT|EXAMINE) /.test(x)).length, 2, "nothing sent for the throws");
    await c.close();
    f.close();
});

t.test("gates: qresync and fetch vanished need QRESYNC enabled; condstore without CONDSTORE; search modseq at any depth", async (a) => {
    const f = fakeImap({ caps: QCAPS });
    const c = client(f, { enable: ["CONDSTORE"] });
    await c.connect();
    await a.rejects(c.select("INBOX", { qresync: { uidValidity: 1, modseq: 1 } }), { code: "IMAP_LOCAL" }, "offered but not enabled");
    await a.rejects(collect(c.fetch("1:*", { uid: true, changedSince: 1n, vanished: true })), { code: "IMAP_LOCAL" });
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN ESEARCH" });
    const d = client(g);
    await d.connect();
    await a.rejects(d.select("INBOX", { condstore: true }), { code: "IMAP_LOCAL" }, "select condstore without CONDSTORE");
    for (const q of [{ modseq: 1n }, { and: [{ all: true }, { not: { modseq: 5 } }] }, { or: [{ all: true }, { and: [{ modseq: 2n }] }] }])
        await a.rejects(d.search(q), { code: "IMAP_LOCAL" }, "search modseq " + JSON.stringify(q, (k, v) => typeof v === "bigint" ? String(v) : v));
    await d.search({ all: true });
    a.ok(!g.st.cmds.some((x) => /CONDSTORE|MODSEQ/.test(x)), "nothing gated was sent");
    await d.close();
    g.close();
    const k = fakeImap({ caps: CAPS });
    const e = client(k, { meta: { condstore: false } });
    await e.connect();
    await a.rejects(e.select("INBOX", { condstore: true }), { code: "IMAP_LOCAL" }, "meta.condstore false");
    a.ok(!(k.st.enabled || []).some((x) => /CONDSTORE|QRESYNC/.test(x)), "no ENABLE CONDSTORE with meta.condstore false: " + k.st.enabled);
    await e.close();
    k.close();
});

t.test("VANISHED outside SELECT: EXISTS decremented, vanished event; expunge() resolves the UIDs", async (a) => {
    let n = 0;
    const f = fakeImap({ caps: QCAPS, on(cmd) {
        if (cmd.verb === "SELECT") return SEL + "$T OK [READ-WRITE] ok";
        if (cmd.verb === "NOOP") return (n++ ? "* VANISHED 1:400\r\n" : "* VANISHED 5,7:8\r\n") + "$T OK noop";
        if (cmd.verb === "EXPUNGE") return "* VANISHED 3:4\r\n* VANISHED 9\r\n$T OK expunged";
    } });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    await c.select("INBOX");
    await c.noop();
    a.eq(c.selected.exists, 311, "314 - 3");
    a.deep(ev.map((e) => [e.type, [...e.uids], e.earlier]), [["vanished", [5, 7, 8], false]]);
    a.deep([...(await c.expunge())], [3, 4, 9], "UIDs from VANISHED");
    a.eq(c.selected.exists, 308);
    await c.noop();
    a.eq(c.selected.exists, 0, "clamped at 0");
    await c.close();
    f.close();
});

t.test("limits.items bounds every VANISHED set and the EARLIER accumulation; malformed sets are IMAP_PROTOCOL", async (a) => {
    const run = async (resp, sel) => {
        const f = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN ENABLE CONDSTORE QRESYNC", on(cmd) {
            if (cmd.verb === "SELECT") return SEL + (sel || "") + "$T OK [READ-WRITE] ok";
            if (cmd.verb === "NOOP") return resp + "$T OK noop";
        } });
        const c = client(f, { limits: { items: 16 } });
        const ev = [];
        c.onEvent = (e) => ev.push(e);
        await c.connect();
        let r;
        try {
            await c.select("INBOX", sel ? { qresync: { uidValidity: 1, modseq: 1 } } : undefined);
            await c.noop();
            r = "ok";
        } catch (e) { r = e.code; }
        c.dispose();
        f.close();
        return [r, ev];
    };
    let [r, ev] = await run("* VANISHED 1:16\r\n");
    a.eq(r, "ok", "16 = items");
    a.eq(ev[0].uids.length, 16);
    [r] = await run("* VANISHED 1:17\r\n");
    a.eq(r, "IMAP_PROTOCOL", "17 > items");
    [r] = await run("* VANISHED 1:4294967295\r\n");
    a.eq(r, "IMAP_PROTOCOL", "huge range");
    [r] = await run("", "* VANISHED (EARLIER) 1:10\r\n* VANISHED (EARLIER) 11:16\r\n");
    a.eq(r, "ok", "cumulative 16");
    [r] = await run("", "* VANISHED (EARLIER) 1:10\r\n* VANISHED (EARLIER) 11:17\r\n");
    a.eq(r, "IMAP_PROTOCOL", "cumulative 17");
    for (const bad of ["* VANISHED 0\r\n", "* VANISHED 5:*\r\n", "* VANISHED *\r\n", "* VANISHED abc\r\n", "* VANISHED 1,,2\r\n", "* VANISHED 4294967296\r\n", "* VANISHED (EARLIER)\r\n", "* VANISHED (LATER) 1\r\n", "* VANISHED\r\n", "* VANISHED 1 2\r\n"]) {
        [r] = await run(bad);
        a.eq(r, "IMAP_PROTOCOL", JSON.stringify(bad));
    }
});

t.test("[CLOSED] during a second SELECT drops the previous mailbox's values", async (a) => {
    let k = 0;
    const f = fakeImap({ caps: QCAPS, on(cmd) {
        if (cmd.verb === "SELECT") return k++ === 0 ? SEL + "$T OK [READ-WRITE] ok"
            : "* 999 EXISTS\r\n* OK [UIDNEXT 999] stale\r\n* OK [HIGHESTMODSEQ 99] stale\r\n* OK [CLOSED] previous closed\r\n* 5 EXISTS\r\n* OK [UIDVALIDITY 7] v\r\n$T OK [READ-WRITE] ok";
    } });
    const c = client(f);
    await c.connect();
    await c.select("A");
    const s = await c.select("B", { qresync: { uidValidity: 7, modseq: 1 } });
    a.eq(s.exists, 5);
    a.eq(s.uidNext, 0, "stale UIDNEXT dropped");
    a.eq(s.highestModseq, null, "stale HIGHESTMODSEQ dropped");
    a.deep(s.flags, []);
    a.eq(s.vanished.length, 0);
    await c.close();
    f.close();
});

t.test("fetch vanished: UID FETCH (CHANGEDSINCE n VANISHED), earlier event, messages yielded; argument errors", async (a) => {
    const f = fakeImap({ caps: QCAPS, on(cmd) {
        if (cmd.verb === "SELECT") return SEL + "$T OK [READ-WRITE] ok";
        if (cmd.verb === "UID FETCH") return "* VANISHED (EARLIER) 300:310,405,411\r\n* 1 FETCH (UID 4 MODSEQ (65402) FLAGS (\\Seen))\r\n$T OK done";
    } });
    const c = client(f);
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    await c.select("INBOX");
    const m = await collect(c.fetch("1:*", { uid: true, flags: true, changedSince: 12345n, vanished: true }));
    a.match(last(f, /UID FETCH/), / UID FETCH 1:\* \(UID FLAGS MODSEQ\) \(CHANGEDSINCE 12345 VANISHED\)$/);
    a.deep(m.map((x) => [x.uid, x.modseq]), [[4, 65402n]]);
    a.deep(ev.map((e) => [e.type, e.uids.length, e.earlier]), [["vanished", 13, true]]);
    a.eq(c.selected.exists, 314, "EARLIER does not change EXISTS");
    a.throws(() => c.fetch("1:*", { changedSince: 1n, vanished: true }), TypeError, "needs uid");
    a.throws(() => c.fetch("1:*", { uid: true, vanished: true }), TypeError, "needs changedSince");
    await collect(c.fetch("1:*", { uid: true, changedSince: 1n, vanished: false }));
    a.match(last(f, /UID FETCH/), /\(CHANGEDSINCE 1\)$/, "vanished false: plain CHANGEDSINCE");
    await c.close();
    f.close();
});

await t.run();
