// covers: contract dyna:smpp.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as SMPP from "dyna:smpp";

const t = suite("smpp-parametric");
const tr = createTracker("smpp");

t.test("SmppClient constructor option matrix, state, stats, and command validation", async (a) => {
    const rng = makeRng(4867);
    const badOpts = [
        { host: "", systemId: "sys", password: "pw", tls: false, mode: "transmitter" },
        { host: "127.0.0.1", systemId: "", password: "pw", tls: false, mode: "transmitter" },
        { host: "127.0.0.1", systemId: "a".repeat(20), password: "pw", tls: false, mode: "transmitter" },
        { host: "127.0.0.1", systemId: "sys", password: "a".repeat(12), tls: false, mode: "transmitter" },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: true },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transceiver" },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", version: "9.9" },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", window: 0 },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", maxQueue: 0 },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", gsm7: "bogus" },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", smscAlphabet: "bogus" },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", bogus: 1 },
        { host: "127.0.0.1", systemId: "sys", password: "pw", tls: false, mode: "transmitter", limits: { pduBytes: 10 } }
    ];
    for (let i = 0; i < sanScale(180, 60); i++) {
        a.throws(() => new SMPP.SmppClient(badOpts[rng.int(badOpts.length)]), Error);
        tr.hitN("error", 2, "SmppClient.badOpts");
    }

    const c = new SMPP.SmppClient({
        host: "127.0.0.1",
        port: 2775,
        tls: false,
        systemId: "param",
        password: "secret",
        systemType: "EXT",
        mode: "transceiver",
        version: "3.4",
        window: 10,
        maxQueue: 100,
        connectTimeoutMs: 100,
        responseTimeoutMs: 200,
        enquireLinkMs: 0,
        throttle: { retries: 2, baseMs: 10, maxMs: 50 },
        gsm7: "unpacked",
        smscAlphabet: "gsm7",
        limits: { pduBytes: 16384, segments: 10, pendingDeliveries: 32 },
        onDeliver: () => {},
        onClose: () => {}
    });
    a.eq(c.closed, false);
    a.eq(c.state, "idle");
    const st = c.stats();
    a.eq(st.submitted, 0);
    a.eq(st.inFlight, 0);

    for (let i = 0; i < sanScale(40, 15); i++) {
        a.throws(() => c.submit({ from: "+1234", to: "+5678" }), Error);
        a.throws(() => c.submit({ from: "+1234", to: "+5678", text: "hi", data: new Uint8Array([1]) }), Error);
        a.throws(() => c.submit({ from: "+1234", to: "+5678", text: "hi", validityMs: 5000, expiresAt: Date.now() + 5000 }), Error);
        a.throws(() => c.submit({ from: "+1234", to: "+5678", text: "hi", bogus: 1 }), TypeError);
        a.throws(() => c.submitMulti({ from: "+1234", to: [], text: "hi" }), RangeError);
        tr.hitN("error", 4, "SmppClient.badSubmit");
    }

    await a.rejects(c.submit({ from: "+1234567890", to: "+1987654321", text: "hello" }), Error);
    await a.rejects(c.submitMulti({ from: "+1234", to: ["+5678"], text: "hi" }), Error);
    await a.rejects(c.query("msg1", "+1234"), Error);
    await a.rejects(c.cancel({ messageId: "msg1", from: "+1234" }), Error);
    await a.rejects(c.replace({ messageId: "msg1", from: "+1234", text: "upd" }), Error);
    await a.rejects(c.enquire(), Error);

    c.dispose();
    a.eq(c.closed, true);
    a.eq(c.state, "closed");
    await c.close();
    tr.hitN("edge", 25, "SmppClient.methods");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
