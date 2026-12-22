// covers: contract dyna:imap.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as IM from "dyna:imap";

const t = suite("imap-parametric");
const tr = createTracker("imap");

t.test("encodeMailboxName and decodeMailboxName modified UTF-7 and UTF-8 round-trip sweeps", (a) => {
    const samples = [
        "INBOX",
        "Sent",
        "Archive/2026",
        "R&D & Finance",
        "Caf\u00e9/Na\u00efve",
        "\u65e5\u672c\u8a9e/\u30e1\u30fc\u30eb",
        "folder-&-test",
        "a&b&c",
        "\u041f\u0440\u0438\u0432\u0435\u0442",
        "Folder \u{1F4E7} Mail"
    ];
    for (const s of samples) {
        const mutf7 = IM.encodeMailboxName(s, false);
        a.eq(IM.decodeMailboxName(mutf7, false), s);
        const u8 = IM.encodeMailboxName(s, true);
        a.eq(u8, s);
        a.eq(IM.decodeMailboxName(u8, true), s);
        tr.hitN("roundtrip", 2, "mailboxName");
    }

    const rng = makeRng(4135);
    const alphabet = "abcXYZ0123456789 &-_/\u00e9\u00fc\u03b1\u0416\u4e2d";
    for (let i = 0; i < sanScale(180, 60); i++) {
        let s = "";
        const len = 1 + rng.int(24);
        for (let j = 0; j < len; j++) s += alphabet[rng.int(alphabet.length)];
        const enc = IM.encodeMailboxName(s);
        for (let k = 0; k < enc.length; k++) a.ok(enc.charCodeAt(k) >= 0x20 && enc.charCodeAt(k) <= 0x7E);
        a.eq(IM.decodeMailboxName(enc), s);
        tr.hitN("random", 2, "mutf7.rand");
    }

    a.throws(() => IM.encodeMailboxName("a\0b"), TypeError);
    a.throws(() => IM.encodeMailboxName("\uD800"), TypeError);
    a.throws(() => IM.decodeMailboxName("&invalid"), TypeError);
    a.throws(() => IM.decodeMailboxName("&-extra&"), TypeError);
    tr.hitN("error", 10, "mailboxName.errors");
});

t.test("ImapClient constructor option matrix, pre-connect rejection, stats, and disposal", async (a) => {
    const badOpts = [
        { host: 123 },
        { host: "a\rb" },
        { host: "a\nb" },
        { host: "a\0b" },
        { host: "127.0.0.1", port: 0 },
        { host: "127.0.0.1", port: 70000 },
        { host: "127.0.0.1", tls: "bogus" },
        { host: "127.0.0.1", mechanisms: [] },
        { host: "127.0.0.1", idleRefreshMs: 500 },
        { host: "127.0.0.1", connectTimeoutMs: 0 },
        { host: "127.0.0.1", commandTimeoutMs: 0 },
        { host: "127.0.0.1", scramMaxIterations: 100 },
        { host: "127.0.0.1", bogus: 1 },
        { host: "127.0.0.1", dyna: { bogus: 1 } },
        { host: "127.0.0.1", limits: { depth: 0 } }
    ];
    for (let i = 0; i < sanScale(60, 20); i++) {
        a.throws(() => new IM.ImapClient(badOpts[i % badOpts.length]), Error);
        tr.hitN("error", 2, "ImapClient.badOpts");
    }

    const c = new IM.ImapClient({
        host: "127.0.0.1",
        port: 143,
        tls: "none",
        user: "u",
        pass: "p",
        insecureAuth: true,
        mechanisms: ["PLAIN", "LOGIN"],
        enable: ["CONDSTORE"],
        idleRefreshMs: 5000,
        clientId: { name: "param" },
        connectTimeoutMs: 100,
        commandTimeoutMs: 100,
        limits: { lineBytes: 4096, literalBytes: 65536, depth: 16 },
        dyna: { pipelining: true, condstore: true, literalPlus: true, binary: false }
    });
    a.eq(c.closed, false);
    a.eq(c.selected, null);
    a.ok(c.capabilities instanceof Set);
    const st = c.stats();
    a.eq(st.commands, 0);
    c.onEvent = () => {};

    await a.rejects(c.noop(), Error);
    await a.rejects(c.list(), Error);
    await a.rejects(c.status("INBOX"), Error);
    await a.rejects(c.select("INBOX"), Error);
    await a.rejects(c.search({ all: true }), Error);
    await a.rejects(c.store("1", "add", ["\\Seen"]), Error);
    await a.rejects(c.copy("1", "Archive"), Error);
    await a.rejects(c.move("1", "Archive"), Error);
    await a.rejects(c.append("INBOX", "Subject: hi\r\n\r\nbody"), Error);
    await a.rejects(c.expunge(), Error);
    await a.rejects(c.namespaces(), Error);
    await a.rejects(c.create("Sub"), Error);
    await a.rejects(c.delete("Sub"), Error);
    await a.rejects(c.rename("A", "B"), Error);
    await a.rejects(c.subscribe("INBOX"), Error);
    await a.rejects(c.unsubscribe("INBOX"), Error);
    await a.rejects(c.unselect(), Error);
    await a.rejects(c.idle(), Error);

    c.dispose();
    a.eq(c.closed, true);
    await c.close();
    tr.hitN("edge", 30, "ImapClient.methods");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
