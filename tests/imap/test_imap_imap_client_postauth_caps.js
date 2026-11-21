// flags: --test-hooks
// covers: dyna:imap.ImapClient -- capability-dependent wire forms use the post-login capabilities (RFC 9051 6.2, 7.2.2)
// Commands issued while connect() runs are validated at call time (sync TypeError/RangeError, option getters read once)
// and shaped only when the client is ready: a fake server whose post-auth CAPABILITY adds or removes LITERAL+, MOVE,
// UIDPLUS, ESEARCH, SEARCHRES, LIST-EXTENDED/STATUS, SPECIAL-USE, CREATE-SPECIAL-USE, CONDSTORE, UTF8=ACCEPT, UNSELECT,
// NAMESPACE and STATUS=SIZE must see the post-auth form; gates (IMAP_LOCAL) use the same set. Before connect(): IMAP_CLOSED.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep } from "./imap_fake.js";

const t = suite("test_imap_imap_client_postauth_caps");
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, ...o });
const FULL = "IMAP4rev1 AUTH=PLAIN SASL-IR LITERAL+ ENABLE MOVE UIDPLUS ESEARCH SEARCHRES LIST-EXTENDED LIST-STATUS SPECIAL-USE CREATE-SPECIAL-USE CONDSTORE UTF8=ACCEPT UNSELECT NAMESPACE STATUS=SIZE";
const BARE = "IMAP4rev1 AUTH=PLAIN SASL-IR";
const J = (v) => JSON.stringify(v, (k, x) => (typeof x === "bigint" ? String(x) : x));
const settle = (p) => p.then((v) => ({ ok: v }), (e) => ({ code: e && e.code, msg: e && e.message }));
const drain = async (it) => { const out = []; try { for await (const m of it) out.push(m); return { ok: out }; } catch (e) { return { code: e.code, msg: e.message }; } };
const cmdsOf = (f) => f.st.cmds.map((x) => x.replace(/^A\d+ /, ""));
const onDefault = (cmd) => {
    if (/SEARCH/.test(cmd.verb)) return "$T OK done";
    if (cmd.verb === "LIST" || cmd.verb === "LSUB") return "$T OK list";
    if (cmd.verb === "STATUS") return "* STATUS INBOX (MESSAGES 1 SIZE 5)\r\n$T OK status";
    if (cmd.verb === "FETCH") return "$T OK done";
};

function issueAll(c) {
    return {
        list: settle(c.list("", "*", { status: ["messages", "size"] })),
        lsub: settle(c.list("", "%", { subscribed: true })),
        select: settle(c.select("INBOX", { condstore: true })),
        search: settle(c.search({ subject: "über" })),
        save: settle(c.search({ all: true }, { save: true })),
        move: settle(c.move([7, 8], "Trash", { uid: true })),
        create: settle(c.create("x", { specialUse: "\\Archive" })),
        status: settle(c.status("INBOX", ["messages", "size"])),
        ns: settle(c.namespaces()),
        append: settle(c.append("Sent", "hello")),
        fetch: drain(c.fetch(1, { flags: true, changedSince: 5n })),
        expunge: settle(c.expunge([7])),
        unselect: settle(c.unselect()),
    };
}
const all = async (o) => { const r = {}; for (const k of Object.keys(o)) r[k] = await o[k]; return r; };

t.test("greeting offers every extension, post-auth CAPABILITY drops them: commands issued during connect use the post-auth set", async (a) => {
    const f = fakeImap({ caps: FULL, authCaps: BARE, on: onDefault });
    const c = client(f);
    const cp = c.connect();
    const ps = issueAll(c);
    await cp;
    const r = await all(ps);
    const w = cmdsOf(f);
    a.ok(!w.some((x) => /^ENABLE/.test(x)), "no ENABLE: the post-auth set has none: " + JSON.stringify(w));
    a.ok(w.includes('LIST "" "*"'), "plain LIST without RETURN: " + JSON.stringify(w));
    a.ok(w.includes('LSUB "" "%"'), "LSUB without LIST-EXTENDED");
    a.ok(!w.some((x) => /SELECT/.test(x)), "select condstore without CONDSTORE never reaches the wire");
    a.ok(w.some((x) => /^SEARCH CHARSET UTF-8 SUBJECT \{\d+\}/.test(x)), "SEARCH with CHARSET, no RETURN (no ESEARCH, no UTF8=ACCEPT)");
    a.ok(w.some((x) => /^APPEND Sent \{5\}\r\n/.test(x)), "synchronizing literal: LITERAL+ gone after auth: " + JSON.stringify(w.filter((x) => /APPEND/.test(x))));
    for (const k of ["select", "save", "move", "create", "status", "ns", "fetch", "expunge", "unselect"]) a.eq(r[k].code, "IMAP_LOCAL", k + " gated on the post-auth set: " + J(r[k]));
    for (const k of ["list", "lsub", "search", "append"]) a.ok("ok" in r[k], k + " resolved: " + J(r[k]));
    a.ok(!w.some((x) => /MOVE|CREATE|STATUS|NAMESPACE|EXPUNGE|UNSELECT|CHANGEDSINCE|RETURN/.test(x)), "gated commands never reach the wire: " + JSON.stringify(w));
    a.ok(!c.capabilities.has("MOVE") && c.capabilities.has("IMAP4REV1"), "capabilities are the post-auth set");
    await c.close();
    f.close();
});

t.test("greeting offers nothing, post-auth CAPABILITY adds every extension: extended forms during connect and when ready", async (a) => {
    const f = fakeImap({ caps: BARE, authCaps: FULL, on: onDefault });
    const c = client(f, { enable: ["UTF8=ACCEPT"] });
    const cp = c.connect();
    const ps = issueAll(c);
    await cp;
    const r = await all(ps);
    const w = cmdsOf(f);
    a.ok(w.includes("ENABLE UTF8=ACCEPT"), "ENABLE from the post-auth set: " + JSON.stringify(w));
    a.ok(w.includes('LIST "" "*" RETURN (SPECIAL-USE STATUS (MESSAGES SIZE))'), "LIST-EXTENDED RETURN: " + JSON.stringify(w));
    a.ok(w.includes('LIST (SUBSCRIBED) "" "%" RETURN (SPECIAL-USE)'), "LIST (SUBSCRIBED)");
    a.ok(w.includes("SELECT INBOX (CONDSTORE)"), "SELECT (CONDSTORE): CONDSTORE offered, not enabled");
    a.ok(w.some((x) => /^SEARCH RETURN \(MIN MAX COUNT ALL\) SUBJECT /.test(x)) && !w.some((x) => /CHARSET/.test(x)), "ESEARCH, UTF8=ACCEPT enabled: no CHARSET: " + JSON.stringify(w.filter((x) => /SEARCH/.test(x))));
    a.ok(w.includes("SEARCH RETURN (SAVE MIN MAX COUNT ALL) ALL"), "SEARCHRES save");
    a.ok(w.includes("UID MOVE 7:8 Trash"), "MOVE");
    a.ok(w.includes("CREATE x (USE (\\Archive))"), "CREATE-SPECIAL-USE");
    a.ok(w.includes("STATUS INBOX (MESSAGES SIZE)"), "STATUS=SIZE");
    a.ok(w.includes("NAMESPACE"), "NAMESPACE");
    a.ok(w.some((x) => /^APPEND Sent \{5\+\}\r\nhello$/.test(x)), "LITERAL+ after auth");
    a.ok(w.includes("FETCH 1 (FLAGS MODSEQ) (CHANGEDSINCE 5)"), "CHANGEDSINCE");
    a.ok(w.includes("UID EXPUNGE 7"), "UID EXPUNGE");
    a.ok(w.includes("UNSELECT"), "UNSELECT");
    for (const k of Object.keys(r)) a.ok("ok" in r[k], k + " resolved: " + J(r[k]));
    const n0 = f.st.cmds.length;
    await c.list("", "*", { status: ["messages", "size"] });
    a.eq(cmdsOf(f).slice(n0).join("|"), 'LIST "" "*" RETURN (SPECIAL-USE STATUS (MESSAGES SIZE))', "same shape when issued ready");
    await c.close();
    f.close();
});

t.test("CAPABILITY in the tagged login OK replaces the greeting set: MOVE gone -> UIDPLUS fallback", async (a) => {
    const f = fakeImap({
        caps: "IMAP4rev1 AUTH=PLAIN SASL-IR MOVE", okCaps: "IMAP4rev1 UIDPLUS",
        on(cmd) {
            if (cmd.verb === "UID COPY") return "$T OK [COPYUID 9 7:8 100:101] done";
            if (cmd.verb === "UID STORE") return "$T OK stored";
            if (cmd.verb === "UID EXPUNGE") return "* 1 EXPUNGE\r\n* 1 EXPUNGE\r\n$T OK done";
        },
    });
    const c = client(f);
    const cp = c.connect();
    const sel = c.select("INBOX");
    const mv = c.move([7, 8], "Trash", { uid: true });
    await cp;
    await sel;
    const r = await mv;
    a.deep(cmdsOf(f).slice(-3), ["UID COPY 7:8 Trash", "UID STORE 7:8 +FLAGS.SILENT (\\Deleted)", "UID EXPUNGE 7:8"], "fallback from the OK [CAPABILITY] set");
    a.deep([...r.dest], [100, 101]);
    await c.close();
    f.close();
});

t.test("before connect(): every command rejects IMAP_CLOSED (IMAP_LOCAL gates do not run on the empty set), nothing is sent", async (a) => {
    const f = fakeImap({ caps: FULL, on: onDefault });
    const c = client(f);
    const r = await all(issueAll(c));
    for (const k of Object.keys(r)) a.eq(r[k].code, "IMAP_CLOSED", k + ": " + J(r[k]));
    a.eq(f.st.conns, 0, "no connection");
    await c.connect();
    const n0 = f.st.cmds.length;
    await c.noop();
    a.deep(cmdsOf(f).slice(n0), ["NOOP"], "the earlier calls left nothing queued");
    await c.close();
    f.close();
});

t.test("login fails: commands queued during connect reject and are never shaped or sent", async (a) => {
    const f = fakeImap({ caps: FULL, pass: "other" });
    const c = client(f);
    const cp = settle(c.connect());
    const ps = issueAll(c);
    a.eq((await cp).code, "IMAP_AUTH");
    const r = await all(ps);
    for (const k of Object.keys(r)) a.eq(r[k].code, "IMAP_AUTH", k + ": " + J(r[k]));
    a.ok(!cmdsOf(f).some((x) => /LIST|SELECT|SEARCH|MOVE|CREATE|STATUS|NAMESPACE|APPEND|FETCH|EXPUNGE|UNSELECT/.test(x)), "nothing after AUTHENTICATE: " + JSON.stringify(cmdsOf(f)));
    f.close();
});

t.test("hostile option getters and Proxies run exactly once per call, before connect, during connect and when ready", async (a) => {
    const f = fakeImap({ caps: BARE, authCaps: FULL, on: onDefault });
    const c = client(f);
    const counts = {};
    const bag = (name, o) => new Proxy(o, { get(tg, k, rcv) { if (typeof k === "string") counts[name + "." + k] = (counts[name + "." + k] || 0) + 1; return Reflect.get(tg, k, rcv); } });
    const calls = () => [
        c.list("", "*", bag("list", { subscribed: true, specialUse: true, status: bag("items", ["messages", "size"]) })),
        c.select("INBOX", bag("select", { condstore: true })),
        c.search({ all: true }, bag("search", { save: true })),
        c.create("y", bag("create", { specialUse: "\\Trash" })),
        c.move(1, "T", bag("move", { uid: true })),
    ].map(settle);
    const snap = () => { const s = { ...counts }; for (const k of Object.keys(counts)) delete counts[k]; return s; };
    await Promise.all(calls());
    const idle = snap();
    const cp = c.connect();
    const during = calls();
    const conn = snap();
    await cp;
    await Promise.all(during);
    const late = snap();
    await Promise.all(calls());
    const ready = snap();
    a.deep(late, {}, "no getter runs when the command is shaped later");
    a.deep(conn, idle, "same reads during connect as before connect");
    a.deep(ready, idle, "same reads when ready");
    for (const k of ["list.subscribed", "list.specialUse", "list.status", "select.condstore", "search.save", "create.specialUse", "move.uid", "items.0", "items.1"]) a.eq(idle[k], 1, k + " read once: " + JSON.stringify(idle));
    await c.close();
    f.close();
});

t.test("sync argument errors are still thrown at call time while connecting", async (a) => {
    const f = fakeImap({ caps: FULL, delay: 20 });
    const c = client(f);
    const cp = c.connect();
    a.throws(() => c.list("", "*", { status: ["bogus"] }), RangeError, "bad LIST status item");
    a.throws(() => c.list("", "*", { status: [] }), RangeError, "empty LIST status");
    a.throws(() => c.status("INBOX", Array(17).fill("size")), RangeError, "17 status items");
    a.throws(() => c.create("x", { specialUse: "\\Nope" }), RangeError, "bad specialUse");
    a.throws(() => c.search({ all: true }, { charset: "latin1" }), RangeError, "bad charset");
    a.throws(() => c.move("1:x", "T"), TypeError, "bad sequence set");
    a.throws(() => c.list(1), TypeError, "reference not a string");
    a.throws(() => c.list("", "a\0b"), TypeError, "NUL in pattern");
    await cp;
    await c.noop();
    a.ok(!cmdsOf(f).some((x) => /LIST|STATUS|CREATE|SEARCH|MOVE/.test(x)), "nothing queued by the throwing calls");
    await c.close();
    f.close();
});

t.test("STATUS and LIST-STATUS item gates: size, highestModseq; deleted is sent", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN SASL-IR LIST-EXTENDED LIST-STATUS", on: onDefault });
    const c = client(f);
    await c.connect();
    for (const [it, re] of [["size", /STATUS=SIZE/], ["highestModseq", /CONDSTORE/]]) {
        const e = await a.rejects(c.status("INBOX", ["messages", it]), { code: "IMAP_LOCAL" }, it);
        a.match(e && e.message, re);
        await a.rejects(c.list("", "*", { status: [it] }), { code: "IMAP_LOCAL" }, "LIST-STATUS " + it);
    }
    await c.status("INBOX", ["deleted"]);
    a.ok(cmdsOf(f).includes("STATUS INBOX (DELETED)"), "deleted is not gated (RFC 9051, RFC 9208 QUOTA on rev1)");
    await a.rejects(c.namespaces(), { code: "IMAP_LOCAL" }, "namespaces without NAMESPACE");
    const s = await c.status("INBOX", ["messages"]);
    a.eq(s.messages, 1);
    a.ok(!cmdsOf(f).some((x) => /SIZE|HIGHESTMODSEQ|NAMESPACE/.test(x)), "no gated item on the wire");
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev2 AUTH=PLAIN CONDSTORE", on: onDefault });
    const d = client(g);
    await d.connect();
    await d.status("INBOX", ["size", "deleted", "highestModseq"]);
    a.ok(cmdsOf(g).includes("STATUS INBOX (SIZE DELETED HIGHESTMODSEQ)"), "IMAP4rev2 implies SIZE and DELETED: " + JSON.stringify(cmdsOf(g)));
    await d.namespaces();
    a.ok(cmdsOf(g).includes("NAMESPACE"), "IMAP4rev2 implies NAMESPACE");
    await d.close();
    g.close();
});

t.test("a gated command behind a barrier is rejected when it reaches the head, later commands still run", async (a) => {
    const f = fakeImap({ caps: BARE, delay: 30, on: onDefault });
    const c = client(f);
    await c.connect();
    const p1 = c.select("INBOX");
    const p2 = settle(c.unselect());
    const p3 = c.noop();
    await p1;
    a.eq((await p2).code, "IMAP_LOCAL");
    await p3;
    a.deep(cmdsOf(f).slice(-2), ["SELECT INBOX", "NOOP"]);
    await sleep(1);
    await c.close();
    f.close();
});

for (const via of ["CAPABILITY after login", "CAPABILITY code in the login OK"]) {
    t.test("commands issued while AUTHENTICATE is in flight (greeting set live) use the post-login set: " + via, async (a) => {
        let c = null, ps = null, had = null;
        const f = fakeImap({
            caps: FULL, ...(via.startsWith("CAPABILITY after") ? { authCaps: BARE } : { okCaps: BARE }),
            on(cmd) { if (cmd.verb === "AUTHENTICATE" && !ps) { had = c.capabilities.has("MOVE") && c.capabilities.has("LITERAL+"); ps = issueAll(c); } return onDefault(cmd); },
        });
        c = client(f);
        await c.connect();
        a.eq(had, true, "the greeting set was live when the commands were issued");
        const r = await all(ps);
        const w = cmdsOf(f);
        a.ok(w.includes('LIST "" "*"') && w.includes('LSUB "" "%"') && !w.some((x) => /SELECT/.test(x)), "plain LIST/LSUB, no SELECT: " + JSON.stringify(w));
        a.ok(w.some((x) => /^SEARCH CHARSET UTF-8 SUBJECT \{\d+\}/.test(x)), "SEARCH without RETURN");
        a.ok(w.some((x) => /^APPEND Sent \{5\}\r\n/.test(x)), "synchronizing literal");
        for (const k of ["select", "save", "move", "create", "status", "ns", "fetch", "expunge", "unselect"]) a.eq(r[k].code, "IMAP_LOCAL", k + ": " + J(r[k]));
        a.ok(!w.some((x) => /MOVE|CREATE|STATUS|NAMESPACE|EXPUNGE|UNSELECT|CHANGEDSINCE|RETURN|\{\d+\+\}/.test(x)), "no extension form on the wire: " + JSON.stringify(w));
        await c.close();
        f.close();
    });
}

t.test("limit edges while deferred: 16 status items (max) and 17 (max+1) for status() and list status", async (a) => {
    const f = fakeImap({ caps: BARE, authCaps: FULL, on: onDefault });
    const c = client(f);
    const cp = c.connect();
    const k16 = ["messages", "unseen", "uidNext", "uidValidity", "deleted", "size", "messages", "unseen", "uidNext", "uidValidity", "deleted", "size", "messages", "unseen", "uidNext", "uidValidity"];
    a.throws(() => c.status("INBOX", [...k16, "size"]), RangeError, "17 items");
    a.throws(() => c.list("", "*", { status: [...k16, "size"] }), RangeError, "17 LIST status items");
    const p1 = c.status("INBOX", k16), p2 = c.list("", "*", { status: k16 });
    await cp;
    await p1;
    await p2;
    const w = cmdsOf(f);
    const items = "(MESSAGES UNSEEN UIDNEXT UIDVALIDITY DELETED SIZE MESSAGES UNSEEN UIDNEXT UIDVALIDITY DELETED SIZE MESSAGES UNSEEN UIDNEXT UIDVALIDITY)";
    a.ok(w.includes("STATUS INBOX " + items), "16 STATUS items in order");
    a.ok(w.includes('LIST "" "*" RETURN (SPECIAL-USE STATUS ' + items + ")"), "16 LIST-STATUS items in order");
    await c.close();
    f.close();
});

t.test("GC while commands wait for login: dropped handles still settle with the post-login shape", async (a) => {
    const f = fakeImap({ caps: BARE, authCaps: FULL, delay: 40, on: onDefault });
    const gcStorm = () => { gc(); for (const ms of [0, 5, 20, 60, 120]) setTimeout(() => gc(), ms); };
    const r = await (async () => {
        const c = new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil" });
        const cp = c.connect();
        const ps = [c.list("", "*", { status: ["messages"] }), c.search({ all: true }), c.move(1, "T", { uid: true })];
        gcStorm();
        await cp;
        const out = await Promise.all(ps.map(settle));
        await c.close();
        return out;
    })();
    gcStorm();
    a.ok(r.every((x) => "ok" in x), J(r));
    const w = cmdsOf(f);
    a.ok(w.includes('LIST "" "*" RETURN (SPECIAL-USE STATUS (MESSAGES))') && w.includes("SEARCH RETURN (MIN MAX COUNT ALL) ALL") && w.includes("UID MOVE 1 T"), JSON.stringify(w));
    f.close();
});

await t.run();
