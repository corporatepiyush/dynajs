// covers: contract dyna:smpp.* -- spec for SmppClient bind, submit, submitMulti, query, cancel, replace, deliver, TLS
import { describeModule, verify } from "dyna:test";
import { SmppClient } from "dyna:smpp";
import * as file from "dyna:file";
import { fakeSmsc, CMD, cs, tlv, receiptText, enc } from "./smpp_fake.js";
import { testCert } from "../lib/services.js";

const m = describeModule("dyna:smpp");

let tmpDir = null;
let cert = null;

m.beforeAll(() => {
    tmpDir = file.makeTempDir("smpp_fn_spec_");
    cert = testCert({ dir: String(tmpDir) });
});

m.afterAll(() => {
    if (tmpDir) {
        try {
            file.removeAll(tmpDir);
        } catch {}
    }
});

function baseOpts(srv, extra = {}) {
    return {
        host: "127.0.0.1",
        port: srv.port,
        tls: false,
        systemId: "esme",
        password: "secret",
        mode: "transmitter",
        enquireLinkMs: 0,
        connectTimeoutMs: 4000,
        responseTimeoutMs: 4000,
        ...extra,
    };
}

m.cls("SmppClient", (c) => {
    c.fn("constructor", (t) => {
        t.it("validates SmppOptions, limits, throttle, hostile args, and preserves prototypes", (a) => {
            verify.rejectsAll(
                a,
                (arg) => new SmppClient(arg),
                [
                    null,
                    undefined,
                    {},
                    { host: "127.0.0.1", systemId: "esme", password: "pw", mode: "transmitter" },
                    { host: "", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "", password: "pw", mode: "transmitter" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transceiver" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "receiver" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", unknownKey: 1 },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "bogus" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", version: "4.0" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", window: 0 },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", maxQueue: 0 },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", gsm7: "bad" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", smscAlphabet: "bad" },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", throttle: { retries: 200 } },
                    { host: "127.0.0.1", port: 2775, tls: false, systemId: "esme", password: "pw", mode: "transmitter", limits: { pduBytes: 10 } },
                ],
            );
            verify.hostileArgs(a, (arg) => new SmppClient(arg));
            verify.prototypeIntegrity(a, () => {
                const cl = new SmppClient({
                    host: "127.0.0.1",
                    port: 2775,
                    tls: false,
                    systemId: "esme",
                    password: "secret",
                    systemType: "VMS",
                    addressRange: "^123",
                    addrTon: 1,
                    addrNpi: 1,
                    mode: "transceiver",
                    version: "5.0",
                    window: 8,
                    maxQueue: 100,
                    connectTimeoutMs: 3000,
                    responseTimeoutMs: 3000,
                    enquireLinkMs: 0,
                    throttle: { retries: 2, baseMs: 10, maxMs: 50 },
                    gsm7: "unpacked",
                    smscAlphabet: "gsm7",
                    limits: {
                        pduBytes: 65536,
                        segments: 10,
                        pendingDeliveries: 32,
                        reassemblyMessages: 32,
                        reassemblyBytes: 65536,
                        reassemblyMs: 5000,
                    },
                    onDeliver() {},
                    onClose() {},
                });
                cl.dispose();
            });
        });
    });

    c.fn("connect", (t) => {
        t.it("binds in transmitter, receiver, and transceiver modes, tracks state, supports TLS, and reports bind failures", async (a) => {
            const srv = fakeSmsc({ scId: "SPEC-SMSC", scVersion: 0x50 });
            let closedCount = 0;
            const cl = new SmppClient(
                baseOpts(srv, {
                    mode: "transceiver",
                    version: "5.0",
                    onDeliver() {},
                    onClose() {
                        closedCount++;
                    },
                }),
            );
            const clBadPw = new SmppClient(baseOpts(srv, { password: "wrong" }));
            try {
                a.expect(cl.state).toBe("idle");
                const b1 = await cl.connect();
                const b2 = await cl.connect();
                a.expect(b1.systemId).toBe("SPEC-SMSC");
                a.expect(b1.version).toBe("5.0");
                a.expect(b2.systemId).toBe("SPEC-SMSC");
                a.expect(cl.state).toBe("bound");

                await cl.close();
                a.expect(cl.state).toBe("closed");
                a.expect(closedCount).toBe(1);

                let eBind = null;
                try {
                    await clBadPw.connect();
                } catch (e) {
                    eBind = e;
                }
                a.expect(eBind).not.toBeNull();
                a.expect(eBind.code).toBe("SMPP_BIND");
                a.expect(eBind.status).toBe(0x0e);

                if (cert) {
                    const srvTls = fakeSmsc({ tls: { cert: cert.cert, key: cert.key } });
                    const clTls = new SmppClient(baseOpts(srvTls, { tls: { ca: cert.ca, servername: "localhost" } }));
                    const clBadTls = new SmppClient(baseOpts(srvTls, { tls: { ca: cert.ca, servername: "wrong.example" } }));
                    try {
                        const r = await clTls.connect();
                        a.expect(r.systemId).toBe("FAKESMSC");
                        await clTls.close();

                        let eTls = null;
                        try {
                            await clBadTls.connect();
                        } catch (e) {
                            eTls = e;
                        }
                        a.expect(eTls).not.toBeNull();
                        a.expect(eTls.code).toBe("SMPP_TLS");
                    } finally {
                        clTls.dispose();
                        clBadTls.dispose();
                        srvTls.close();
                    }
                }
            } finally {
                cl.dispose();
                clBadPw.dispose();
                srv.close();
            }
        });
    });

    c.fn("submit", (t) => {
        t.it("submits GSM-7, UCS-2, latin1, ascii, binary, UDH/SAR/payload concat, options, and TLVs", async (a) => {
            const srv = fakeSmsc({ congestion: 12 });
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();

                const r1 = await cl.submit({
                    from: "+15550001111",
                    to: "15550002222",
                    text: "Hello SMPP!",
                    serviceType: "CMT",
                    priority: 1,
                    protocolId: 0,
                    registeredDelivery: 1,
                    replaceIfPresent: false,
                    scheduleAt: new Date("2027-01-01T00:00:00Z"),
                    validityMs: 60000,
                    mode: "storeForward",
                    tlvs: [{ tag: 0x1400, value: enc.encode("meta") }],
                });
                a.expect(r1.segments).toBe(1);
                a.expect(r1.encoding).toBe("gsm7");
                a.expect(r1.messageId).toBe(r1.messageIds[0]);
                a.expect(r1.parts[0].congestion).toBe(12);

                const rUdh = await cl.submit({
                    from: "Brand",
                    to: { addr: "447700900123", ton: 1, npi: 1 },
                    text: "A".repeat(200),
                    concat: "udh",
                });
                a.expect(rUdh.segments).toBe(2);

                const rSar = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    text: "B".repeat(200),
                    concat: "sar",
                });
                a.expect(rSar.segments).toBe(2);

                const rPayload = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    text: "C".repeat(200),
                    concat: "payload",
                });
                a.expect(rPayload.segments).toBe(1);

                const rUcs2 = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    text: "Hello 世界",
                    encoding: "auto",
                });
                a.expect(rUcs2.encoding).toBe("ucs2");

                const rLatin1 = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    text: "café",
                    encoding: "latin1",
                });
                a.expect(rLatin1.encoding).toBe("latin1");

                const rAscii = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    text: "plain ascii",
                    encoding: "ascii",
                });
                a.expect(rAscii.encoding).toBe("ascii");

                const rBin = await cl.submit({
                    from: "Brand",
                    to: "15550002222",
                    data: new Uint8Array([0x05, 0x00, 0x03, 0x01, 0x01, 0x01, 0xde, 0xad]),
                    dataCoding: 4,
                    udhi: true,
                });
                a.expect(rBin.encoding).toBe("binary");

                let eEnc = null;
                try {
                    await cl.submit({ from: "Brand", to: "15550002222", text: "世界", encoding: "gsm7" });
                } catch (e) {
                    eEnc = e;
                }
                a.expect(eEnc).not.toBeNull();
                a.expect(eEnc.code).toBe("SMPP_ENCODING");

                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });

        t.it("retries ESME_RTHROTTLED and rejects writes in receiver mode with SMPP_STATE", async (a) => {
            let attempts = 0;
            const srv = fakeSmsc({
                on(p) {
                    if (p.id === CMD.submit_sm) {
                        attempts++;
                        if (attempts === 1) {
                            return { id: (CMD.submit_sm | 0x80000000) >>> 0, status: 0x58, body: [] };
                        }
                    }
                },
            });
            const clTx = new SmppClient(baseOpts(srv, { throttle: { retries: 3, baseMs: 10, maxMs: 50 } }));
            const clRx = new SmppClient(baseOpts(srv, { mode: "receiver", onDeliver() {} }));
            try {
                await clTx.connect();
                const res = await clTx.submit({ from: "S", to: "1", text: "retry me" });
                a.expect(res.segments).toBe(1);
                a.expect(attempts).toBe(2);
                a.expect(clTx.stats().throttled).toBeGreaterThanOrEqual(1);
                await clTx.close();

                await clRx.connect();
                let eState = null;
                try {
                    await clRx.submit({ from: "S", to: "1", text: "blocked" });
                } catch (e) {
                    eState = e;
                }
                a.expect(eState).not.toBeNull();
                a.expect(eState.code).toBe("SMPP_STATE");
                await clRx.close();
            } finally {
                clTx.dispose();
                clRx.dispose();
                srv.close();
            }
        });
    });

    c.fn("submitMulti", (t) => {
        t.it("submits to addresses and distribution lists and parses unsuccess entries", async (a) => {
            const srv = fakeSmsc({
                on(p) {
                    if (p.id === CMD.submit_multi) {
                        return {
                            id: (CMD.submit_multi | 0x80000000) >>> 0,
                            status: 0,
                            body: [...cs("multi-1"), 1, 1, 1, ...cs("1999000"), 0, 0, 0, 0x0b],
                        };
                    }
                },
            });
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                const res = await cl.submitMulti({
                    from: "Brand",
                    to: ["+15551111", { addr: "1999000", ton: 1, npi: 1 }, { dl: "vip-list" }],
                    text: "Broadcast",
                });
                a.expect(res.messageId).toBe("multi-1");
                a.expect(res.unsuccess).toHaveLength(1);
                a.expect(res.unsuccess[0].addr).toBe("1999000");
                a.expect(res.unsuccess[0].status).toBe(0x0b);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("query", (t) => {
        t.it("queries message state and error code", async (a) => {
            const srv = fakeSmsc({ qstate: 2 });
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                const q = await cl.query("m1", "+15550001");
                a.expect(q.messageId).toBe("m1");
                a.expect(q.state).toBe(2);
                a.expect(q.stateName).toBe("DELIVRD");
                a.expect(q.errorCode).toBe(0);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("cancel", (t) => {
        t.it("cancels by messageId or by from/to/serviceType", async (a) => {
            const srv = fakeSmsc();
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.cancel({ messageId: "m1", from: "+15550001" });
                await cl.cancel({ from: "+15550001", to: "+15550002", serviceType: "CMT" });
                const cancels = srv.st.pdus.filter((p) => p.name === "cancel_sm");
                a.expect(cancels).toHaveLength(2);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("replace", (t) => {
        t.it("replaces message text with schedule/validity options and rejects non-GSM7", async (a) => {
            const srv = fakeSmsc();
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.replace({
                    messageId: "m1",
                    from: "+15550001",
                    text: "Updated text",
                    validityMs: 60000,
                    registeredDelivery: 1,
                    defaultMsgId: 0,
                });
                let eEnc = null;
                try {
                    await cl.replace({ messageId: "m1", from: "+15550001", text: "世界" });
                } catch (e) {
                    eEnc = e;
                }
                a.expect(eEnc).not.toBeNull();
                a.expect(eEnc.code).toBe("SMPP_ENCODING");
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("enquire", (t) => {
        t.it("completes enquire_link round trip", async (a) => {
            const srv = fakeSmsc();
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.enquire();
                a.expect(srv.st.pdus.some((p) => p.name === "enquire_link")).toBe(true);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("deliveries", (t) => {
        t.it("receives deliver_sm, reassembles UDH multipart messages, and parses delivery receipts", async (a) => {
            const received = [];
            let resolveAll = null;
            const gotThree = new Promise((r) => {
                resolveAll = r;
            });
            const srv = fakeSmsc();
            const cl = new SmppClient(
                baseOpts(srv, {
                    mode: "transceiver",
                    onDeliver(d) {
                        received.push(d);
                        if (received.length >= 3) {
                            resolveAll();
                        }
                    },
                }),
            );
            try {
                await cl.connect();
                srv.st.x.deliver({ src: "491701", dst: "15551", sm: "Inbound MO", tlvs: [tlv(0x1401, "tagv")] });
                srv.st.x.deliver({
                    src: "491701",
                    dst: "15551",
                    esm: 0x40,
                    sm: Uint8Array.from([5, 0, 3, 7, 2, 1, ...enc.encode("Part1-")]),
                });
                srv.st.x.deliver({
                    src: "491701",
                    dst: "15551",
                    esm: 0x40,
                    sm: Uint8Array.from([5, 0, 3, 7, 2, 2, ...enc.encode("Part2")]),
                });
                srv.st.x.deliver({
                    src: "491701",
                    dst: "15551",
                    esm: 0x04,
                    sm: receiptText({ id: "m99", stat: "DELIVRD", err: "000" }),
                    tlvs: [tlv(0x0427, [2]), tlv(0x0423, [3, 0, 0])],
                });

                await gotThree;
                a.expect(received[0].text).toBe("Inbound MO");
                a.expect(received[0].tlvs).toHaveLength(1);
                a.expect(received[1].text).toBe("Part1-Part2");
                a.expect(received[1].parts).toBe(2);
                a.expect(received[1].totalParts).toBe(2);
                a.expect(received[2].receipt).toBeDefined();
                a.expect(received[2].receipt.id).toBe("m99");
                a.expect(received[2].receipt.stat).toBe("DELIVRD");
                a.expect(received[2].receipt.state).toBe(2);
                a.expect(received[2].receipt.networkError).toEqual({ type: 3, code: 0 });
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("stats", (t) => {
        t.it("reports all 16 SMPP session counters", async (a) => {
            const srv = fakeSmsc();
            const cl = new SmppClient(baseOpts(srv));
            try {
                await cl.connect();
                await cl.submit({ from: "S", to: "1", text: "stats" });
                const st = cl.stats();
                a.expect(st.submitted).toBe(1);
                a.expect(st.responses).toBeGreaterThanOrEqual(1);
                a.expect(st.delivered).toBe(0);
                a.expect(st.receipts).toBe(0);
                a.expect(st.throttled).toBe(0);
                a.expect(st.timeouts).toBe(0);
                a.expect(st.unmatched).toBe(0);
                a.expect(st.alerts).toBe(0);
                a.expect(st.inFlight).toBe(0);
                a.expect(st.pending).toBe(0);
                a.expect(st.bytesIn).toBeGreaterThan(0);
                a.expect(st.bytesOut).toBeGreaterThan(0);
                a.expect(st.congestion).toBeNull();
                a.expect(st.reassemblyEvicted).toBe(0);
                a.expect(st.reassemblyDuplicates).toBe(0);
                a.expect(st.reassemblyExpired).toBe(0);
                await cl.close();
            } finally {
                cl.dispose();
                srv.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), asyncDispose, dispose(), Symbol.dispose, and closed property", async (a) => {
            const srv = fakeSmsc();
            try {
                let refAsync = null;
                {
                    await using cl = new SmppClient(baseOpts(srv));
                    refAsync = cl;
                    await cl.connect();
                    a.expect(cl.closed).toBe(false);
                    a.expect(cl[Symbol.asyncDispose]).toBeTypeOf("function");
                    a.expect(cl[Symbol.dispose]).toBeTypeOf("function");
                }
                a.expect(refAsync.closed).toBe(true);

                let refSync = null;
                {
                    using cl2 = new SmppClient(baseOpts(srv));
                    refSync = cl2;
                    a.expect(cl2.closed).toBe(false);
                }
                a.expect(refSync.closed).toBe(true);
            } finally {
                srv.close();
            }
        });
    });
});

await m.run();
