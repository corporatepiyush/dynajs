// flags: --test-hooks
// covers: dyna:imap.ImapClient.download
// test_imap_imap_client_download.js -- streamed partial FETCH (RFC 9051 6.4.5 BODY[section]<origin.octets>, RFC 3516 BINARY)
// against imap_fake.js. Contract: one chunk command per pull (highWaterMark 0: nothing is fetched before a read), FETCH by
// sequence number for the first chunk then UID FETCH of the UID it returned, a short chunk ends the stream; replies for
// another section, kind or origin, without a UID, or longer than the chunk, are IMAP_PROTOCOL; a reply for another UID does not
// match the UID FETCH (an unsolicited fetch event, then IMAP_NO for no data); a mailbox change is IMAP_LOCAL.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep, latin1, CAPS } from "./imap_fake.js";

const t = suite("test_imap_imap_client_download");
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, ...o });
const MSG = Array.from({ length: 2500 }, (_, i) => String.fromCharCode(32 + (i * 7) % 95)).join("");
const RE = /^(\d+) \(UID (BODY|BINARY)(\.PEEK)?\[([^\]]*)\]<(\d+)\.(\d+)>\)$/;
const fetches = (f) => f.st.cmds.filter((x) => / (UID )?FETCH /.test(x));
const gcStorm = () => { gc(); for (const ms of [0, 2, 5, 10, 20, 40]) setTimeout(() => gc(), ms); };

function dl(msg, o = {}) {
    return (cmd) => {
        if (cmd.verb === "SELECT") return "* 3 EXISTS\r\n* OK [UIDVALIDITY 9] v\r\n$T OK [READ-WRITE] ok";
        if (cmd.verb !== "FETCH" && cmd.verb !== "UID FETCH") return undefined;
        const m = RE.exec(cmd.args);
        if (!m) return "$T BAD unexpected " + cmd.args;
        const off = +m[5], n = +m[6], piece = msg.slice(off, off + n);
        if (o.reply) { const r = o.reply({ cmd, m, off, n, piece }); if (r !== undefined) return r; }
        const kind = o.kind || m[2], sect = o.sect ?? m[4], org = o.noOrigin ? "" : "<" + (o.org ?? off) + ">";
        const lit = o.extra ? piece + "X" : piece;
        return (o.pre || "") + `* ${o.seq || 2} FETCH (UID ${o.uid || 7} ${kind}[${sect}]${org} {${lit.length}}\r\n${lit})\r\n$T OK done`;
    };
}
async function readAll(rs) {
    const r = rs.getReader();
    let s = "", n = 0;
    for (;;) {
        const { done, value } = await r.read();
        if (done) return { s, n };
        if (!(value instanceof Uint8Array)) throw new Error("chunk is not a Uint8Array");
        s += latin1(value);
        n++;
    }
}
async function setup(msg, o = {}, co = {}) {
    const f = fakeImap({ caps: o.caps, on: dl(msg, o) });
    const c = client(f, co);
    await c.connect();
    await c.select("INBOX");
    return { f, c };
}

t.test("chunks: FETCH by seq resolves the UID, then UID FETCH; bytes exact; a short chunk ends it", async (a) => {
    const { f, c } = await setup(MSG);
    const r = await readAll(c.download(2, "", { chunkBytes: 1000 }));
    a.eq(r.s, MSG);
    a.eq(r.n, 3, "1000 + 1000 + 500");
    const w = fetches(f);
    a.eq(w.length, 3);
    a.match(w[0], / FETCH 2 \(UID BODY\.PEEK\[\]<0\.1000>\)$/);
    a.match(w[1], / UID FETCH 7 \(UID BODY\.PEEK\[\]<1000\.1000>\)$/);
    a.match(w[2], / UID FETCH 7 \(UID BODY\.PEEK\[\]<2000\.1000>\)$/);
    await c.close();
    f.close();
});

t.test("exact multiple of chunkBytes ends on an empty literal; uid, peek false and a section", async (a) => {
    const { f, c } = await setup(MSG.slice(0, 2000));
    const r = await readAll(c.download(7, "1.2", { uid: true, peek: false, chunkBytes: 1000 }));
    a.eq(r.s.length, 2000);
    a.eq(r.n, 2, "the {0} reply enqueues nothing");
    const w = fetches(f);
    a.eq(w.length, 3);
    a.match(w[0], / UID FETCH 7 \(UID BODY\[1\.2\]<0\.1000>\)$/);
    a.match(w[2], /<2000\.1000>\)$/);
    await c.close();
    f.close();
});

t.test("back-pressure: nothing is fetched before a read, one command per read, cancel stops it", async (a) => {
    const { f, c } = await setup(MSG);
    const rs = c.download(2, "", { chunkBytes: 100 });
    await sleep(50);
    a.eq(fetches(f).length, 0, "highWaterMark 0: no FETCH before read()");
    const rd = rs.getReader();
    const x = await rd.read();
    a.eq(x.value.length, 100);
    await sleep(30);
    a.eq(fetches(f).length, 1, "one chunk per read");
    await rd.read();
    await sleep(30);
    a.eq(fetches(f).length, 2);
    await rd.cancel();
    await sleep(30);
    a.eq(fetches(f).length, 2, "no FETCH after cancel");
    await c.noop();
    await c.close();
    f.close();
});

t.test("no data is IMAP_NO; NO is IMAP_NO; the client stays usable", async (a) => {
    for (const reply of ["$T OK nothing", "$T NO [NONEXISTENT] gone"]) {
        const { f, c } = await setup(MSG, { reply: () => reply });
        await a.rejects(readAll(c.download(2)), { code: "IMAP_NO" }, reply);
        await c.noop();
        await c.close();
        f.close();
    }
});

t.test("hostile replies are IMAP_PROTOCOL: over-long literal, wrong origin, section, kind, missing UID; another UID is unsolicited (IMAP_NO)", async (a) => {
    const cases = [
        ["longer than the chunk", { extra: true }],
        ["wrong origin", { org: 5 }],
        ["wrong section", { sect: "TEXT" }],
        ["kind mismatch", { kind: "BINARY" }],
        ["missing UID", { reply: ({ off, piece }) => `* 2 FETCH (BODY[]<${off}> {${piece.length}}\r\n${piece})\r\n$T OK done` }],
        ["duplicate section", { reply: ({ off, piece }) => `* 2 FETCH (UID 7 BODY[]<${off}> {${piece.length}}\r\n${piece} BODY[]<${off}> {1}\r\nx)\r\n$T OK done` }],
    ];
    for (const [why, o] of cases) {
        const { f, c } = await setup(MSG, o);
        await a.rejects(readAll(c.download(2, "", { chunkBytes: 1000 })), { code: "IMAP_PROTOCOL" }, why);
        f.close();
    }
    let k = 0;
    const { f, c } = await setup(MSG, { reply: ({ off, piece }) => `* 2 FETCH (UID ${k++ ? 8 : 7} BODY[]<${off}> {${piece.length}}\r\n${piece})\r\n$T OK done` });
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await a.rejects(readAll(c.download(2, "", { chunkBytes: 1000 })), { code: "IMAP_NO" }, "a reply for another UID does not match UID FETCH 7: no data");
    a.ok(ev.length === 1 && ev[0].message.uid === 8, "the foreign reply is an unsolicited fetch event: " + JSON.stringify(ev.map((e) => e.message.uid)));
    f.close();
});

t.test("origin absent in the reply is accepted (RFC 9051 BINARY carries none); an unsolicited FLAGS FETCH is an event", async (a) => {
    const { f, c } = await setup(MSG, { noOrigin: true, pre: "* 2 FETCH (FLAGS (\\Seen))\r\n" });
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    const r = await readAll(c.download(2, "", { chunkBytes: 1000 }));
    a.eq(r.s, MSG);
    a.ok(ev.length >= 1 && ev.every((e) => e.type === "fetch" && e.message.seq === 2), "fetch events: " + ev.length);
    await c.close();
    f.close();
});

t.test("BINARY: needs BINARY or IMAP4rev2 (IMAP_LOCAL); wire BINARY.PEEK[1]; binary sections are part numbers", async (a) => {
    const g = await setup(MSG, { caps: "IMAP4rev1 AUTH=PLAIN" });
    await a.rejects(readAll(g.c.download(2, "1", { binary: true })), { code: "IMAP_LOCAL" });
    a.eq(fetches(g.f).length, 0, "nothing sent");
    await g.c.close();
    g.f.close();
    const { f, c } = await setup(MSG.slice(0, 300), { caps: "IMAP4rev1 AUTH=PLAIN BINARY" });
    const r = await readAll(c.download(2, "1", { binary: true, chunkBytes: 1000 }));
    a.eq(r.s.length, 300);
    a.match(fetches(f)[0], / FETCH 2 \(UID BINARY\.PEEK\[1\]<0\.1000>\)$/);
    a.throws(() => c.download(2, "TEXT", { binary: true }), TypeError);
    a.throws(() => c.download(2, "HEADER", { binary: true }), TypeError);
    await c.close();
    f.close();
});

t.test("a SELECT between chunks is IMAP_LOCAL; close() mid-download is IMAP_CLOSED", async (a) => {
    const { f, c } = await setup(MSG);
    const rd = c.download(2, "", { chunkBytes: 1000 }).getReader();
    await rd.read();
    await c.select("INBOX");
    await a.rejects(rd.read(), { code: "IMAP_LOCAL" }, "mailbox changed");
    const rd2 = c.download(2, "", { chunkBytes: 1000 }).getReader();
    await rd2.read();
    await c.close();
    await a.rejects(rd2.read(), { code: "IMAP_CLOSED" });
    await a.rejects(readAll(c.download(2)), { code: "IMAP_CLOSED" }, "after close");
    f.close();
    const g = fakeImap({ on: dl(MSG) });
    const d = client(g);
    await a.rejects(readAll(d.download(2)), { code: "IMAP_CLOSED" }, "before connect");
    g.close();
});

t.test("argument edges and limits", async (a) => {
    const { f, c } = await setup(MSG, {}, { limits: { literalBytes: 500 } });
    for (const v of [0, -1, 1.5, 4294967296, NaN, "1", 1n, undefined]) a.throws(() => c.download(v), RangeError, "seq " + String(v));
    a.ok(c.download(4294967295), "seq max");
    for (const v of [0, 501, 1.5, -1]) a.throws(() => c.download(1, "", { chunkBytes: v }), RangeError, "chunkBytes " + v);
    a.ok(c.download(1, "", { chunkBytes: 500 }), "chunkBytes = literalBytes");
    for (const s of ["BOGUS", "1.", "0", "HEADER.FIELDS (A", "a\0b", "x".repeat(5000)]) a.throws(() => c.download(1, s), TypeError, "section " + JSON.stringify(s.slice(0, 20)));
    a.throws(() => c.download(1, 5), TypeError);
    a.throws(() => c.download(1, "", { bogus: 1 }), TypeError);
    a.throws(() => c.download(1, "", 5), TypeError);
    a.throws(() => c.download(1, "", { chunkBytes: { valueOf() { throw new Error("vo"); } } }), /vo/);
    a.throws(() => c.download(1, "", Object.defineProperty({}, "uid", { get() { throw new Error("g"); }, enumerable: true })), /g/);
    a.throws(() => c.download(1, { toString() { throw new Error("ts"); } }), TypeError, "section must be a primitive string");
    a.throws(() => ImapClient.prototype.download.call({}, 1), TypeError);
    const r = await readAll(c.download(2));
    a.eq(r.s, MSG, "default chunk = min(1 MiB, literalBytes)");
    a.eq(fetches(f).filter((x) => /<\d+\.500>/.test(x)).length, 6, "500-octet chunks");
    await c.close();
    f.close();
});

t.test("a dropped client and stream keep working across GC", async (a) => {
    const g = fakeImap({ on: dl(MSG), delay: 10 });
    const s = await (async () => {
        const c = client(g);
        await c.connect();
        await c.select("INBOX");
        const rs = c.download(2, "", { chunkBytes: 700 });
        gcStorm();
        return readAll(rs);
    })();
    gcStorm();
    a.eq(s.s, MSG);
    g.close();
}, { timeoutMs: 10000 });

await t.run();
