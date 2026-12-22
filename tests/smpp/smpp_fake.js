// smpp_fake.js -- scripted in-process SMSC for the dyna:smpp suites, with its own PDU codec written from the SMPP 5.0 text (independent of src/core/smppk):
// header 16 octets, C-Octet strings, TLVs. o.on(pdu, x) overrides a reply: a { id, status, body } spec, an array of them, null for silence, undefined for the default.
import { TCPServer } from "dyna:net";

export const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
export const hex = (u8) => Array.from(u8, (b) => b.toString(16).padStart(2, "0")).join("");
export const unhex = (h) => Uint8Array.from(h.match(/../g) || [], (x) => parseInt(x, 16));
export const enc = new TextEncoder();
export const CMD = { generic_nack: 0x80000000, bind_receiver: 1, bind_transmitter: 2, query_sm: 3, submit_sm: 4, deliver_sm: 5, unbind: 6, replace_sm: 7, cancel_sm: 8, bind_transceiver: 9, outbind: 11, enquire_link: 0x15, submit_multi: 0x21, alert_notification: 0x102, data_sm: 0x103 };
export const NAME = Object.fromEntries(Object.entries(CMD).flatMap(([k, v]) => (v & 0x80000000 ? [[v, k]] : [[v, k], [(v | 0x80000000) >>> 0, k + "_resp"]])));
export const u32 = (n) => [(n >>> 24) & 255, (n >>> 16) & 255, (n >>> 8) & 255, n & 255];
export const u16 = (n) => [(n >>> 8) & 255, n & 255];
export const cs = (s) => [...enc.encode(s), 0];
export function tlv(tag, v) { const b = typeof v === "string" ? enc.encode(v) : v instanceof Uint8Array ? v : Uint8Array.from(v); return [...u16(tag), ...u16(b.length), ...b]; }
export function pdu(id, status, seq, body = []) {
    const b = Uint8Array.from(body);
    return Uint8Array.from([...u32(16 + b.length), ...u32(id), ...u32(status), ...u32(seq), ...b]);
}
export function dec(u8) {
    const dv = new DataView(u8.buffer, u8.byteOffset, u8.byteLength);
    return { len: dv.getUint32(0), id: dv.getUint32(4), status: dv.getUint32(8), seq: dv.getUint32(12), body: u8.subarray(16), raw: u8 };
}
export function reader(body) {
    let o = 0;
    const r = {
        get pos() { return o; },
        u8() { return body[o++]; },
        u16() { const v = (body[o] << 8) | body[o + 1]; o += 2; return v; },
        cstr() { let e = o; while (body[e] !== 0) e++; const s = new TextDecoder().decode(body.subarray(o, e)); o = e + 1; return s; },
        bytes(n) { const b = body.subarray(o, o + n); o += n; return b; },
        rest() { return body.subarray(o); },
        tlvs() { const t = []; while (o + 4 <= body.length) { const tag = r.u16(), l = r.u16(); t.push({ tag, value: r.bytes(l) }); } return t; },
    };
    return r;
}
export function parseBody(p) {
    const r = reader(p.body), n = NAME[p.id];
    if (n === "bind_transmitter" || n === "bind_receiver" || n === "bind_transceiver") return { systemId: r.cstr(), password: r.cstr(), systemType: r.cstr(), version: r.u8(), ton: r.u8(), npi: r.u8(), range: r.cstr() };
    if (n === "submit_sm" || n === "deliver_sm") {
        const o = { serviceType: r.cstr(), srcTon: r.u8(), srcNpi: r.u8(), src: r.cstr(), dstTon: r.u8(), dstNpi: r.u8(), dst: r.cstr(), esm: r.u8(), proto: r.u8(), prio: r.u8(), sched: r.cstr(), valid: r.cstr(), regdlv: r.u8(), repl: r.u8(), dc: r.u8(), defmsg: r.u8() };
        const l = r.u8(); o.sm = r.bytes(l); o.tlvs = r.tlvs(); return o;
    }
    if (n === "submit_multi") {
        const o = { serviceType: r.cstr(), srcTon: r.u8(), srcNpi: r.u8(), src: r.cstr() };
        const nd = r.u8(); o.dests = [];
        for (let i = 0; i < nd; i++) { const f = r.u8(); o.dests.push(f === 1 ? { ton: r.u8(), npi: r.u8(), addr: r.cstr() } : { dl: r.cstr() }); }
        Object.assign(o, { esm: r.u8(), proto: r.u8(), prio: r.u8(), sched: r.cstr(), valid: r.cstr(), regdlv: r.u8(), repl: r.u8(), dc: r.u8(), defmsg: r.u8() });
        const l = r.u8(); o.sm = r.bytes(l); o.tlvs = r.tlvs(); return o;
    }
    if (n === "query_sm") return { messageId: r.cstr(), srcTon: r.u8(), srcNpi: r.u8(), src: r.cstr() };
    if (n === "cancel_sm") return { serviceType: r.cstr(), messageId: r.cstr(), srcTon: r.u8(), srcNpi: r.u8(), src: r.cstr(), dstTon: r.u8(), dstNpi: r.u8(), dst: r.cstr() };
    if (n === "replace_sm") { const o = { messageId: r.cstr(), srcTon: r.u8(), srcNpi: r.u8(), src: r.cstr(), sched: r.cstr(), valid: r.cstr(), regdlv: r.u8(), defmsg: r.u8() }; const l = r.u8(); o.sm = r.bytes(l); return o; }
    return {};
}
export const udh = (sm) => (sm.length > 6 && sm[0] === 5 && sm[1] === 0 && sm[2] === 3 ? { ref: sm[3], total: sm[4], seq: sm[5], body: sm.subarray(6) } : null);

export function fakeSmsc(o = {}) {
    const st = { conns: 0, closed: 0, rx: [], pdus: [], writes: [], binds: [], msgs: 0, x: null, inflightMax: 0, inflight: 0 };
    const srv = new TCPServer({ port: 0, ...(o.tls ? { tls: o.tls } : {}) });
    const w = (c, b) => { if (c.dead) return; try { c.write(b); } catch (e) { c.dead = true; } };
    const send = (c, b) => { if (c.dead || b === null || b === undefined) return; w(c, b); };
    const respId = (id) => (id & 0x80000000 ? id : id | 0x80000000) >>> 0;
    function dflt(p, x) {
        const n = NAME[p.id], b = parseBody(p);
        if (n === "bind_transmitter" || n === "bind_receiver" || n === "bind_transceiver") {
            st.binds.push(b);
            if (o.bindStatus) return [{ id: respId(p.id), status: o.bindStatus, body: [] }];
            if (b.systemId !== (o.systemId || "esme") || b.password !== (o.password || "secret")) return [{ id: respId(p.id), status: 0x0e, body: [] }];
            x.bound = n; x.rx = n !== "bind_transmitter";
            return [{ id: respId(p.id), status: 0, body: [...cs(o.scId || "FAKESMSC"), ...(o.scVersion ? tlv(0x0210, [o.scVersion]) : [])] }];
        }
        if (n === "enquire_link") return [{ id: respId(p.id), status: 0, body: [] }];
        if (n === "unbind") { x.unbound = true; setTimeout(() => x.close(), 5); return [{ id: respId(p.id), status: 0, body: [] }]; }
        if (n === "submit_sm") { const id = o.idFn ? o.idFn(b, p) : "m" + (++st.msgs); return [{ id: respId(p.id), status: 0, body: [...cs(id), ...(o.congestion !== undefined ? tlv(0x0428, [o.congestion]) : [])] }]; }
        if (n === "submit_multi") { st.msgs++; return [{ id: respId(p.id), status: 0, body: [...cs("mm" + st.msgs), 0] }]; }
        if (n === "query_sm") return [{ id: respId(p.id), status: 0, body: [...cs(b.messageId), ...cs(""), o.qstate ?? 2, 0] }];
        if (n === "cancel_sm" || n === "replace_sm") return [{ id: respId(p.id), status: 0, body: [] }];
        if (n === "deliver_sm_resp" || n === "generic_nack") return null;
        return [{ id: 0x80000000, status: 3, body: [] }];
    }
    async function handle(c, p) {
        const x = c.x;
        st.pdus.push({ name: NAME[p.id] || "0x" + p.id.toString(16), seq: p.seq, status: p.status, body: parseBody(p), raw: p.raw });
        st.inflight++;
        st.inflightMax = Math.max(st.inflightMax, st.inflight);
        let r = o.on ? await o.on(p, x, st) : undefined;
        if (r === undefined) r = dflt(p, x);
        st.inflight--;
        if (r === null) return;
        for (const s of Array.isArray(r) ? r : [r]) {
            const seq = s.seq ?? p.seq;
            const bytes = s.raw ? s.raw : pdu(s.id, s.status ?? 0, seq, s.body || []);
            if (o.delay || s.delay) await sleep(s.delay ?? o.delay);
            send(c, bytes);
        }
    }
    srv.start({
        connect(c) {
            st.conns++;
            const x = { c, st, buf: new Uint8Array(0), send: (b) => send(c, b), close: () => { c.dead = true; try { c.close(); } catch (e) {} },
                deliver(f, seq = ++x.dseq) { send(c, pdu(CMD.deliver_sm, 0, seq, deliverBody(f))); return seq; } };
            x.dseq = 1000;
            c.x = x; st.x = x;
            if (o.onConnect) o.onConnect(x);
        },
        close(c) { st.closed++; c.dead = true; },
        data(c, b) {
            const x = c.x;
            st.writes.push(b);
            const nb = new Uint8Array(x.buf.length + b.length);
            nb.set(x.buf); nb.set(b, x.buf.length);
            x.buf = nb;
            x.chain = (x.chain || Promise.resolve()).then(async () => {
                for (;;) {
                    if (x.buf.length < 4) return;
                    const len = new DataView(x.buf.buffer, x.buf.byteOffset).getUint32(0);
                    if (len < 16 || x.buf.length < len) return;
                    const raw = x.buf.slice(0, len);
                    x.buf = x.buf.slice(len);
                    handle(c, dec(raw)).catch((e) => console.log("fake smsc error: " + e));
                }
            });
        },
    });
    return { srv, st, port: srv.port, close: () => srv.close() };
}

export function deliverBody(f) {
    const sm = f.sm instanceof Uint8Array ? f.sm : enc.encode(f.sm || "");
    return [...cs(f.serviceType || ""), f.srcTon ?? 1, f.srcNpi ?? 1, ...cs(f.src || "491701234567"), f.dstTon ?? 1, f.dstNpi ?? 1, ...cs(f.dst || "15551234"), f.esm ?? 0, 0, 0, ...cs(""), ...cs(""), 0, 0, f.dc ?? 0, 0, sm.length, ...sm, ...(f.tlvs || []).flat()];
}
export function receiptText(r) {
    return `id:${r.id} sub:${r.sub ?? "001"} dlvrd:${r.dlvrd ?? "001"} submit date:${r.sd ?? "2601011200"} done date:${r.dd ?? "2601011201"} stat:${r.stat ?? "DELIVRD"} err:${r.err ?? "000"} text:${r.text ?? "Hello"}`;
}
