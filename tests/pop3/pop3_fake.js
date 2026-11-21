// pop3_fake.js -- scripted in-process POP3 server for the dyna:pop3 suites: RFC 1939 maildrop (STAT/LIST/UIDL/RETR/TOP/DELE/RSET/QUIT
// with byte-stuffing), RFC 2449 CAPA, USER/PASS, APOP, RFC 5034 AUTH (PLAIN, LOGIN, XOAUTH2/OAUTHBEARER, SCRAM-SHA-* computed here).
// o.on(cmd, x) overrides a reply: a string (CRLF added), null for no reply, undefined for the default.
import { TCPServer } from "dyna:net";
import { PBKDF2, HMAC, SHA1, SHA256, SHA512, MD5Hex } from "dyna:crypto";

export const enc = new TextEncoder(), dec = new TextDecoder();
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const latin1 = (b) => { let s = ""; for (let i = 0; i < b.length; i += 8192) s += String.fromCharCode.apply(null, b.subarray(i, i + 8192)); return s; };
export const bytes = (s) => Uint8Array.from(s, (ch) => ch.charCodeAt(0) & 255);
export const STAMP = "<1896.697170952@dbc.mtview.ca.us>";
export const CAPS = ["TOP", "UIDL", "USER", "SASL PLAIN SCRAM-SHA-256", "RESP-CODES", "AUTH-RESP-CODE", "PIPELINING"];
export const stuff = (m) => m.split("\r\n").map((l, i, a) => (i === a.length - 1 ? l : l.startsWith(".") ? "." + l : l)).join("\r\n");

export function scramServer(mech, user, pass, salt, iterations, o = {}) {
    const h = { "SCRAM-SHA-1": "sha1", "SCRAM-SHA-256": "sha256", "SCRAM-SHA-512": "sha512" }[mech];
    const H = { sha1: SHA1, sha256: SHA256, sha512: SHA512 }[h];
    const len = { sha1: 20, sha256: 32, sha512: 64 }[h];
    let first, sfirst, keys;
    return async (line) => {
        if (first === undefined) {
            first = atob(line);
            const m = /^n,[^,]*,n=([^,]*),r=([^,]*)$/.exec(first);
            if (!m) return { reply: "-ERR bad client-first", done: true };
            if (m[1] !== user) return { reply: "-ERR [AUTH] unknown user", done: true };
            sfirst = `r=${m[2]}srvNonce3rfcXYZ,s=${salt},i=${iterations}`;
            const sp = await PBKDF2({ hash: h, password: pass, salt: bytes(atob(salt)), iterations, length: len });
            keys = { ck: HMAC(h, sp, "Client Key"), sk: HMAC(h, sp, "Server Key") };
            keys.stored = H(keys.ck);
            return { reply: "+ " + btoa(sfirst) };
        }
        if (!keys.final) {
            if (line === "*") return { reply: "-ERR aborted", done: true };
            const fin = atob(line);
            const m = /^(c=[^,]*,r=[^,]*),p=(.*)$/.exec(fin);
            const am = first.replace(/^n,[^,]*,/, "") + "," + sfirst + "," + (m ? m[1] : "");
            const sig = HMAC(h, keys.stored, am);
            const proof = m ? bytes(atob(m[2])) : new Uint8Array(0);
            const ck = proof.map((b, i) => b ^ sig[i]);
            if (!m || latin1(H(ck)) !== latin1(keys.stored)) return { reply: "-ERR [AUTH] bad proof", done: true };
            keys.final = true;
            if (o.skipFinal) return { reply: "+OK done", done: true };
            const ss = HMAC(h, keys.sk, am);
            return { reply: "+ " + btoa("v=" + btoa(latin1(o.badsig ? ss.map((b) => b ^ 1) : ss))) };
        }
        return { reply: line === "" ? "+OK maildrop locked and ready" : line === "*" ? "-ERR aborted" : "-ERR expected empty", done: true };
    };
}

export function message(n, size) {
    let s = `Subject: message ${n}\r\n\r\n`;
    while (s.length < size - 2) s += ((s.length % 60) === 0 ? "\r\n" : "x");
    s = s.slice(0, size - 2) + "\r\n";
    return s;
}

export function fakePop3(o = {}) {
    const caps = o.caps === undefined ? CAPS : o.caps;
    const user = o.user || "user", pass = o.pass || "pencil";
    const msgs = o.msgs || [message(1, 120), message(2, 200)];
    const st = { log: [], cmds: [], writes: [], conns: 0, closed: 0, authed: false, dele: new Set(), committed: null, x: null };
    const srv = new TCPServer({ port: 0, ...(o.tls ? { tls: o.tls } : {}) });
    const w = (c, b) => { if (c.dead) return; try { c.write(b); } catch (e) { c.dead = true; } };
    const send = (c, s) => {
        if (s === null || s === undefined || c.dead) return;
        const b = typeof s === "string" ? bytes(s) : s;
        st.log.push("S:" + latin1(b));
        const sa = o.splitAt;
        if (sa !== undefined && b.length > 1) {
            const k = Math.min(sa, b.length);
            c.wq = (c.wq || Promise.resolve()).then(async () => { w(c, b.subarray(0, k)); await sleep(3); w(c, b.subarray(k)); });
        } else if (c.wq) c.wq = c.wq.then(() => w(c, b));
        else w(c, b);
    };
    const reply = (c, r) => {
        if (r === null || r === undefined) return;
        const out = r.endsWith("\r\n") ? r : r + "\r\n";
        if (o.delay) setTimeout(() => send(c, out), o.delay); else send(c, out);
    };
    const live = () => msgs.map((m, i) => [i + 1, m]).filter(([i]) => !st.dele.has(i));
    const uid = (i) => (o.uids && o.uids[i - 1]) || "uid-" + i;
    const pick = (a) => { const n = +a; return Number.isInteger(n) && n >= 1 && n <= msgs.length && !st.dele.has(n) ? n : 0; };
    function multi(head, body) { return "+OK " + head + "\r\n" + stuff(body) + ".\r\n"; }
    async function dflt(cmd, x) {
        const { verb, args } = cmd;
        const a = args.split(" ");
        if (verb === "CAPA") {
            const list = st.authed && o.authCaps ? o.authCaps : caps;
            if (list === null) return "-ERR unknown command";
            return "+OK Capability list follows\r\n" + list.map((l) => l + "\r\n").join("") + ".";
        }
        if (verb === "STLS") return "-ERR not here";
        if (verb === "UTF8") { st.utf8 = true; return "+OK UTF8 enabled"; }
        if (verb === "USER") { st.user = args; return args === user || o.anyUser ? "+OK send PASS" : "-ERR [AUTH] no such user"; }
        if (verb === "PASS") { if (st.user === user && args === pass) { st.authed = true; return "+OK maildrop locked and ready"; } return "-ERR [AUTH] invalid password"; }
        if (verb === "APOP") { if (a[0] === user && a[1] === MD5Hex(STAMP + pass)) { st.authed = true; return "+OK maildrop locked and ready"; } return "-ERR [AUTH] permission denied"; }
        if (verb === "AUTH") {
            const mech = a[0].toUpperCase(), ir = a[1];
            st.mech = mech;
            st.ir = ir;
            if (mech.startsWith("SCRAM-")) {
                const fn = scramServer(mech, user, pass, o.salt || "W22ZaJ0SNY7soEsUEjb6gQ==", o.iterations || 4096, o);
                x.sasl = async (line) => { const r = await fn(line); if (r.done) { x.sasl = null; if (r.reply.startsWith("+OK")) st.authed = true; } return r.reply; };
                if (ir !== undefined) return x.sasl(ir === "=" ? "" : ir);
                return "+ ";
            }
            const fin = (resp) => {
                st.saslResp = resp;
                if (mech === "PLAIN") { const p = atob(resp).split("\0"); st.plain = p; if (p[1] === user && p[2] === pass) { st.authed = true; return "+OK maildrop locked and ready"; } return "-ERR [AUTH] bad"; }
                st.authed = true;
                return "+OK maildrop locked and ready";
            };
            if (mech === "LOGIN") {
                const got = [];
                x.sasl = async (line) => { got.push(atob(line)); if (got.length === 1) return "+ " + btoa("Password:"); x.sasl = null; st.login = got; if (got[0] === user && got[1] === pass) { st.authed = true; return "+OK ok"; } return "-ERR [AUTH] bad"; };
                return "+ " + btoa("Username:");
            }
            if (ir !== undefined) return fin(ir === "=" ? "" : ir);
            x.sasl = async (line) => { x.sasl = null; return fin(line); };
            return "+ ";
        }
        if (!st.authed && verb !== "QUIT" && verb !== "NOOP") return "-ERR not authenticated";
        if (verb === "STAT") { const l = live(); return `+OK ${l.length} ${l.reduce((n, [, m]) => n + m.length, 0)}`; }
        if (verb === "LIST" || verb === "UIDL") {
            const f = verb === "LIST" ? ([i, m]) => `${i} ${m.length}` : ([i]) => `${i} ${uid(i)}`;
            if (args) { const n = pick(args); return n ? "+OK " + f([n, msgs[n - 1]]) : `-ERR no such message, only ${live().length} messages in maildrop`; }
            return multi(verb === "LIST" ? `${live().length} messages` : "", live().map((e) => f(e) + "\r\n").join(""));
        }
        if (verb === "RETR") { const n = pick(args); return n ? multi(`${msgs[n - 1].length} octets`, msgs[n - 1]) : "-ERR no such message"; }
        if (verb === "TOP") {
            const n = pick(a[0]);
            if (!n) return "-ERR no such message";
            const m = msgs[n - 1], k = m.indexOf("\r\n\r\n");
            const head = m.slice(0, k + 4), body = m.slice(k + 4).split("\r\n").slice(0, -1).slice(0, +a[1]).map((l) => l + "\r\n").join("");
            return multi("top of message follows", head + body);
        }
        if (verb === "DELE") { const n = pick(args); if (!n) return `-ERR message ${args} already deleted`; st.dele.add(n); return `+OK message ${n} deleted`; }
        if (verb === "RSET") { st.dele.clear(); return `+OK maildrop has ${msgs.length} messages`; }
        if (verb === "NOOP") return "+OK";
        if (verb === "QUIT") { st.committed = st.authed ? [...st.dele] : null; setTimeout(() => (x.c.wq || Promise.resolve()).then(() => setTimeout(() => x.close(), 5)), (o.delay || 0) + 5); return o.quitErr ? "-ERR some deleted messages not removed" : "+OK dewey POP3 server signing off"; }
        return "-ERR unknown command";
    }
    srv.start({
        connect(c) {
            st.conns++;
            const x = { c, buf: "", sasl: null, st, send: (s) => send(c, s), close: () => { c.dead = true; try { c.close(); } catch (e) {} } };
            c.x = x;
            st.x = x;
            if (o.onConnect) o.onConnect(x);
            const g = o.greeting === undefined ? `+OK POP3 fake ready ${STAMP}` : o.greeting;
            if (g !== null) send(c, g.endsWith("\r\n") ? g : g + "\r\n");
        },
        close(c) { st.closed++; c.dead = true; },
        data(c, b) { if (c.x.pipe) return c.x.pipe(b); c.x.chain = (c.x.chain || Promise.resolve()).then(() => proc(c, b)); },
    });
    async function proc(c, b) {
        const x = c.x;
        const chunk = latin1(b);
        st.writes.push(chunk);
        if (o.raw) return o.raw(x, chunk);
        x.buf += chunk;
        for (;;) {
            const i = x.buf.indexOf("\r\n");
            if (i < 0) return;
            const line = x.buf.slice(0, i);
            x.buf = x.buf.slice(i + 2);
            st.log.push("C:" + line);
            if (x.sasl) { st.cmds.push("SASL " + line); reply(c, await x.sasl(line)); continue; }
            st.cmds.push(line);
            const sp = line.indexOf(" ");
            const verb = (sp < 0 ? line : line.slice(0, sp)).toUpperCase();
            const args = sp < 0 ? "" : line.slice(sp + 1);
            const cmd = { verb, args, line };
            let r = o.on ? await o.on(cmd, x) : undefined;
            if (r === undefined) r = await dflt(cmd, x);
            reply(c, r);
        }
    }
    return { srv, st, port: srv.port, close: () => srv.close() };
}
