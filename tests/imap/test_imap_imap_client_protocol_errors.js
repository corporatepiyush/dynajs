// covers: dyna:imap.ImapClient
// test_imap_imap_client_protocol_errors.js -- every ImapError code from hostile or broken servers (imap_fake.js): limits.lineBytes,
// literalBytes, depth and items at their edges, NUL in a literal (rejected by default, RFC 9051 4.3), unknown tags,
// stray continuations, garbage, EOF mid-literal, NO/BAD with response codes; NO leaves the client usable.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap } from "./imap_fake.js";

const t = suite("test_imap_imap_client_protocol_errors");
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 3000, connectTimeoutMs: 3000, ...o });
const withReply = async (a, reply, o, code, what) => {
    const f = fakeImap({ on(cmd, x) { if (cmd.verb === "NOOP") { if (typeof reply === "function") return reply(x); return reply; } } });
    const c = client(f, o);
    await c.connect();
    const e = await a.rejects(c.noop(), { code }, what);
    f.close();
    return e;
};

t.test("NO and BAD carry responseCode and text; the client stays usable", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "DELETE") return "$T NO [NONEXISTENT] no such mailbox"; if (cmd.verb === "RENAME") return "$T BAD [CLIENTBUG] syntax"; } });
    const c = client(f);
    await c.connect();
    const e = await a.rejects(c.delete("x"), { code: "IMAP_NO" });
    a.eq(e && e.responseCode, "NONEXISTENT");
    a.eq(e && e.text, "no such mailbox");
    a.ok(e instanceof Error);
    const b = await a.rejects(c.rename("a", "b"), { code: "IMAP_BAD" });
    a.eq(b && b.responseCode, "CLIENTBUG");
    await c.noop();
    await c.close();
    f.close();
});

t.test("lineBytes edge: a line of exactly lineBytes passes, one more fails IMAP_PROTOCOL", async (a) => {
    const L = 1024;
    const pad = (n) => "* OK " + "x".repeat(n - 5) + "\r\n";
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return pad(L) + "$T OK done"; } });
    const c = client(f, { limits: { lineBytes: L } });
    await c.connect();
    await c.noop();
    a.ok(true, "line of lineBytes accepted");
    await c.close();
    f.close();
    await withReply(a, pad(L + 1) + "$T OK done", { limits: { lineBytes: L } }, "IMAP_PROTOCOL", "line of lineBytes+1");
});

t.test("literalBytes edges: 0 rejects any literal; n passes and n+1 fails", async (a) => {
    await withReply(a, "* 1 FETCH (BODY[] {1}\r\nx)\r\n$T OK done", { limits: { literalBytes: 0 } }, "IMAP_PROTOCOL", "literalBytes 0");
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 1 FETCH (BODY[] {8}\r\n12345678)\r\n$T OK done"; } });
    const c = client(f, { limits: { literalBytes: 8 } });
    await c.connect();
    await c.noop();
    await c.close();
    f.close();
    await withReply(a, "* 1 FETCH (BODY[] {9}\r\n123456789)\r\n$T OK done", { limits: { literalBytes: 8 } }, "IMAP_PROTOCOL", "literal 9 > 8");
});

t.test("depth and items caps", async (a) => {
    const nest = (n) => "(".repeat(n) + ")".repeat(n);
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 1 FETCH (X-N " + nest(3) + ")\r\n$T OK done"; } });
    const c = client(f, { limits: { depth: 4 } });
    await c.connect();
    await c.noop();
    await c.close();
    f.close();
    await withReply(a, "* 1 FETCH (X-N " + nest(4) + ")\r\n$T OK done", { limits: { depth: 4 } }, "IMAP_PROTOCOL", "depth 5 > 4");
    const g = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN ESEARCH", on(cmd) { if (/SEARCH/.test(cmd.verb)) return '* ESEARCH (TAG "' + cmd.tag + '") ALL 1:17\r\n$T OK done'; } });
    const d = client(g, { limits: { items: 16 } });
    await d.connect();
    const e = await a.rejects(d.search({ all: true }), Error, "17 results over items 16");
    a.ok(e && /IMAP_/.test(e.code), "an ImapError: " + (e && e.code));
    g.close();
});

t.test("NUL in a literal is IMAP_PROTOCOL by default; meta.nulInLiterals accepts it", async (a) => {
    await withReply(a, "* 1 FETCH (BODY[] {3}\r\na\x00b)\r\n$T OK done", {}, "IMAP_PROTOCOL", "NUL in literal");
    const f = fakeImap({ on(cmd) { if (cmd.verb === "FETCH") return "* 1 FETCH (BODY[] {3}\r\na\x00b)\r\n$T OK done"; } });
    const c = client(f, { meta: { nulInLiterals: true } });
    await c.connect();
    const out = [];
    for await (const m of c.fetch(1, { sections: [""] })) out.push(m);
    a.deep([...out[0].sections[""]], [97, 0, 98]);
    await c.close();
    f.close();
});

t.test("unknown tag, stray continuation, garbage, EOF mid-literal", async (a) => {
    await withReply(a, "Z9999 OK what", {}, "IMAP_PROTOCOL", "unknown tag");
    await withReply(a, "+ more please", {}, "IMAP_PROTOCOL", "stray continuation");
    await withReply(a, "\x01\x02garbage", {}, "IMAP_PROTOCOL", "garbage");
    await withReply(a, (x) => { x.send("* 1 FETCH (BODY[] {10}\r\nabc"); setTimeout(() => x.close(), 10); return null; }, {}, "IMAP_CONNECTION", "EOF mid-literal");
});

t.test("server sequence sets: items edge, huge and reversed ranges, COPYUID size mismatch", async (a) => {
    const reply = (all) => (cmd) => /SEARCH/.test(cmd.verb) ? '* ESEARCH (TAG "' + cmd.tag + '") ALL ' + all + "\r\n$T OK done" : undefined;
    let g = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN ESEARCH", on: reply("1:16") });
    let d = client(g, { limits: { items: 16 } });
    await d.connect();
    a.eq((await d.search({ all: true })).all.length, 16, "16 results at items 16");
    await d.close();
    g.close();
    for (const [all, lim] of [["1:17", { items: 16 }], ["1:4294967295", {}]]) {
        g = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN ESEARCH", on: reply(all) });
        d = client(g, { limits: lim });
        await d.connect();
        await a.rejects(d.search({ all: true }), { code: "IMAP_PROTOCOL" }, all + " over limits.items");
        g.close();
    }
    g = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN ESEARCH", on: reply("9:7") });
    d = client(g);
    await d.connect();
    a.deep([...(await d.search({ all: true })).all], [7, 8, 9], "reversed range 9:7 is 7:9");
    await d.close();
    g.close();
    g = fakeImap({ on(cmd) { if (cmd.verb === "COPY") return "$T OK [COPYUID 5 1:3 10:11] done"; } });
    d = client(g);
    await d.connect();
    await a.rejects(d.copy("1:3", "X"), { code: "IMAP_PROTOCOL" }, "COPYUID with sets of different size");
    g.close();
});

await t.run();
