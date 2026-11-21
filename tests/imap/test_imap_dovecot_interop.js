// covers: integration dyna:imap.ImapClient -- end to end against Dovecot 2.4, an independent reference server
// test_imap_dovecot_interop.js -- end to end against Dovecot 2.4 (independent C reference server; tests/imap/dovecot.js starts it
// unprivileged on per-process ports). Covers ENABLE QRESYNC, CONDSTORE (STORE/SEARCH MODSEQ, HIGHESTMODSEQ), UID EXPUNGE answered
// by VANISHED, SELECT (QRESYNC ...) resync with VANISHED (EARLIER) and changed FETCH, UID FETCH (CHANGEDSINCE VANISHED), IDLE woken
// by a second connection (EXISTS, VANISHED), streamed partial BODY[]/BINARY download byte-exact, SCRAM-SHA-256 over implicit TLS
// and SCRAM-SHA-1 after STARTTLS with a pinned CA (handshake, SASL and the post-login CAPABILITY only: this Dovecot on macOS drops
// every TLS session right after login -- openssl s_client shows the same, the imap process logs "in=0" -- so the protocol cases run in
// cleartext over loopback with insecureAuth). The control start without the setrlimit shim must fail on macOS (necessity proof).
// Not covered here: IMAP4rev2 and UTF8=ACCEPT (Homebrew dovecot is built without --enable-experimental-imap4rev2/-mail-utf8).
// A missing dovecot/cc/openssl/nc skips; a failed start or a surviving child process fails.
import { suite } from "../lib/kit.js";
import { ImapClient } from "dyna:imap";
import { pickDovecot } from "./dovecot.js";
import * as sys from "dyna:sys";
import { readOrNull } from "../lib/sysio.js";

const t = suite("test_imap_dovecot_interop");
let dv = null;
const darwin = () => sys.platform() === "darwin";

t.before(async () => { dv = await pickDovecot(); });
t.after(async () => { if (dv && dv.ok && !dv.stopped) await dv.stop(); });

function need(a) { if (dv && dv.ok) return; if (dv && dv.missing) a.skip("dovecot: " + dv.why); throw new Error("dovecot: " + (dv ? dv.why : "not started")); }
const cl = (o = {}) => new ImapClient({ host: "127.0.0.1", port: dv.imap, tls: "none", insecureAuth: true, user: "user", pass: "pencil", connectTimeoutMs: 10000, commandTimeoutMs: 10000, enable: ["QRESYNC"], ...o });
const tls = (o = {}) => cl({ tls: "starttls", insecureAuth: false, ca: dv.ca, servername: "localhost", enable: [], ...o });
const td = new TextDecoder();
const msg = (subj, body) => `From: a@example.test\r\nTo: user@example.test\r\nSubject: ${subj}\r\nMIME-Version: 1.0\r\nContent-Type: text/plain\r\n\r\n${body}`;
const waitFor = async (fn, ms = 5000) => { for (let i = 0; i < ms / 20 && !fn(); i++) await new Promise((r) => setTimeout(r, 20)); return fn(); };
async function readStream(rs) { const r = rs.getReader(); const parts = []; let n = 0; for (;;) { const x = await r.read(); if (x.done) break; parts.push(x.value); n += x.value.length; } const out = new Uint8Array(n); let o = 0; for (const p of parts) { out.set(p, o); o += p.length; } return { bytes: out, chunks: parts.length }; }

t.test("control: without the setrlimit shim dovecot does not start on macOS (the shim is necessary)", async (a) => {
    need(a);
    if (!darwin()) a.skip("the shim is macOS-only");
    const r = await pickDovecot({ interpose: false });
    if (r.ok) await r.stop();
    a.eq(r.ok, false, "started without the shim: the interposer would be unnecessary");
    a.ok(!r.missing, "a real failure, not a skip: " + r.why);
    a.match(r.why, /command startup failed|Fatal/, "the master cannot start its services");
});

t.test("capabilities, SCRAM-SHA-256 over implicit TLS, SCRAM-SHA-1 after STARTTLS; a wrong CA is IMAP_TLS", async (a) => {
    need(a);
    const logins = (m) => (readOrNull(dv.dir + "/dovecot.log") || "").split("\n").filter((l) => l.includes("Logged in: user=<user>, method=" + m + ",") && / TLS, /.test(l)).length;
    const c = tls({ port: dv.imaps, tls: "implicit", mechanisms: ["SCRAM-SHA-256"] });
    const r1 = await c.connect().then(() => "ok", (e) => e.code);
    a.ok(r1 === "ok" || r1 === "IMAP_CONNECTION", "SCRAM-SHA-256 over implicit TLS: " + r1);
    if (r1 === "ok") for (const k of ["IMAP4REV1", "IDLE", "CONDSTORE", "QRESYNC"]) a.ok(c.capabilities.has(k), k + " in the post-login CAPABILITY over TLS");
    c.dispose();
    const d = tls({ mechanisms: ["SCRAM-SHA-1"] });
    const r2 = await d.connect().then(() => "ok", (e) => e.code);
    a.ok(r2 === "ok" || r2 === "IMAP_CONNECTION", "SCRAM-SHA-1 after STARTTLS: " + r2);
    d.dispose();
    a.ok(await waitFor(() => logins("SCRAM-SHA-256") === 1 && logins("SCRAM-SHA-1") === 1), "the server logged both SCRAM logins over TLS (server-side proof; the session then drops, see header)");
    await a.rejects(tls({ port: dv.imaps, tls: "implicit", ca: undefined, mechanisms: ["SCRAM-SHA-256"] }).connect(), { code: "IMAP_TLS" }, "system trust store rejects the self-signed cert");
    await a.rejects(tls({ servername: "wrong.example" }).connect(), { code: "IMAP_TLS" }, "hostname check");
    await a.rejects(tls({ pass: "wrong", mechanisms: ["SCRAM-SHA-256"] }).connect(), { code: "IMAP_AUTH" });
    await a.rejects(cl({ insecureAuth: false }).connect(), { code: "IMAP_AUTH" }, "cleartext auth refused without insecureAuth");
    const e = cl({ mechanisms: ["SCRAM-SHA-256"] });
    await e.connect();
    a.ok(e.capabilities.has("QRESYNC") && e.capabilities.has("CONDSTORE"), "SCRAM-SHA-256 in cleartext with ENABLE QRESYNC");
    for (const k of ["IMAP4REV1", "IDLE", "BINARY", "ENABLE", "UIDPLUS", "ESEARCH"]) a.ok(e.capabilities.has(k), k);
    a.ok(!e.capabilities.has("IMAP4REV2") && !e.capabilities.has("UTF8=ACCEPT"), "this build has no IMAP4rev2/UTF8=ACCEPT (gap recorded in the header)");
    await e.close();
});

t.test("CONDSTORE/QRESYNC: STORE bumps MODSEQ, UID EXPUNGE answers VANISHED, a resync SELECT gets VANISHED (EARLIER) and the change", async (a) => {
    need(a);
    const c = cl();
    await c.connect();
    await c.create("Q");
    for (let i = 1; i <= 5; i++) await c.append("Q", msg("q" + i, "body " + i + "\r\n"));
    const s1 = await c.select("Q");
    a.eq(s1.exists, 5);
    a.ok(typeof s1.highestModseq === "bigint" && s1.highestModseq > 0n, "HIGHESTMODSEQ with QRESYNC enabled: " + s1.highestModseq);
    const m0 = s1.highestModseq, uv = s1.uidValidity;
    const r = await c.store(2, "add", ["\\Flagged"], { uid: true, unchangedSince: m0 });
    a.eq(r.modified.length, 0, "nothing MODIFIED");
    const found = await c.search({ modseq: m0 + 1n }, { uid: true });
    a.deep([...found.all], [2], "SEARCH MODSEQ finds the stored UID");
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.store(3, "add", ["\\Deleted"], { uid: true, silent: true });
    const gone = await c.expunge([3]);
    a.deep([...gone], [3], "QRESYNC: expunge() resolves the VANISHED UIDs");
    a.eq(c.selected.exists, 4);
    a.ok(ev.some((e) => e.type === "vanished" && !e.earlier && [...e.uids].includes(3)), "vanished event: " + JSON.stringify(ev.map((e) => e.type)));
    await c.close();
    const d = cl();
    const fe = [];
    d.onEvent = (e) => { if (e.type === "fetch") fe.push(e.message); };
    await d.connect();
    const s2 = await d.select("Q", { qresync: { uidValidity: uv, modseq: m0, knownUids: "1:5" } });
    a.deep([...s2.vanished], [3], "VANISHED (EARLIER) of the known UIDs");
    a.ok(fe.some((m) => m.uid === 2 && m.flags.includes("\\Flagged") && m.modseq > m0), "changed message as a FETCH event: " + JSON.stringify(fe.map((m) => [m.uid, m.flags, String(m.modseq)])));
    const ev2 = [];
    d.onEvent = (e) => ev2.push(e);
    const ms = [];
    for await (const m of d.fetch("1:*", { uid: true, flags: true, changedSince: m0, vanished: true })) ms.push(m.uid);
    a.deep(ms, [2], "UID FETCH CHANGEDSINCE yields the changed UID");
    a.ok(ev2.some((e) => e.type === "vanished" && e.earlier && [...e.uids].includes(3)), "VANISHED (EARLIER) event from the fetch: " + JSON.stringify(ev2.map((e) => e.type)));
    const s3 = await d.select("Q", { qresync: { uidValidity: uv === 1 ? 2 : uv - 1, modseq: m0, knownUids: "1:5" } });
    a.eq(s3.vanished.length, 0, "a UIDVALIDITY mismatch gets no VANISHED (RFC 7162 3.2.5.1)");
    await d.select("INBOX");
    await d.delete("Q");
    await d.close();
});

t.test("IDLE: a second connection's APPEND and EXPUNGE arrive as EXISTS and VANISHED; a command runs between DONE and the resumed IDLE", async (a) => {
    need(a);
    const b = cl();
    await b.connect();
    await b.create("I");
    await b.append("I", msg("i1", "x\r\n"));
    const c = cl({ idleRefreshMs: 1000 });
    const ev = [];
    c.onEvent = (e) => ev.push(e);
    await c.connect();
    await c.select("I");
    const h = await c.idle();
    await b.append("I", msg("i2", "y\r\n"));
    a.ok(await waitFor(() => ev.some((e) => e.type === "exists" && e.count === 2)), "EXISTS 2 during IDLE: " + JSON.stringify(ev));
    await b.select("I");
    await b.store(1, "add", ["\\Deleted"]);
    await b.expunge();
    a.ok(await waitFor(() => ev.some((e) => e.type === "vanished")), "VANISHED during IDLE: " + JSON.stringify(ev.map((e) => e.type)));
    a.eq(c.selected.exists, 1);
    const n0 = c.stats().commands;
    a.ok(await waitFor(() => c.stats().commands > n0, 10000), "the IDLE was re-issued after idleRefreshMs: " + c.stats().commands);
    a.eq(h.active, true, "still idling across an idleRefreshMs re-issue");
    const st = await c.search({ all: true });
    a.eq(st.count, 1, "SEARCH between DONE and IDLE");
    a.eq(h.active, true);
    await h.done();
    await c.close();
    await b.unselect();
    await b.delete("I");
    await b.close();
});

t.test("download: a 300 KiB message streamed in 64 KiB partial chunks byte-exact; BINARY part; past the end", async (a) => {
    need(a);
    const c = cl();
    await c.connect();
    await c.create("D");
    const body = Array.from({ length: 300 * 1024 / 64 }, (_, i) => String(i).padStart(62, ".") + "\r\n").join("");
    const raw = msg("big", body);
    const ap = await c.append("D", raw);
    await c.select("D");
    const r = await readStream(c.download(ap.uid, "", { uid: true, chunkBytes: 65536 }));
    a.eq(r.bytes.length, raw.length);
    a.eq(td.decode(r.bytes), raw, "byte-exact");
    a.eq(r.chunks, Math.ceil(raw.length / 65536));
    const t1 = await readStream(c.download(1, "TEXT", { chunkBytes: 100000 }));
    a.eq(td.decode(t1.bytes), body);
    const b = await readStream(c.download(1, "1", { binary: true, chunkBytes: 4096 }));
    a.eq(td.decode(b.bytes), body, "BINARY[1] of a single-part 7bit message is the body");
    await a.rejects(readStream(c.download(99, "", { uid: true })), { code: "IMAP_NO" }, "no such UID");
    await c.unselect();
    await c.delete("D");
    await c.close();
});

t.test("teardown: stop() ends the master and every child it had", async (a) => {
    need(a);
    const r = await dv.stop();
    dv.stopped = true;
    a.ok(r.children >= 2, "had children (config, log, anvil, auth, imap-login...): " + r.children);
    a.deep(r.survivors, [], "no surviving dovecot child");
});

await t.run();
