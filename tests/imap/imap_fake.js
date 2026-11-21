import { TCPServer } from "dyna:net";
import { PBKDF2, HMAC, SHA1, SHA256, SHA512 } from "dyna:crypto";

export const enc = new TextEncoder(), dec = new TextDecoder();
export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const latin1 = (b) => { let s = ""; for (let i = 0; i < b.length; i += 8192) s += String.fromCharCode.apply(null, b.subarray(i, i + 8192)); return s; };
export const bytes = (s) => Uint8Array.from(s, (ch) => ch.charCodeAt(0) & 255);
export const CAPS = "IMAP4rev2 IMAP4rev1 AUTH=PLAIN SASL-IR LITERAL+ ENABLE ID MOVE UIDPLUS ESEARCH LIST-EXTENDED LIST-STATUS SPECIAL-USE CREATE-SPECIAL-USE CONDSTORE UNSELECT NAMESPACE UTF8=ACCEPT";

export function scramServer(mech, user, pass, salt, iterations, snonce, badsig, skipFinal) {
    const h = { "SCRAM-SHA-1": "sha1", "SCRAM-SHA-256": "sha256", "SCRAM-SHA-512": "sha512" }[mech];
    const H = { sha1: SHA1, sha256: SHA256, sha512: SHA512 }[h];
    const len = { sha1: 20, sha256: 32, sha512: 64 }[h];
    let first, sfirst, keys;
    return async (line) => {
        if (first === undefined) {
            first = atob(line);
            const m = /^n,[^,]*,n=([^,]*),r=([^,]*)$/.exec(first);
            if (!m) return { reply: "$T BAD bad client-first", done: true };
            if (m[1] !== user) return { reply: "$T NO [AUTHENTICATIONFAILED] unknown user", done: true };
            sfirst = `r=${m[2]}${snonce || "srvNonce3rfcXYZ"},s=${salt},i=${iterations}`;
            const sp = await PBKDF2({ hash: h, password: pass, salt: bytes(atob(salt)), iterations, length: len });
            keys = { ck: HMAC(h, sp, "Client Key"), sk: HMAC(h, sp, "Server Key"), badsig };
            keys.stored = H(keys.ck);
            return { reply: "+ " + btoa(sfirst) };
        }
        if (!keys.final) {
            if (line === "*") return { reply: "$T BAD aborted", done: true };
            const fin = atob(line);
            const m = /^(c=[^,]*,r=[^,]*),p=(.*)$/.exec(fin);
            const am = first.replace(/^n,[^,]*,/, "") + "," + sfirst + "," + (m ? m[1] : "");
            const sig = HMAC(h, keys.stored, am);
            const proof = m ? bytes(atob(m[2])) : new Uint8Array(0);
            const ck = proof.map((b, i) => b ^ sig[i]);
            if (!m || latin1(H(ck)) !== latin1(keys.stored)) return { reply: "$T NO [AUTHENTICATIONFAILED] bad proof", done: true };
            keys.final = true;
            if (skipFinal) return { reply: "$T OK done", done: true };
            const ss = HMAC(h, keys.sk, am);
            return { reply: "+ " + btoa("v=" + btoa(latin1(keys.badsig ? ss.map((b) => b ^ 1) : ss))), keys };
        }
        return { reply: line === "" ? `$T OK ${mech} authentication successful` : "$T BAD expected empty", done: true };
    };
}

export function fakeImap(o = {}) {
    const caps = o.caps ?? CAPS;
    const st = { log: [], cmds: [], writes: [], conns: 0, closed: 0, authed: false, lits: [] };
    const srv = new TCPServer({ port: 0, ...(o.tls ? { tls: o.tls } : {}) });
    const w = (c, b) => { if (c.dead) return; try { c.write(b); } catch (e) { c.dead = true; } };
    const send = (c, s) => {
        if (s === null || s === undefined || c.dead) return;
        const b = typeof s === "string" ? enc.encode(s) : s;
        st.log.push("S:" + latin1(b));
        const sa = st.split ?? o.splitAt;
        if (sa !== undefined && b.length > 1) {
            const k = Math.min(sa, b.length);
            c.wq = (c.wq || Promise.resolve()).then(async () => { w(c, b.subarray(0, k)); await sleep(3); w(c, b.subarray(k)); });
        } else if (c.wq) c.wq = c.wq.then(() => w(c, b));
        else w(c, b);
    };
    const reply = (c, tag, r) => {
        if (r === null || r === undefined) return;
        const t = r.replace(/\$T/g, tag);
        const out = t.endsWith("\r\n") ? t : t + "\r\n";
        if (o.delay) setTimeout(() => send(c, out), o.delay); else send(c, out);
    };
    async function dflt(cmd, x) {
        const { verb, tag, args } = cmd;
        if (verb === "CAPABILITY") return "* CAPABILITY " + (st.authed && o.authCaps ? o.authCaps : caps) + "\r\n$T OK done";
        if (verb === "LOGIN") { st.authed = true; st.login = args; return o.okCaps ? `$T OK [CAPABILITY ${o.okCaps}] ok` : "$T OK logged in"; }
        if (verb === "AUTHENTICATE") {
            const [mech, ir] = args.split(" ");
            st.mech = mech;
            st.ir = ir;
            if (mech.startsWith("SCRAM-")) {
                const fn = scramServer(mech, o.user || "user", o.pass || "pencil", o.salt || "W22ZaJ0SNY7soEsUEjb6gQ==", o.iterations || 4096, o.snonce, o.badsig, o.skipFinal);
                x.sasl = async (line) => { const r = await fn(line); if (r.done) { x.sasl = null; if (/ OK /.test(r.reply)) st.authed = true; } return r.reply; };
                if (ir !== undefined) return x.sasl(ir === "=" ? "" : ir);
                return "+ ";
            }
            const fin = (resp) => {
                st.saslResp = resp;
                if (mech === "PLAIN") { const p = atob(resp).split("\0"); st.plain = p; if (p[1] === (o.user || "user") && p[2] === (o.pass || "pencil")) { st.authed = true; return o.okCaps ? `$T OK [CAPABILITY ${o.okCaps}] ok` : "$T OK ok"; } return "$T NO [AUTHENTICATIONFAILED] bad"; }
                st.authed = true;
                return "$T OK ok";
            };
            if (ir !== undefined) return fin(ir === "=" ? "" : ir);
            x.sasl = async (line) => { x.sasl = null; return fin(line); };
            return "+ ";
        }
        if (verb === "ENABLE") { const cur = st.authed && o.authCaps ? o.authCaps : caps; const want = args.split(" ").filter((k) => (" " + cur + " ").includes(" " + k + " ")); st.enabled = want; return (want.length ? "* ENABLED " + want.join(" ") + "\r\n" : "") + "$T OK enabled"; }
        if (verb === "ID") { st.id = args; return "* ID NIL\r\n$T OK id"; }
        if (verb === "NAMESPACE") return '* NAMESPACE (("" "/")("~" "/")) (("#users/" "/")) NIL\r\n$T OK ns';
        if (verb === "SELECT" || verb === "EXAMINE") return "* 18 EXISTS\r\n* FLAGS (\\Answered \\Flagged \\Deleted \\Seen \\Draft)\r\n* OK [PERMANENTFLAGS (\\Deleted \\Seen \\*)] ok\r\n* OK [UIDVALIDITY 3857529045] UIDs valid\r\n* OK [UIDNEXT 4392] next\r\n* OK [HIGHESTMODSEQ 715194045007] hm\r\n* LIST () \"/\" INBOX\r\n$T OK [" + (verb === "EXAMINE" ? "READ-ONLY" : "READ-WRITE") + "] done";
        if (verb === "IDLE") { x.idleTag = tag; st.idles = (st.idles || 0) + 1; if (o.onIdle) setTimeout(() => o.onIdle(x), 1); return "+ idling"; }
        if (verb === "LOGOUT") { setTimeout(() => x.close(), 5); return "* BYE logging out\r\n$T OK bye"; }
        return "$T OK done";
    }
    srv.start({
        connect(c) {
            st.conns++;
            st.c = c;
            const x = { c, buf: "", need: 0, acc: "", lits: [], sasl: null, st, send: (s) => send(c, s), close: () => { c.dead = true; c.close(); } };
            c.x = x;
            if (o.onConnect) o.onConnect(x);
            const g = o.greeting === undefined ? `* OK [CAPABILITY ${caps}] fake ready` : o.greeting;
            if (g !== null) send(c, g.endsWith("\r\n") ? g : g + "\r\n");
        },
        close(c) { st.closed++; c.dead = true; },
        data(c, b) { if (c.x.pipe) return c.x.pipe(b); c.x.chain = (c.x.chain || Promise.resolve()).then(() => proc(c, b)); },
    });
    async function proc(c, b) {
        {
            const x = c.x;
            const chunk = latin1(b);
            st.writes.push(chunk);
            if (o.raw) return o.raw(x, chunk);
            x.buf += chunk;
            for (;;) {
                if (x.need) {
                    if (x.buf.length < x.need) return;
                    const lit = x.buf.slice(0, x.need);
                    x.lits.push(lit);
                    st.lits.push(lit);
                    x.acc += lit;
                    x.buf = x.buf.slice(x.need);
                    x.need = 0;
                    continue;
                }
                const i = x.buf.indexOf("\r\n");
                if (i < 0) return;
                const line = x.buf.slice(0, i);
                x.buf = x.buf.slice(i + 2);
                if (x.idleTag && !x.acc) {
                    st.log.push("C:" + line);
                    st.cmds.push(line);
                    if (line.toUpperCase() === "DONE") { const t = x.idleTag; x.idleTag = null; reply(c, t, o.onDone ? o.onDone(x) : "$T OK IDLE terminated"); } else st.idleBad = (st.idleBad || 0) + 1;
                    continue;
                }
                if (x.sasl && !x.acc) { st.log.push("C:" + line); st.cmds.push("SASL " + line); const r = await x.sasl(line); reply(c, x.saslTag, r); continue; }
                const m = /\{(\d+)(\+|-)?\}$/.exec(line);
                if (m) {
                    x.acc += line + "\r\n";
                    x.need = +m[1];
                    if (!m[2]) {
                        const lr = o.onLiteral ? o.onLiteral(x.acc, x) : "+ go";
                        if (lr && lr.startsWith("+")) send(c, lr + "\r\n");
                        else if (lr) { const tag = x.acc.split(" ")[0]; x.acc = ""; x.need = 0; reply(c, tag, lr); }
                    }
                    if (x.need === 0) { st.cmds.push(x.acc.trim()); continue; }
                    continue;
                }
                const full = x.acc + line;
                x.acc = "";
                const sp = full.indexOf(" ");
                const tag = full.slice(0, sp);
                let rest = full.slice(sp + 1);
                let verb = rest.split(" ")[0].toUpperCase();
                if (verb === "UID") { const v2 = rest.split(" ")[1].toUpperCase(); verb = "UID " + v2; rest = rest.slice(4); }
                const args = rest.slice(rest.split(" ")[0].length + 1);
                const cmd = { tag, verb, args, full, lits: x.lits };
                x.lits = [];
                st.cmds.push(full);
                st.log.push("C:" + full);
                if (verb === "AUTHENTICATE") x.saslTag = tag;
                let r = o.on ? await o.on(cmd, x) : undefined;
                if (r === undefined) r = await dflt(cmd, x);
                reply(c, tag, r);
            }
        }
    }
    return { srv, st, port: srv.port, close: () => srv.close() };
}
