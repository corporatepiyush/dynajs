// covers: contract dyna:pdf.*
// Each check pairs with a line of tests/types/pdf/pdf_types.ts (tsc --strict, run by tools/dts-tsc.js) where one exists; a negative there is a throw here.
import { sections as __kitSections } from "../lib/kit.js";
const __kitS = __kitSections("test_types_pdf_probe");
import * as csv from "dyna:csv";
import * as imap from "dyna:imap";
import * as smtp from "dyna:smtp";
import * as mqttm from "dyna:mqtt";
import * as dkimm from "dyna:dkim";
import * as ftpm from "dyna:ftp";
import * as smppm from "dyna:smpp";
import * as grpcm from "dyna:grpc";
import * as imagem from "dyna:image";
import * as pdfm from "dyna:pdf";
import * as mysqlm from "dyna:mysql";
import * as pgm from "dyna:postgres";
import * as net from "dyna:net";
import * as http from "dyna:http";
import * as file from "dyna:file";
let pass = 0, fail = 0;
function ok(c, l) { if (c) pass++; else { fail++; print("FAIL " + l); } }
async function throws(l, f, ctor) { try { await f(); ok(false, l + " (no throw)"); } catch (e) { ok(!ctor || e instanceof ctor || e.constructor.name === ctor.name || e.name === ctor.name, l + " wrong error " + e.constructor.name + ": " + e.message); } }
const X = [[1],[2],[3],[4],[5],[6]], y = [1,2,3,4,5,6];
{
    const hdir = file.makeTempDir("types5h");
    const hc = {
        im: new imap.ImapClient({ host: "127.0.0.1", port: 1, tls: "none" }), sm: new smtp.SmtpClient({ host: "127.0.0.1", port: 1, tls: "none" }),
        pg: new pgm.PostgreSQL({ host: "127.0.0.1", port: 1 }), mq: new mqttm.MQTTClient({ host: "127.0.0.1", port: 1 }),
        fc: new ftpm.FtpClient({ host: "127.0.0.1", port: 1 }), us: new net.UDPSocket({ port: 0, host: "127.0.0.1" }), hcl: new http.HTTPClient(), my: new mysqlm.MySQL({ host: "127.0.0.1", port: 1 }), sp: new smppm.SmppClient({ host: "127.0.0.1", port: 1, systemId: "a", password: "b", mode: "transmitter" }),
    };
    // coerces: the sink keeps ToString for non-buffer values (file writers); iterates: a non-buffer array is a source (postgres); shared: the type is AllowSharedBufferSource
    const sinks = [
        ["csv.index", (v) => csv.index(v), { shared: true }], ["imap.append", (v) => hc.im.append("INBOX", v), { shared: true }], ["smtp.send data", (v) => hc.sm.send({ from: "a@b.c", to: "d@e.f", data: v }), { shared: true }],
        ["postgres.copyFrom", (v) => hc.pg.copyFrom("COPY t FROM STDIN", v), { iterates: true, shared: true }], ["mqtt.publish", (v) => hc.mq.publish("t", v), {}],
        ["dkim.sign", (v) => dkimm.sign(v, { domain: "e.com", selector: "s", privateKey: "x" }), {}], ["ftp.upload", (v) => hc.fc.upload("/x", v), {}],
        ["smpp.submit data", (v) => hc.sp.submit({ from: "1", to: "2", data: v }), {}], ["file.writeFile", (v) => file.writeFile(new file.Path(hdir + "/h.bin"), v), {}],
        ["http.post body", (v) => hc.hcl.post("http://127.0.0.1:1/", v), { coerces: true }],
        ["mysql.query parameter", (v) => hc.my.query("select ?", [v]), { coerces: true }],
        ["udp.send", (v) => hc.us.send(v, "127.0.0.1", hc.us.port), {}], ["net.delimiterDecoder delimiter", (v) => net.delimiterDecoder({ delimiter: v, maxFrameLength: 64 }), {}],
        ["pdf.PDFReader", (v) => new pdfm.PDFReader(v), {}], ["pdf.extractPages", (v) => pdfm.extractPages(v, [0]), {}], ["pdf.embedJPEG", (v) => new pdfm.PDFDocument({}).embedJPEG(v, 8, 8), {}],
        ["grpc.encodeFrame", (v) => grpcm.encodeFrame(v), {}], ["grpc.decodeFrame", (v) => grpcm.decodeFrame(v), {}], ["image.open", (v) => imagem.open(v), {}],
    ];
    const outcome = async (f) => { try { const r = f(); if (r && r.then) await r.catch((e) => { throw e; }); return "accept"; } catch (e) { return e instanceof TypeError ? "TypeError" : e instanceof RangeError ? "RangeError" : "other"; } };
    let ran = 0;
    const refuse = {
        "detached ArrayBuffer": () => { const b = new ArrayBuffer(8); b.transfer(); return b; },
        "detached view": () => { const b = new ArrayBuffer(8); const u = new Uint8Array(b); b.transfer(); return u; },
        "resizable buffer shrunk under an offset view": () => { const r = new ArrayBuffer(8, { maxByteLength: 16 }); const u = new Uint8Array(r, 4); r.resize(2); return u; },
        "Proxy over a Uint8Array": () => new Proxy(new Uint8Array(4), {}),
        "growable SharedArrayBuffer view": () => new Uint8Array(new SharedArrayBuffer(4, { maxByteLength: 8 })),
    };
    const hostileCb = {
        "valueOf and toString bomb": () => ({ valueOf() { ran++; throw new Error("ran"); }, toString() { ran++; throw new Error("ran"); } }),
        "Symbol.toPrimitive bomb": () => ({ [Symbol.toPrimitive]() { ran++; throw new Error("ran"); } }),
        "length getter bomb": () => ({ get length() { ran++; throw new Error("ran"); }, get byteLength() { ran++; throw new Error("ran"); } }),
    };
    const fine = {
        "view with a throwing own buffer getter": () => { const u = new Uint8Array(4); Object.defineProperty(u, "buffer", { get() { ran++; throw new Error("ran"); } }); return u; },
        "subclass with lying length and byteLength": () => { class X extends Uint8Array { get byteLength() { ran++; return 1 << 30; } get length() { ran++; return 1 << 30; } } return new X(4); },
        "length-tracking view over a resizable buffer": () => new Uint8Array(new ArrayBuffer(8, { maxByteLength: 16 })),
        "view at a nonzero offset": () => new Uint8Array(new ArrayBuffer(16), 3, 5),
        "empty view": () => new Uint8Array(0),
    };
    for (const [sn, fn, o] of sinks) {
        for (const [cn, mk] of Object.entries(refuse)) { const r = await outcome(() => fn(mk())); if (o.shared && cn === "growable SharedArrayBuffer view") ok(r !== "TypeError", sn + " accepts " + cn); else ok(r === "TypeError", sn + " refuses " + cn); }
        if (!o.coerces) for (const [cn, mk] of Object.entries(hostileCb)) { const before = ran; const r = await outcome(() => fn(mk())); ok((o.iterates && cn === "length getter bomb") || r === "TypeError", sn + " refuses " + cn); ok(ran === before || (o.iterates && cn === "length getter bomb"), sn + " never runs a " + cn); }
        for (const [cn, mk] of Object.entries(fine)) { const before = ran; const r = await outcome(() => fn(mk())); ok(r !== "TypeError" || sn === "image.open" && cn === "empty view", sn + " accepts " + cn + " (" + r + ")"); ok(ran === before, sn + " ignores the " + cn + " getters"); }
    }
    for (const [cn, c] of Object.entries(hc)) {
        ok(typeof c[Symbol.asyncDispose] === "function", cn + " has asyncDispose");
        const r1 = await c[Symbol.asyncDispose]();
        ok(r1 === undefined && c.closed === true, cn + " asyncDispose resolves and closes an idle client");
        ok((await c[Symbol.asyncDispose]()) === undefined, cn + " asyncDispose is idempotent");
    }
    for (const c of Object.values(hc)) try { c.close(); } catch (e) {}
    file.removeAll(hdir);
}
const outcomeOf = async (f) => { try { const r = f(); if (r && r.then) await r; return "accept"; } catch (e) { return e instanceof TypeError ? "TypeError" : "other"; } };
// nats publish payload is ByteSource | string against a minimal INFO/PONG server: wider arrays, shared and exotic sources are TypeError, a hostile callback never runs
print("test_types_pdf_probe: " + pass + " passed, " + fail + " failed");
if (fail) throw new Error(fail + " of " + (pass + fail) + " checks failed");
__kitS.end();
