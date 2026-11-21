// flags: --test-hooks
// covers: dyna:imap.ImapClient
// test_imap_imap_client_fake.js -- dyna:imap against an in-process scripted IMAP server (imap_fake.js on dyna:net).
// Oracles: RFC 9051 section 8 sample (server lines replayed verbatim; the SCRAM step is computed because the client
// nonce is random), 5.5 pipelining rules, 7.1.5 BYE, 2.2.2 continuation before literal data, RFC 7888 LITERAL+.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { fakeImap, sleep, CAPS } from "./imap_fake.js";

const t = suite("test_imap_imap_client_fake");
const dec = new TextDecoder();
const client = (f, o = {}) => new ImapClient({ host: "127.0.0.1", port: f.port, tls: "none", insecureAuth: true, user: "user", pass: "pencil", commandTimeoutMs: 5000, connectTimeoutMs: 5000, ...o });
const collect = async (it) => { const out = []; for await (const m of it) out.push(m); return out; };

const HEADER = [
    "Date: Wed, 17 Jul 1996 02:23:25 -0700 (PDT)",
    "From: Terry Gray <gray@cac.washington.edu>",
    "Subject: IMAP4rev2 WG mtg summary and minutes",
    "To: imap@cac.washington.edu",
    "cc: minutes@CNRI.Reston.VA.US, John Klensin <KLENSIN@MIT.EDU>",
    "Message-Id: <B27397-0100000@cac.washington.edu>",
    "MIME-Version: 1.0",
    "Content-Type: TEXT/PLAIN; CHARSET=US-ASCII",
    "",
].map((l) => l + "\r\n").join("");

const S8_FETCH = '* 12 FETCH (FLAGS (\\Seen) INTERNALDATE "17-Jul-1996 02:44:25 -0700" RFC822.SIZE 4286 ENVELOPE ('
    + '"Wed, 17 Jul 1996 02:23:25 -0700 (PDT)" "IMAP4rev2 WG mtg summary and minutes" '
    + '(("Terry Gray" NIL "gray" "cac.washington.edu")) (("Terry Gray" NIL "gray" "cac.washington.edu")) '
    + '(("Terry Gray" NIL "gray" "cac.washington.edu")) ((NIL NIL "imap" "cac.washington.edu")) '
    + '((NIL NIL "minutes" "CNRI.Reston.VA.US")("John Klensin" NIL "KLENSIN" "MIT.EDU")) NIL NIL '
    + '"<B27397-0100000@cac.washington.ed>") BODY ("TEXT" "PLAIN" ("CHARSET" "US-ASCII") NIL NIL "7BIT" 3028 92))';

t.test("RFC 9051 section 8 sample: server lines verbatim, SCRAM-SHA-256 computed", async (a) => {
    a.eq(HEADER.length, 342, "the section 8 header literal is {342}");
    const f = fakeImap({
        greeting: "* OK [CAPABILITY STARTTLS AUTH=SCRAM-SHA-256 LOGINDISABLED IMAP4rev2] IMAP4rev2 Service Ready",
        caps: "IMAP4rev2 AUTH=SCRAM-SHA-256",
        on(cmd) {
            if (cmd.verb === "SELECT") return '* 18 EXISTS\r\n* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n* OK [UIDVALIDITY 3857529045] UIDs valid\r\n* LIST () "/" INBOX ("OLDNAME" ("inbox"))\r\n$T OK [READ-WRITE] SELECT completed';
            if (cmd.verb === "FETCH" && /BODY\.PEEK\[HEADER\]/.test(cmd.args)) return "* 12 FETCH (BODY[HEADER] {342}\r\n" + HEADER + ")\r\n$T OK FETCH completed";
            if (cmd.verb === "FETCH") return S8_FETCH + "\r\n$T OK FETCH completed";
            if (cmd.verb === "STORE") return "* 12 FETCH (FLAGS (\\Seen \\Deleted))\r\n$T OK +FLAGS completed";
            if (cmd.verb === "LOGOUT") { setTimeout(() => f.st.c.close(), 5); return "* BYE IMAP4rev2 server terminating connection\r\n$T OK LOGOUT completed"; }
        },
    });
    const c = client(f);
    await c.connect();
    a.eq(f.st.mech, "SCRAM-SHA-256", "SCRAM-SHA-256 chosen");
    a.ok(f.st.ir !== undefined, "IMAP4rev2 implies SASL-IR: the client-first rides on the command");
    a.ok(f.st.cmds.includes("SASL "), "empty line answers the server-final");
    a.ok(c.capabilities.has("IMAP4REV2"), "capabilities refreshed after auth");
    const sel = await c.select("inbox");
    a.eq(sel.exists, 18);
    a.eq(sel.uidValidity, 3857529045);
    a.deep(sel.flags, ["\\Answered", "\\Flagged", "\\Deleted", "\\Seen", "\\Draft"]);
    a.eq(sel.readOnly, false);
    a.eq(c.selected.name, "inbox");
    const [m] = await collect(c.fetch(12, { flags: true, internalDate: true, size: true, envelope: true, bodyStructure: true }));
    a.eq(m.seq, 12);
    a.deep(m.flags, ["\\Seen"]);
    a.eq(m.internalDate, Date.UTC(1996, 6, 17, 9, 44, 25));
    a.eq(m.size, 4286);
    a.eq(m.envelope.subject, "IMAP4rev2 WG mtg summary and minutes");
    a.eq(m.envelope.from[0].name, "Terry Gray");
    a.eq(m.envelope.from[0].address, "gray@cac.washington.edu");
    a.eq(m.envelope.cc.length, 2);
    a.eq(m.envelope.cc[1].address, "KLENSIN@MIT.EDU");
    a.eq(m.envelope.bcc.length, 0);
    a.eq(m.envelope.messageId, "<B27397-0100000@cac.washington.ed>", "message-id verbatim from the RFC text");
    a.eq(m.bodyStructure.type, "text");
    a.eq(m.bodyStructure.subtype, "plain");
    a.eq(m.bodyStructure.params.charset, "US-ASCII");
    a.eq(m.bodyStructure.size, 3028);
    a.eq(m.bodyStructure.lines, 92);
    const [h] = await collect(c.fetch(12, { sections: ["HEADER"] }));
    a.eq(h.sections.HEADER.length, 342);
    a.eq(dec.decode(h.sections.HEADER), HEADER);
    const r = await c.store(12, "add", ["\\Deleted"]);
    a.eq(r.modified.length, 0);
    await c.close();
    a.ok(f.st.cmds.some((x) => /^A\d+ LOGOUT$/.test(x)), "LOGOUT sent");
    a.eq(c.closed, true);
    f.close();
});

t.test("pipelining: independent commands go out before the first reply; FETCH by seq waits after STATUS", async (a) => {
    const f = fakeImap({ delay: 30 });
    const c = client(f);
    await c.connect();
    const n0 = f.st.log.length;
    const ps = [c.noop(), c.status("INBOX"), c.list("", "*")];
    await Promise.all(ps);
    const seg = f.st.log.slice(n0);
    const firstS = seg.findIndex((x) => x.startsWith("S:"));
    a.eq(seg.slice(0, firstS).filter((x) => x.startsWith("C:")).length, 3, "three commands before any reply: " + JSON.stringify(seg.slice(0, 4)));
    const n1 = f.st.log.length;
    const p1 = c.status("INBOX");
    const it = c.fetch(1, { flags: true });
    await p1;
    await collect(it);
    const seg2 = f.st.log.slice(n1);
    const iF = seg2.findIndex((x) => /^C:A\d+ FETCH/.test(x)), iS = seg2.findIndex((x) => /^S:.*OK done/.test(x));
    a.ok(iS >= 0 && iF > iS, "FETCH by sequence number goes out only after STATUS completed (RFC 9051 5.5)");
    await c.close();
    f.close();
});

t.test("split at every byte: three pipelined replies (untagged, literal, tagged) reassemble", async (a) => {
    const FR = "* 3 FETCH (UID 7 FLAGS (\\Seen) BODY[] {5}\r\nhello X-GM-LABELS (\\Inbox \"a b\"))\r\n$T OK done";
    const SR = "* STATUS INBOX (MESSAGES 4 UIDNEXT 9)\r\n$T OK done";
    const f = fakeImap({ on(cmd) { if (cmd.verb === "UID FETCH") return FR; if (cmd.verb === "STATUS") return SR; if (cmd.verb === "NOOP") return "* 4 EXISTS\r\n$T OK done"; } });
    const c = client(f);
    await c.connect();
    let bad = 0, n = 0;
    const R = FR.length + 5;
    for (let k = 1; k < R; k++) {
        f.st.split = k;
        const n0 = f.st.cmds.length;
        const [, st, ms] = await Promise.all([c.noop(), c.status("INBOX", ["messages", "uidNext"]), collect(c.fetch(7, { uid: true, flags: true, sections: [""] }))]);
        if (f.st.cmds.length - n0 === 3) n++;
        if (st.messages !== 4 || st.uidNext !== 9 || ms.length !== 1 || dec.decode(ms[0].sections[""]) !== "hello" || ms[0].uid !== 7 || !Array.isArray(ms[0].extra["X-GM-LABELS"]) || ms[0].extra["X-GM-LABELS"][1] !== "a b") bad++;
    }
    a.eq(bad, 0, "every split reassembles");
    a.eq(n, R - 1, "three commands per round");
    await c.close();
    f.close();
});

t.test("literals: LITERAL+ in one write; synchronizing literal waits for +; NO before + sends no literal", async (a) => {
    const msg = "From: a@b\r\nSubject: hi\r\n\r\nbody\r\n";
    const f = fakeImap({ on(cmd) { if (cmd.verb === "APPEND") return "$T OK [APPENDUID 38505 3955] APPEND completed"; } });
    const c = client(f);
    await c.connect();
    const r = await c.append("Sent", msg, { flags: ["\\Seen"], date: new Date(Date.UTC(2024, 0, 2, 3, 4, 5)) });
    a.deep(r, { uidValidity: 38505, uid: 3955 });
    const ap = f.st.cmds.find((x) => / APPEND /.test(x));
    a.match(ap, /^A\d+ APPEND Sent \(\\Seen\) "02-Jan-2024 03:04:05 \+0000" \{\d+\+\}\r\n/, "LITERAL+ form");
    a.ok(f.st.writes.some((w) => w.includes("APPEND") && w.includes("body\r\n")), "command and literal in one write");
    await c.close();
    f.close();
    let lit = 0;
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN", onLiteral(acc) { lit++; return /NOPE/.test(acc) ? "$T NO [TRYCREATE] no such mailbox" : "+ ready"; } });
    const d = client(g);
    await d.connect();
    await d.append("Sent", msg);
    a.ok(g.st.cmds.some((x) => /APPEND Sent \{\d+\}\r\n/.test(x)), "synchronizing literal without LITERAL+");
    const e = await a.rejects(d.append("NOPE", msg), { code: "IMAP_NO" });
    a.eq(e && e.responseCode, "TRYCREATE");
    await d.noop();
    a.eq(g.st.writes.filter((w) => w.includes("body\r\n")).length, 1, "the literal after NO is never written");
    await d.close();
    g.close();
});

t.test("CR/LF/8-bit in strings become literals: no command injection", async (a) => {
    const f = fakeImap();
    const c = client(f);
    await c.connect();
    await c.create("x\r\nA999 DELETE INBOX");
    a.ok(!f.st.cmds.some((x) => /^A999/.test(x)), "no injected command");
    a.ok(f.st.lits.includes("x\r\nA999 DELETE INBOX"), "sent as a literal");
    await c.search({ subject: "caf\u00e9" });
    a.ok(f.st.cmds.some((x) => /SEARCH (RETURN \(MIN MAX COUNT ALL\) )?(CHARSET UTF-8 )?SUBJECT/.test(x)), "8-bit search string");
    a.throws(() => c.create("a\0b"), TypeError, "NUL in a mailbox throws");
    a.throws(() => c.store(1, "add", ["a b"]), TypeError, "flag with SP throws");
    a.throws(() => c.store(1, "add", ["\\Seen)"]), TypeError, "flag with ) throws");
    a.throws(() => c.search({ header: "X:Y", value: "v" }), TypeError, "header name with colon throws");
    await c.close();
    f.close();
});

t.test("BYE mid-command rejects pending commands with the BYE text; later commands reject IMAP_CLOSED", async (a) => {
    const f = fakeImap({ on(cmd, x) { if (cmd.verb === "NOOP") { setTimeout(() => x.close(), 5); return "* BYE [UNAVAILABLE] shutting down\r\n"; } } });
    const c = client(f);
    let bye = null;
    c.onEvent = (e) => { if (e.type === "bye") bye = e.text; };
    await c.connect();
    const e = await a.rejects(c.noop(), { code: "IMAP_CONNECTION" });
    a.match(e && e.message, /shutting down/);
    a.eq(bye, "shutting down");
    await a.rejects(c.noop(), { code: "IMAP_CLOSED" });
    f.close();
});

t.test("timeouts: silent greeting, silent command", async (a) => {
    const f = fakeImap({ greeting: null });
    const c = client(f, { connectTimeoutMs: 150 });
    await a.rejects(c.connect(), { code: "IMAP_TIMEOUT" });
    f.close();
    const g = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return null; } });
    const d = client(g, { commandTimeoutMs: 150 });
    await d.connect();
    await a.rejects(d.noop(), { code: "IMAP_TIMEOUT" });
    await a.rejects(d.noop(), { code: "IMAP_CLOSED" });
    g.close();
});

t.test("close() with pending: unsent commands reject IMAP_CLOSED, LOGOUT goes out", async (a) => {
    const f = fakeImap({ delay: 40 });
    const c = client(f);
    await c.connect();
    const ps = [c.select("INBOX"), c.noop(), c.noop(), c.status("INBOX")].map((p) => p.then(() => "ok", (e) => e.code));
    const cp = c.close();
    await cp;
    const rs = await Promise.all(ps);
    a.ok(rs.every((r) => r === "ok" || r === "IMAP_CLOSED"), "each settles: " + rs);
    a.ok(rs.slice(1).includes("IMAP_CLOSED"), "commands behind the SELECT barrier were unsent");
    a.ok(f.st.cmds.some((x) => / LOGOUT$/.test(x)), "LOGOUT sent");
    await a.rejects(c.noop(), { code: "IMAP_CLOSED" });
    await c.close();
    f.close();
});

t.test("commands before connect() reject IMAP_CLOSED; connect is idempotent", async (a) => {
    const f = fakeImap();
    const c = client(f);
    await a.rejects(c.noop(), { code: "IMAP_CLOSED" });
    const p1 = c.connect(), p2 = c.connect();
    a.ok(p1 === p2, "same promise while connecting");
    await p1;
    await c.connect();
    a.eq(f.st.conns, 1);
    await c.close();
    f.close();
});

t.test("mailbox commands: list (extended, status, special-use), status, namespaces, create/rename/delete/subscribe", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "LIST") return '* LIST (\\HasNoChildren \\Sent) "/" "Sent Items"\r\n* STATUS "Sent Items" (MESSAGES 4 UIDNEXT 10 UNSEEN 1)\r\n* LIST (\\Noselect) "/" "&ZeVnLIqe-" ("CHILDINFO" ("SUBSCRIBED"))\r\n* LIST () "/" inbox\r\n$T OK list';
            if (cmd.verb === "STATUS") return '* STATUS INBOX (MESSAGES 231 UIDNEXT 44292 UIDVALIDITY 1 UNSEEN 3 SIZE 99999999999 HIGHESTMODSEQ 9223372036854775807)\r\n$T OK status';
        },
    });
    const c = client(f, { enable: ["CONDSTORE"] });
    await c.connect();
    const l = await c.list("", "*", { status: ["messages", "uidNext", "unseen"] });
    a.match(f.st.cmds.find((x) => / LIST /.test(x)), /LIST "" "\*" RETURN \(SPECIAL-USE STATUS \(MESSAGES UIDNEXT UNSEEN\)\)$/);
    a.eq(l.length, 3);
    a.eq(l[0].name, "Sent Items");
    a.eq(l[0].specialUse, "\\Sent");
    a.eq(l[0].delimiter, "/");
    a.eq(l[0].status.messages, 4);
    a.eq(l[1].name, "\u65e5\u672c\u8a9e", "mUTF-7 decoded");
    a.deep(l[1].childInfo, ["SUBSCRIBED"]);
    a.eq(l[2].name, "INBOX", "INBOX case-normalised");
    await c.list("", "%", { subscribed: true });
    a.match(f.st.cmds.filter((x) => / LIST /.test(x))[1], /LIST \(SUBSCRIBED\) "" "%" RETURN \(SPECIAL-USE\)$/);
    const s = await c.status("INBOX", ["messages", "uidNext", "uidValidity", "unseen", "size", "highestModseq"]);
    a.eq(s.messages, 231);
    a.eq(s.size, 99999999999n);
    a.eq(s.highestModseq, 9223372036854775807n);
    const ns = await c.namespaces();
    a.deep(ns.personal, [["", "/"], ["~", "/"]]);
    a.deep(ns.other, [["#users/", "/"]]);
    a.deep(ns.shared, []);
    await c.create("\u65e5\u672c\u8a9e", { specialUse: "\\Archive" });
    a.ok(f.st.cmds.some((x) => /CREATE &ZeVnLIqe- \(USE \(\\Archive\)\)$/.test(x)), "CREATE mUTF-7 + USE");
    await c.rename("a", "b");
    await c.delete("b");
    await c.subscribe("x");
    await c.unsubscribe("x");
    a.ok(["RENAME a b", "DELETE b", "SUBSCRIBE x", "UNSUBSCRIBE x"].every((k) => f.st.cmds.some((x) => x.endsWith(k))));
    await c.close();
    f.close();
});

t.test("select/examine with CONDSTORE, unselect, onEvent exists/expunge/alert, selected tracking", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "NOOP") return "* 19 EXISTS\r\n* 3 EXPUNGE\r\n* OK [ALERT] disk full\r\n$T OK done"; } });
    const c = client(f, { enable: [] });
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    const s = await c.select("INBOX", { condstore: true, readOnly: true });
    a.match(f.st.cmds.find((x) => /EXAMINE/.test(x)), /EXAMINE INBOX \(CONDSTORE\)$/);
    a.eq(s.readOnly, true);
    a.eq(s.uidNext, 4392);
    a.eq(s.highestModseq, 715194045007n);
    a.deep(s.permanentFlags, ["\\Deleted", "\\Seen", "\\*"]);
    await c.noop();
    a.deep(ev.map((e) => e.type), ["exists", "expunge", "alert"]);
    a.eq(ev[0].count, 19);
    a.eq(ev[1].seq, 3);
    a.eq(ev[2].text, "disk full");
    a.eq(c.selected.exists, 18, "19 EXISTS then one EXPUNGE");
    await c.unselect();
    a.eq(c.selected, null);
    await c.close();
    f.close();
});

t.test("fetch: multipart bodystructure, partial, binary, modseq, extra; return() drops later results", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "FETCH" && /BODYSTRUCTURE/.test(cmd.args)) return '* 1 FETCH (UID 5 MODSEQ (624140003) BODYSTRUCTURE (("TEXT" "PLAIN" ("CHARSET" "utf-8") NIL NIL "QUOTED-PRINTABLE" 20 2 NIL NIL NIL NIL)("APPLICATION" "PDF" ("NAME" "a.pdf") "<id1>" "desc" "BASE64" 400 NIL ("ATTACHMENT" ("FILENAME" "a.pdf")) NIL NIL) "MIXED" ("BOUNDARY" "xx") NIL NIL NIL))\r\n$T OK done';
            if (cmd.verb === "FETCH" && /BINARY/.test(cmd.args)) return "* 1 FETCH (BINARY[1] ~{3}\r\n\x00\x01\x02 BINARY.SIZE[1] 3 BODY[2]<0> {2}\r\nab)\r\n$T OK done";
            if (cmd.verb === "FETCH") return [1, 2, 3, 4].map((i) => `* ${i} FETCH (FLAGS ())`).join("\r\n") + "\r\n$T OK done";
        },
    });
    const c = client(f, { meta: { nulInLiterals: true } });
    await c.connect();
    const [m] = await collect(c.fetch("1", { uid: false, bodyStructure: true, changedSince: 5n }));
    a.match(f.st.cmds.at(-1), /FETCH 1 \(BODYSTRUCTURE MODSEQ\) \(CHANGEDSINCE 5\)$/);
    a.eq(m.uid, 5);
    a.eq(m.modseq, 624140003n);
    const b = m.bodyStructure;
    a.eq(b.type, "multipart");
    a.eq(b.subtype, "mixed");
    a.eq(b.params.boundary, "xx");
    a.eq(b.childNodes.length, 2);
    a.eq(b.childNodes[0].part, "1");
    a.eq(b.childNodes[1].part, "2");
    a.eq(b.childNodes[1].disposition.type, "attachment");
    a.eq(b.childNodes[1].disposition.params.filename, "a.pdf");
    a.eq(b.childNodes[1].id, "<id1>");
    const [n] = await collect(c.fetch(1, { sections: [{ section: "1", binary: true }, { section: "2", partial: [0, 2], peek: false }] }));
    a.match(f.st.cmds.at(-1), /FETCH 1 \(BINARY\.PEEK\[1\] BODY\[2\]<0\.2>\)$/);
    a.deep([...n.sections["1"]], [0, 1, 2]);
    a.eq(n.binarySize["1"], 3);
    a.eq(dec.decode(n.sections["2<0>"]), "ab", "a partial is keyed section<origin>");
    a.eq(n.sections["2"], undefined);
    const it = c.fetch("1:4", { flags: true });
    const first = await it.next();
    a.eq(first.value.seq, 1);
    const r = await it.return();
    a.eq(r.done, true);
    a.eq((await it.next()).done, true, "dropped after return()");
    await c.noop();
    a.throws(() => c.fetch(1, {}), TypeError, "empty query throws");
    await c.close();
    f.close();
});

t.test("search: ESEARCH, SEARCH fallback, CHARSET, tree building", async (a) => {
    const f = fakeImap({ on(cmd) { if (/SEARCH/.test(cmd.verb)) return '* ESEARCH (TAG "' + cmd.tag + '") UID MIN 4 MAX 9 COUNT 4 ALL 4:6,9\r\n$T OK done'; } });
    const c = client(f, { enable: ["CONDSTORE"] });
    await c.connect();
    const r = await c.search({ and: [{ flag: "\\Seen", not: true }, { or: [{ from: "a" }, { to: "b" }] }, { since: new Date(Date.UTC(2024, 1, 3)) }, { larger: 100 }, { uid: [9, 4, 5, 6] }, { header: "X-A", value: "v" }, { flag: "$Junk" }] }, { uid: true });
    a.match(f.st.cmds.at(-1), /^A\d+ UID SEARCH RETURN \(MIN MAX COUNT ALL\) \(UNSEEN OR FROM "a" TO "b" SINCE 3-Feb-2024 LARGER 100 UID 4:6,9 HEADER X-A "v" KEYWORD \$Junk\)$/);
    a.deep([...r.all], [4, 5, 6, 9]);
    a.eq(r.min, 4);
    a.eq(r.max, 9);
    a.eq(r.count, 4);
    a.throws(() => c.search({ from: "a", to: "b" }), TypeError, "two criteria in one key");
    let deep = { all: true };
    for (let i = 0; i < 40; i++) deep = { not: deep };
    a.throws(() => c.search(deep), RangeError, "nesting cap 32");
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN", on(cmd) { if (cmd.verb === "SEARCH") return "* SEARCH 2 84 882\r\n$T OK done"; } });
    const d = client(g);
    await d.connect();
    const s = await d.search({ text: "\u00fcber" });
    a.match(g.st.cmds.at(-1), /^A\d+ SEARCH CHARSET UTF-8 TEXT \{\d+\}/);
    a.deep([...s.all], [2, 84, 882]);
    a.eq(s.count, 3);
    await d.close();
    g.close();
});

t.test("store, copy, move (MOVE and the UIDPLUS fallback), expunge", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "STORE") return "* 1 FETCH (FLAGS (\\Seen) MODSEQ (3))\r\n$T OK [MODIFIED 7,9] conditional store";
            if (cmd.verb === "COPY" || cmd.verb === "UID COPY") return "$T OK [COPYUID 38505 304,319:320 3956:3958] done";
            if (cmd.verb === "MOVE") return "* OK [COPYUID 432432 42:43 11:12] moved\r\n* 2 EXPUNGE\r\n* 1 EXPUNGE\r\n$T OK done";
            if (cmd.verb === "EXPUNGE" || cmd.verb === "UID EXPUNGE") return "* 3 EXPUNGE\r\n* 3 EXPUNGE\r\n* 5 EXPUNGE\r\n$T OK done";
        },
    });
    const c = client(f);
    await c.connect();
    await c.select("INBOX");
    const st = await c.store([1, 2, 3, 7, 9], "set", ["\\Seen"], { unchangedSince: 12n });
    a.match(f.st.cmds.at(-1), /STORE 1:3,7,9 \(UNCHANGEDSINCE 12\) FLAGS \(\\Seen\)$/);
    a.deep([...st.modified], [7, 9]);
    await c.store("1:*", "remove", ["\\Flagged"], { silent: true, uid: true });
    a.match(f.st.cmds.at(-1), /UID STORE 1:\* -FLAGS\.SILENT \(\\Flagged\)$/);
    const cp = await c.copy([304, 319, 320], "Archive", { uid: true });
    a.eq(cp.uidValidity, 38505);
    a.deep([...cp.source], [304, 319, 320]);
    a.deep([...cp.dest], [3956, 3957, 3958]);
    const mv = await c.move("1:2", "Trash");
    a.deep([...mv.dest], [11, 12]);
    const ex = await c.expunge();
    a.deep([...ex], [3, 3, 5]);
    await c.expunge([7, 8]);
    a.match(f.st.cmds.at(-1), /UID EXPUNGE 7:8$/);
    await c.close();
    f.close();
    const g = fakeImap({
        caps: "IMAP4rev1 AUTH=PLAIN UIDPLUS ESEARCH",
        on(cmd) {
            if (cmd.verb === "UID COPY") return "$T OK [COPYUID 9 7:8 100:101] done";
            if (cmd.verb === "UID STORE") return "$T OK stored";
            if (cmd.verb === "UID EXPUNGE") return "* 1 EXPUNGE\r\n* 1 EXPUNGE\r\n$T OK done";
        },
    });
    const d = client(g);
    await d.connect();
    await d.select("INBOX");
    const fb = await d.move([7, 8], "Trash", { uid: true });
    const tail = g.st.cmds.slice(-3).map((x) => x.replace(/^A\d+ /, ""));
    a.deep(tail, ["UID COPY 7:8 Trash", "UID STORE 7:8 +FLAGS.SILENT (\\Deleted)", "UID EXPUNGE 7:8"], "MOVE fallback (RFC 6851 3.3)");
    a.deep([...fb.dest], [100, 101]);
    await d.close();
    g.close();
});

t.test("stats and ID/ENABLE negotiation", async (a) => {
    const f = fakeImap();
    const c = client(f, { clientId: { name: "dynajs", version: "1" } });
    await c.connect();
    a.match(f.st.id, /^\("name" "dynajs" "version" "1"\)$/);
    a.ok(f.st.cmds.some((x) => /ENABLE IMAP4rev2 CONDSTORE UTF8=ACCEPT$/.test(x)), "ENABLE IMAP4rev2 + wanted extensions: " + JSON.stringify(f.st.cmds));
    await c.noop();
    const s = c.stats();
    a.ok(s.commands >= 3 && s.bytesIn > 0 && s.bytesOut > 0 && s.rttP50Us >= 0 && s.rttP99Us >= s.rttP50Us, JSON.stringify(s));
    await c.close();
    f.close();
});

t.test("LITERAL- edge 4096/4097, BINARY literal8, {seq} search key", async (a) => {
    const f = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN LITERAL- BINARY ESEARCH", on(cmd) { if (/SEARCH/.test(cmd.verb)) return "$T OK done"; } });
    const c = client(f);
    await c.connect();
    await c.append("A", "x".repeat(4096));
    a.ok(f.st.cmds.some((x) => /APPEND A \{4096\+\}\r\n/.test(x)), "4096 octets: non-synchronizing under LITERAL-");
    await c.append("A", "x".repeat(4097));
    a.ok(f.st.cmds.some((x) => /APPEND A \{4097\}\r\n/.test(x)), "4097 octets: synchronizing under LITERAL-");
    await c.append("A", new Uint8Array([0, 1, 2]), { binary: true });
    a.ok(f.st.cmds.some((x) => /APPEND A ~\{3\+?\}\r\n/.test(x)), "binary: literal8: " + JSON.stringify(f.st.cmds.slice(-1)));
    await c.search({ seq: "1:3,5" });
    a.match(f.st.cmds.at(-1), /SEARCH RETURN \(MIN MAX COUNT ALL\) 1:3,5$/);
    await c.search({ seq: [9, 8, 7] });
    a.match(f.st.cmds.at(-1), /SEARCH RETURN \(MIN MAX COUNT ALL\) 7:9$/);
    await c.close();
    f.close();
    const g = fakeImap({ caps: "IMAP4rev1 AUTH=PLAIN" });
    const d = client(g);
    await d.connect();
    const e = await a.rejects(d.append("A", new Uint8Array([0, 1]), { binary: true }), Error, "binary without BINARY");
    a.ok(e && e.code === "IMAP_LOCAL", "IMAP_LOCAL: " + (e && e.code + " " + e.message));
    await a.rejects(d.create("x", { specialUse: "\\Archive" }), { code: "IMAP_LOCAL" }, "specialUse needs CREATE-SPECIAL-USE");
    await d.noop();
    await d.close();
    g.close();
});

t.test("foreign this and disposed clients", async (a) => {
    const P = ImapClient.prototype;
    const f = fakeImap();
    const c = client(f);
    await c.connect();
    c.dispose();
    for (const k of Object.getOwnPropertyNames(P)) {
        if (k === "constructor") continue;
        const d = Object.getOwnPropertyDescriptor(P, k);
        const fn = d.value || d.get;
        a.throws(() => fn.call({}), TypeError, k + " on a foreign this");
        if (["close", "dispose", "closed"].includes(k)) continue;
        a.throws(() => fn.call(c, "INBOX", { flags: true }), TypeError, k + " on a disposed client");
    }
    a.eq(c.closed, true);
    await c.close();
    c.dispose();
    f.close();
});

t.test("FETCH completed by a tagged NO ends the iterator with IMAP_NO", async (a) => {
    const f = fakeImap({ on(cmd) { if (cmd.verb === "FETCH") return "* 1 FETCH (FLAGS ())\r\n$T NO [EXPUNGEISSUED] some messages were expunged"; } });
    const c = client(f);
    await c.connect();
    const got = [];
    const e = await a.rejects(async () => { for await (const m of c.fetch("1:2", { flags: true })) got.push(m.seq); }, { code: "IMAP_NO" });
    a.deep(got, [1], "messages before the NO are yielded");
    a.eq(e && e.responseCode, "EXPUNGEISSUED");
    await c.noop();
    await c.close();
    f.close();
});

t.test("partials of one section in one FETCH key as section<origin> and do not collide", async (a) => {
    const f = fakeImap({
        on(cmd) {
            if (cmd.verb === "FETCH") return "* 1 FETCH (BODY[1]<0> {4}\r\nabcd BODY[1]<4> {4}\r\nefgh BODY[1] {8}\r\nabcdefgh BODY[HEADER]<4294967295> {1}\r\nz BINARY[2]<3> {1}\r\nq)\r\n$T OK done";
        },
    });
    const c = client(f);
    await c.connect();
    const [m] = await collect(c.fetch(1, { sections: [{ section: "1", partial: [0, 4] }, { section: "1", partial: [4, 4] }, "1", { section: "HEADER", partial: [4294967295, 1] }, { section: "2", partial: [3, 1], binary: true }] }));
    a.match(f.st.cmds.at(-1), /FETCH 1 \(BODY\.PEEK\[1\]<0\.4> BODY\.PEEK\[1\]<4\.4> BODY\.PEEK\[1\] BODY\.PEEK\[HEADER\]<4294967295\.1> BINARY\.PEEK\[2\]<3\.1>\)$/);
    a.deep(Object.keys(m.sections).sort(), ["1", "1<0>", "1<4>", "2<3>", "HEADER<4294967295>"]);
    a.eq(dec.decode(m.sections["1<0>"]), "abcd");
    a.eq(dec.decode(m.sections["1<4>"]), "efgh");
    a.eq(dec.decode(m.sections["1"]), "abcdefgh");
    a.eq(dec.decode(m.sections["HEADER<4294967295>"]), "z");
    a.eq(dec.decode(m.sections["2<3>"]), "q");
    await c.close();
    f.close();
});

t.test("a second close() while LOGOUT is in flight settles with the first", async (a) => {
    let x0 = null, tag = null;
    const f = fakeImap({ on(cmd, x) { if (cmd.verb === "LOGOUT") { x0 = x; tag = cmd.tag; return null; } } });
    const c = client(f);
    await c.connect();
    const p1 = c.close();
    const p2 = c.close();
    a.ok(p1 === p2, "the same promise");
    let done = 0;
    p2.then(() => done++);
    p1.then(() => done++);
    await sleep(60);
    a.eq(done, 0, "neither settles before the LOGOUT reply");
    a.eq(c.closed, false);
    x0.send("* BYE bye\r\n" + tag + " OK done\r\n");
    await p2;
    await sleep(0);
    a.eq(done, 2);
    a.eq(c.closed, true);
    const p3 = c.close();
    a.ok(p3 !== p1, "after close a new settled promise");
    await p3;
    f.close();
});

t.test("a second close() before LOGOUT goes out, and dispose() during LOGOUT, both settle the first close()", async (a) => {
    const f = fakeImap({ delay: 40 });
    const c = client(f);
    await c.connect();
    const n = c.noop();
    const p1 = c.close();
    const p2 = c.close();
    a.ok(p1 === p2);
    await n;
    await p2;
    a.eq(f.st.cmds.filter((x) => / LOGOUT$/.test(x)).length, 1, "one LOGOUT");
    f.close();
    let tag = null;
    const g = fakeImap({ on(cmd) { if (cmd.verb === "LOGOUT") { tag = cmd.tag; return null; } } });
    const d = client(g);
    await d.connect();
    const q1 = d.close();
    await sleep(20);
    a.ok(tag !== null, "LOGOUT sent");
    d.dispose();
    await q1;
    await d.close();
    a.eq(d.closed, true);
    g.close();
});

t.test("the close() promise is not retained by a closed client", async (a) => {
    const f = fakeImap();
    const c = client(f);
    await c.connect();
    let fin = 0;
    const reg = new FinalizationRegistry(() => fin++);
    await (async () => { const p = c.close(); reg.register(p, 1); await p; })();
    for (let i = 0; i < 8 && !fin; i++) { gc(); await sleep(5); }
    a.eq(fin, 1, "collected while the client object is alive");
    a.eq(c.closed, true);
    f.close();
});

await t.run();
