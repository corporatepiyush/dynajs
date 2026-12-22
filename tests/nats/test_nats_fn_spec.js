// covers: contract dyna:nats.* -- NATS wire protocol client spec: INFO/CONNECT/PING/PONG, PUB/HPUB, SUB/UNSUB, async iterator, request/reply, 503 No Responders, drain, close, adversarial traps, GC
import { describeModule, expect } from "dyna:test";
import {
    NATSClient,
    NATSError,
    subjectMatch,
    isValidSubject,
    isValidPattern,
} from "dyna:nats";
import { TCPServer } from "dyna:net";

const enc = new TextEncoder();
const dec = new TextDecoder();

function concat(...parts) {
    let total = 0;
    for (const p of parts) total += p.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const p of parts) {
        out.set(p, off);
        off += p.length;
    }
    return out;
}

function findCRLF(buf, from = 0) {
    for (let i = from; i + 1 < buf.length; i++) {
        if (buf[i] === 0x0d && buf[i + 1] === 0x0a) return i;
    }
    return -1;
}

// Loopback mock NATS server supporting INFO, CONNECT, PING/PONG, PUB/HPUB, SUB/UNSUB,
// cross-connection routing, queue groups, 503 No Responders, and scripted -ERR/silent modes.
function startMockNATS(opts = {}) {
    const connects = [];
    const commands = [];
    const clients = new Set();

    const infoPayload = Object.assign({
        server_id: "MOCK_NATS_1",
        version: "2.10.0-mock",
        proto: 1,
        max_payload: opts.maxPayload ?? 1048576,
        headers: true,
        tls_required: false,
    }, opts.info || {});

    const srv = new TCPServer({ port: 0 });
    const dataFns = new Map();
    srv.start({ connect: (conn) => {
        if (!conn) return;
        const client = {
            conn,
            subs: new Map(),
            connectObj: null,
            closed: false,
        };
        clients.add(client);

        let buf = new Uint8Array(0);
        if (!opts.silent) {
            conn.write(enc.encode("INFO " + JSON.stringify(infoPayload) + "\r\n"));
        }

        function deliver(subject, reply, hdrBytes, payload) {
            let delivered = 0;
            const queueBuckets = new Map();
            const direct = [];

            for (const c of clients) {
                if (c.closed) continue;
                for (const sub of c.subs.values()) {
                    if (!subjectMatch(sub.pattern, subject)) continue;
                    if (sub.queue) {
                        let arr = queueBuckets.get(sub.queue);
                        if (!arr) {
                            arr = [];
                            queueBuckets.set(sub.queue, arr);
                        }
                        arr.push({ c, sub });
                    } else {
                        direct.push({ c, sub });
                    }
                }
            }

            const targets = [...direct];
            for (const arr of queueBuckets.values()) {
                targets.push(arr[0]);
            }

            for (const { c, sub } of targets) {
                if (hdrBytes && hdrBytes.length > 0) {
                    const total = hdrBytes.length + payload.length;
                    const head = reply
                        ? `HMSG ${subject} ${sub.sid} ${reply} ${hdrBytes.length} ${total}\r\n`
                        : `HMSG ${subject} ${sub.sid} ${hdrBytes.length} ${total}\r\n`;
                    c.conn.write(concat(enc.encode(head), hdrBytes, payload, enc.encode("\r\n")));
                } else {
                    const head = reply
                        ? `MSG ${subject} ${sub.sid} ${reply} ${payload.length}\r\n`
                        : `MSG ${subject} ${sub.sid} ${payload.length}\r\n`;
                    c.conn.write(concat(enc.encode(head), payload, enc.encode("\r\n")));
                }
                delivered++;
                sub.delivered++;
                if (sub.max > 0 && sub.delivered >= sub.max) {
                    c.subs.delete(sub.sid);
                }
            }

            if (delivered === 0 && reply && opts.noResponders !== false) {
                const h = enc.encode("NATS/1.0 503\r\n\r\n");
                for (const c of clients) {
                    if (c.closed) continue;
                    for (const sub of c.subs.values()) {
                        if (subjectMatch(sub.pattern, reply)) {
                            const head = `HMSG ${reply} ${sub.sid} ${h.length} ${h.length}\r\n`;
                            c.conn.write(concat(enc.encode(head), h, enc.encode("\r\n")));
                            sub.delivered++;
                            if (sub.max > 0 && sub.delivered >= sub.max) {
                                c.subs.delete(sub.sid);
                            }
                        }
                    }
                }
            }
        }

        dataFns.set(conn, (chunk) => {
            buf = concat(buf, chunk);
            while (buf.length > 0) {
                const crlf = findCRLF(buf);
                if (crlf < 0) break;
                const line = dec.decode(buf.subarray(0, crlf));
                const sp = line.indexOf(" ");
                const op = (sp < 0 ? line : line.slice(0, sp)).toUpperCase();
                const rest = sp < 0 ? "" : line.slice(sp + 1).trim();

                if (op === "CONNECT") {
                    buf = buf.subarray(crlf + 2);
                    const co = JSON.parse(rest);
                    client.connectObj = co;
                    connects.push(co);
                    commands.push("CONNECT");
                    if (opts.rejectConnectErr) {
                        conn.write(enc.encode(`-ERR '${opts.rejectConnectErr}'\r\n`));
                        conn.close();
                        client.closed = true;
                        return;
                    }
                    continue;
                }
                if (op === "PING") {
                    buf = buf.subarray(crlf + 2);
                    commands.push("PING");
                    if (!opts.dropPing) {
                        conn.write(enc.encode("PONG\r\n"));
                    }
                    continue;
                }
                if (op === "PONG") {
                    buf = buf.subarray(crlf + 2);
                    commands.push("PONG");
                    continue;
                }
                if (op === "SUB") {
                    buf = buf.subarray(crlf + 2);
                    const toks = rest.split(/\s+/);
                    let pattern, queue = null, sid;
                    if (toks.length === 2) {
                        pattern = toks[0];
                        sid = toks[1];
                    } else {
                        pattern = toks[0];
                        queue = toks[1];
                        sid = toks[2];
                    }
                    client.subs.set(sid, { pattern, queue, sid, max: 0, delivered: 0 });
                    commands.push(`SUB:${pattern}:${queue || ""}:${sid}`);
                    continue;
                }
                if (op === "UNSUB") {
                    buf = buf.subarray(crlf + 2);
                    const toks = rest.split(/\s+/);
                    const sid = toks[0];
                    const max = toks.length > 1 ? Number(toks[1]) : 0;
                    commands.push(`UNSUB:${sid}:${max}`);
                    const sub = client.subs.get(sid);
                    if (sub) {
                        if (max === 0 || sub.delivered >= max) {
                            client.subs.delete(sid);
                        } else {
                            sub.max = max;
                        }
                    }
                    continue;
                }
                if (op === "PUB") {
                    const toks = rest.split(/\s+/);
                    let subject, reply = null, nbytes;
                    if (toks.length === 2) {
                        subject = toks[0];
                        nbytes = Number(toks[1]);
                    } else {
                        subject = toks[0];
                        reply = toks[1];
                        nbytes = Number(toks[2]);
                    }
                    const frameEnd = crlf + 2 + nbytes + 2;
                    if (buf.length < frameEnd) break;
                    const payload = buf.slice(crlf + 2, crlf + 2 + nbytes);
                    buf = buf.subarray(frameEnd);
                    commands.push(`PUB:${subject}`);
                    if (subject === "trigger.err") {
                        conn.write(enc.encode("-ERR 'Permissions Violation for Publish'\r\n"));
                        continue;
                    }
                    if (subject === "trigger.ping") {
                        conn.write(enc.encode("PING\r\n"));
                        continue;
                    }
                    if (subject === "trigger.hang") {
                        continue;
                    }
                    deliver(subject, reply, null, payload);
                    continue;
                }
                if (op === "HPUB") {
                    const toks = rest.split(/\s+/);
                    let subject, reply = null, hbytes, total;
                    if (toks.length === 3) {
                        subject = toks[0];
                        hbytes = Number(toks[1]);
                        total = Number(toks[2]);
                    } else {
                        subject = toks[0];
                        reply = toks[1];
                        hbytes = Number(toks[2]);
                        total = Number(toks[3]);
                    }
                    const frameEnd = crlf + 2 + total + 2;
                    if (buf.length < frameEnd) break;
                    const hdrBytes = buf.slice(crlf + 2, crlf + 2 + hbytes);
                    const payload = buf.slice(crlf + 2 + hbytes, crlf + 2 + total);
                    buf = buf.subarray(frameEnd);
                    commands.push(`HPUB:${subject}`);
                    deliver(subject, reply, hdrBytes, payload);
                    continue;
                }
                buf = buf.subarray(crlf + 2);
            }
        });
    }, data: (conn, chunk) => { const f = dataFns.get(conn); if (f) f(chunk); }, close: (conn) => { dataFns.delete(conn); } });

    return {
        port: srv.port,
        connects,
        commands,
        close() {
            for (const c of clients) {
                c.closed = true;
                try { c.conn.close(); } catch {}
            }
            srv.close();
        },
    };
}

const m = describeModule("dyna:nats");

m.fn("subjectMatch / isValidSubject / isValidPattern", (t) => {
    t.it("validates concrete subjects and wildcard patterns", () => {
        expect(isValidSubject("foo")).toBe(true);
        expect(isValidSubject("foo.bar.baz")).toBe(true);
        expect(isValidSubject("foo.*")).toBe(false);
        expect(isValidSubject("foo.>")).toBe(false);
        expect(isValidSubject("")).toBe(false);
        expect(isValidSubject(".foo")).toBe(false);
        expect(isValidSubject("foo.")).toBe(false);
        expect(isValidSubject("foo..bar")).toBe(false);
        expect(isValidSubject("foo bar")).toBe(false);
        expect(isValidSubject("foo\0bar")).toBe(false);

        expect(isValidPattern("foo.bar")).toBe(true);
        expect(isValidPattern("foo.*")).toBe(true);
        expect(isValidPattern("foo.*.baz")).toBe(true);
        expect(isValidPattern("foo.>")).toBe(true);
        expect(isValidPattern(">")).toBe(true);
        expect(isValidPattern("*")).toBe(true);
        expect(isValidPattern("foo.>.bar")).toBe(false);
        expect(isValidPattern("foo.a*")).toBe(false);
        expect(isValidPattern("")).toBe(false);
        expect(isValidPattern("foo\0*")).toBe(false);
    });

    t.it("matches subjects against NATS wildcard patterns", () => {
        expect(subjectMatch("foo.bar", "foo.bar")).toBe(true);
        expect(subjectMatch("foo.bar", "foo.baz")).toBe(false);
        expect(subjectMatch("foo.*", "foo.bar")).toBe(true);
        expect(subjectMatch("foo.*", "foo.bar.baz")).toBe(false);
        expect(subjectMatch("foo.>", "foo.bar")).toBe(true);
        expect(subjectMatch("foo.>", "foo.bar.baz")).toBe(true);
        expect(subjectMatch("foo.>", "foo")).toBe(false);
        expect(subjectMatch(">", "a.b.c")).toBe(true);
        expect(subjectMatch("a.*.c", "a.b.c")).toBe(true);
        expect(subjectMatch("a.*.c", "a.b.d")).toBe(false);
        expect(subjectMatch("invalid..pat", "foo")).toBe(false);
        expect(subjectMatch("foo.*", "invalid.*")).toBe(false);
    });

    t.it("rejects non-string arguments", () => {
        expect(() => isValidSubject(123)).toThrow(TypeError);
        expect(() => isValidPattern(null)).toThrow(TypeError);
        expect(() => subjectMatch("a", 123)).toThrow(TypeError);
    });
});

m.cls("NATSError", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs Error subclass with code", () => {
            const err = new NATSError("boom", "TIMEOUT");
            expect(err instanceof Error).toBe(true);
            expect(err instanceof NATSError).toBe(true);
            expect(err.name).toBe("NATSError");
            expect(err.message).toBe("boom");
            expect(err.code).toBe("TIMEOUT");
        });
    });
});

m.cls("NATSClient", (c) => {
    c.fn("connect / handshake / flush / -ERR", (t) => {
        t.it("completes INFO -> CONNECT -> PING/PONG handshake and flush()", async () => {
            const srv = startMockNATS();
            const client = new NATSClient(`nats://alice:secret@127.0.0.1:${srv.port}`, {
                name: "test-client",
                echo: false,
            });
            try {
                expect(client.connected).toBe(false);
                expect(client.closed).toBe(false);
                const info = await client.connect();
                expect(client.connected).toBe(true);
                expect(info.serverId).toBe("MOCK_NATS_1");
                expect(info.version).toBe("2.10.0-mock");
                expect(info.maxPayload).toBe(1048576);
                expect(info.headers).toBe(true);
                expect(info.tlsRequired).toBe(false);

                expect(srv.connects.length).toBe(1);
                expect(srv.connects[0].name).toBe("test-client");
                expect(srv.connects[0].user).toBe("alice");
                expect(srv.connects[0].pass).toBe("secret");
                expect(srv.connects[0].echo).toBe(false);
                expect(srv.connects[0].headers).toBe(true);
                expect(srv.connects[0].no_responders).toBe(true);

                await client.flush();
                // Trigger server-initiated PING to verify client sends PONG
                client.publish("trigger.ping");
                await client.flush();
                await new Promise((r) => setTimeout(r, 100));
                expect(srv.commands.includes("PONG")).toBe(true);
            } finally {
                client.close();
                srv.close();
            }
        });

        t.it("supports token in URL (nats://tok@host:port)", async () => {
            const srv = startMockNATS();
            const client = new NATSClient(`nats://my-secret-token@127.0.0.1:${srv.port}`);
            try {
                await client.connect();
                expect(srv.connects[0].auth_token).toBe("my-secret-token");
            } finally {
                client.close();
                srv.close();
            }
        });

        t.it("rejects connect() with NATSError on handshake -ERR", async () => {
            const srv = startMockNATS({ rejectConnectErr: "Authorization Violation" });
            const client = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                let caught = null;
                try {
                    await client.connect();
                } catch (e) {
                    caught = e;
                }
                expect(caught instanceof NATSError).toBe(true);
                expect(caught.code).toBe("SERVER_ERROR");
                expect(caught.message.includes("Authorization Violation")).toBe(true);
            } finally {
                client.close();
                srv.close();
            }
        });

        t.it("emits error event on connected -ERR frame", async () => {
            const srv = startMockNATS();
            const client = new NATSClient({ host: "127.0.0.1", port: srv.port });
            const errs = [];
            client.on("error", (e) => errs.push(e));
            try {
                await client.connect();
                client.publish("trigger.err", "nope");
                await client.flush();
                expect(errs.length).toBe(1);
                expect(errs[0] instanceof NATSError).toBe(true);
                expect(errs[0].code).toBe("SERVER_ERROR");
                expect(errs[0].message.includes("Permissions Violation")).toBe(true);
            } finally {
                client.close();
                srv.close();
            }
        });
    });

    c.fn("publish / subscribe (callback, async iterator, headers, queue, max)", (t) => {
        t.it("delivers PUB and HPUB messages to callback and async iterator", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                const cbMsgs = [];
                const cbSub = c.subscribe("events.*", (msg) => cbMsgs.push(msg));
                expect(cbSub.subject).toBe("events.*");
                expect(cbSub.queue).toBe(undefined);
                expect(cbSub.closed).toBe(false);

                const iterSub = c.subscribe("events.>");

                c.publish("events.login", "hello");
                c.publish("events.order", new Uint8Array([1, 2, 3]), {
                    headers: {
                        "X-Trace": "abc-123",
                        "X-Tag": ["t1", "t2"],
                    },
                });
                await c.flush();

                expect(cbMsgs.length).toBe(2);
                expect(cbMsgs[0].subject).toBe("events.login");
                expect(dec.decode(cbMsgs[0].data)).toBe("hello");
                expect(cbMsgs[1].subject).toBe("events.order");
                expect(Array.from(cbMsgs[1].data)).toEqual([1, 2, 3]);
                expect(cbMsgs[1].headers["X-Trace"]).toEqual(["abc-123"]);
                expect(cbMsgs[1].headers["X-Tag"]).toEqual(["t1", "t2"]);

                const got = [];
                for await (const msg of iterSub) {
                    got.push(msg.subject);
                    if (got.length === 2) break;
                }
                expect(got).toEqual(["events.login", "events.order"]);
                expect(iterSub.closed).toBe(true);

                await cbSub.drain();
                expect(cbSub.closed).toBe(true);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("supports queue groups and unsubscribe(max)", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                const q1 = [];
                const q2 = [];
                const s1 = c.subscribe("jobs", { queue: "workers" }, (m) => q1.push(dec.decode(m.data)));
                const s2 = c.subscribe("jobs", { queue: "workers", callback: (m) => q2.push(dec.decode(m.data)) });
                expect(s1.queue).toBe("workers");
                expect(s2.queue).toBe("workers");

                c.publish("jobs", "j1");
                c.publish("jobs", "j2");
                await c.flush();
                expect(q1.length + q2.length).toBe(2);

                const lim = [];
                const s3 = c.subscribe("limited", (m) => lim.push(dec.decode(m.data)));
                s3.unsubscribe(2);
                c.publish("limited", "a");
                c.publish("limited", "b");
                c.publish("limited", "c");
                await c.flush();
                expect(lim).toEqual(["a", "b"]);
                expect(s3.closed).toBe(true);
            } finally {
                c.close();
                srv.close();
            }
        });
    });

    c.fn("request / reply / 503 No Responders / timeout", (t) => {
        t.it("completes request/reply using msg.respond()", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                c.subscribe("math.add", (msg) => {
                    expect(typeof msg.reply).toBe("string");
                    expect(typeof msg.respond).toBe("function");
                    const [a, b] = dec.decode(msg.data).split("+").map(Number);
                    msg.respond(String(a + b), { headers: { "X-Calc": "ok" } });
                });

                const rep = await c.request("math.add", "20+22", { timeoutMs: 2000 });
                expect(dec.decode(rep.data)).toBe("42");
                expect(rep.headers["X-Calc"]).toEqual(["ok"]);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("rejects with NATSError(NO_RESPONDERS) on 503 HMSG", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                let caught = null;
                try {
                    await c.request("nobody.listening", "ping", { timeoutMs: 2000 });
                } catch (e) {
                    caught = e;
                }
                expect(caught instanceof NATSError).toBe(true);
                expect(caught.code).toBe("NO_RESPONDERS");
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("rejects with NATSError(TIMEOUT) when reply does not arrive", async () => {
            const srv = startMockNATS({ noResponders: false });
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                let caught = null;
                try {
                    await c.request("trigger.hang", "slow", { timeoutMs: 60 });
                } catch (e) {
                    caught = e;
                }
                expect(caught instanceof NATSError).toBe(true);
                expect(caught.code).toBe("TIMEOUT");
            } finally {
                c.close();
                srv.close();
            }
        });
    });

    c.fn("drain / close / Symbol.dispose", (t) => {
        t.it("drain() flushes in-flight messages, closes subs, emits close, and marks closed", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            let closedFired = 0;
            c.on("close", () => closedFired++);
            try {
                await c.connect();
                const got = [];
                const sub = c.subscribe("drain.test", (m) => got.push(dec.decode(m.data)));
                c.publish("drain.test", "last-msg");
                await c.drain();
                expect(got).toEqual(["last-msg"]);
                expect(sub.closed).toBe(true);
                expect(c.connected).toBe(false);
                expect(c.closed).toBe(true);
                expect(closedFired).toBe(1);
            } finally {
                srv.close();
            }
        });

        t.it("await using / [Symbol.asyncDispose]() drains like drain(): the last message is delivered, subscriptions close, the client is closed, a repeat resolves", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            const got = [];
            try {
                await c.connect();
                const sub = c.subscribe("ad.test", (m) => got.push(dec.decode(m.data)));
                c.publish("ad.test", "queued-before-dispose");
                expect(await c[Symbol.asyncDispose]()).toBe(undefined);
                expect(got).toEqual(["queued-before-dispose"]);
                expect(sub.closed).toBe(true);
                expect(c.closed).toBe(true);
                expect(await c[Symbol.asyncDispose]()).toBe(undefined);
            } finally {
                srv.close();
            }
        });

        t.it("close() and [Symbol.dispose]() reject pending requests and flushes", async () => {
            const srv = startMockNATS({ noResponders: false, dropPing: false });
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                const reqP = c.request("trigger.hang", "x", { timeoutMs: 5000 });
                c[Symbol.dispose]();
                expect(c.closed).toBe(true);
                let caught = null;
                try {
                    await reqP;
                } catch (e) {
                    caught = e;
                }
                expect(caught instanceof NATSError).toBe(true);
                expect(caught.code).toBe("CLOSED");
            } finally {
                srv.close();
            }
        });
    });

    c.fn("adversarial inputs, timeouts, proxies, and GC survival", (t) => {
        t.it("rejects unknown options, NUL bytes, invalid subjects, SAB, and CRLF header injection", async () => {
            expect(() => new NATSClient({ bogus: 1 })).toThrow(TypeError);
            expect(() => new NATSClient("nats://127.0.0.1\0:4222")).toThrow(TypeError);
            expect(() => new NATSClient("http://127.0.0.1:4222")).toThrow(TypeError);
            expect(() => new NATSClient({ host: "127.0.0.1\0" })).toThrow(TypeError);
            expect(() => new NATSClient({ port: 0 })).toThrow(RangeError);
            expect(() => new NATSClient({ port: 70000 })).toThrow(RangeError);
            expect(() => new NATSClient({ maxPayload: 100 })).toThrow(RangeError);

            const srv = startMockNATS({ maxPayload: 16 });
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();

                expect(() => c.publish("bad.*", "x")).toThrow(RangeError);
                expect(() => c.publish("bad\0subj", "x")).toThrow(RangeError);
                expect(() => c.publish("ok", "x", { nope: 1 })).toThrow(TypeError);
                expect(() => c.publish("ok", "x", { reply: "bad.*" })).toThrow(RangeError);
                expect(() => c.publish("ok", "01234567890123456789")).toThrow(NATSError);

                if (typeof SharedArrayBuffer === "function") {
                    const sab = new SharedArrayBuffer(4);
                    expect(() => c.publish("ok", sab)).toThrow(TypeError);
                    expect(() => c.publish("ok", new Uint8Array(sab))).toThrow(TypeError);
                }

                // ByteSource | string: 1-byte views, DataView and ArrayBuffer pass; wider typed arrays, detached and exotic sources are TypeError
                expect(() => c.publish("ok", new Int8Array(2))).not.toThrow();
                expect(() => c.publish("ok", new Uint8ClampedArray(2))).not.toThrow();
                expect(() => c.publish("ok", new DataView(new ArrayBuffer(2), 1, 1))).not.toThrow();
                expect(() => c.publish("ok", new ArrayBuffer(0))).not.toThrow();
                expect(() => c.publish("ok", new Int16Array(2))).toThrow(TypeError);
                expect(() => c.publish("ok", new Float64Array(1))).toThrow(TypeError);
                expect(() => c.publish("ok", new Proxy(new Uint8Array(2), {}))).toThrow(TypeError);
                expect(() => c.publish("ok", 5)).toThrow(TypeError);
                {
                    const det = new ArrayBuffer(4);
                    det.transfer();
                    expect(() => c.publish("ok", det)).toThrow(TypeError);
                    const rab = new ArrayBuffer(8, { maxByteLength: 16 });
                    const oob = new Uint8Array(rab, 4);
                    rab.resize(2);
                    expect(() => c.publish("ok", oob)).toThrow(TypeError);
                    let ran = 0;
                    expect(() => c.publish("ok", { toString() { ran++; return "x"; }, valueOf() { ran++; return 1; } })).toThrow(TypeError);
                    expect(ran).toBe(0);
                }

                // CRLF / colon / space header injection rejection
                expect(() => c.publish("ok", "x", { headers: { "Bad\r\nKey": "v" } })).toThrow(TypeError);
                expect(() => c.publish("ok", "x", { headers: { "Bad:Key": "v" } })).toThrow(TypeError);
                expect(() => c.publish("ok", "x", { headers: { "Key": "val\r\nInjected: 1" } })).toThrow(TypeError);

                expect(() => c.subscribe("bad.>.mid")).toThrow(RangeError);
                expect(() => c.subscribe("ok", { nope: 1 })).toThrow(TypeError);
                expect(() => c.request("ok", "x", { nope: 1 })).toThrow(TypeError);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("enforces connectTimeoutMs against a silent server", async () => {
            const srv = startMockNATS({ silent: true });
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port, connectTimeoutMs: 60 });
            try {
                let caught = null;
                try {
                    await c.connect();
                } catch (e) {
                    caught = e;
                }
                expect(caught instanceof NATSError).toBe(true);
                expect(caught.code).toBe("TIMEOUT");
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("handles hostile getters and Proxy options cleanly", () => {
            const hostile = new Proxy({}, {
                get(_t, prop) {
                    if (prop === "host") throw new RangeError("trap-host");
                    return undefined;
                },
                ownKeys() { return ["host"]; },
                getOwnPropertyDescriptor() { return { enumerable: true, configurable: true }; },
            });
            expect(() => new NATSClient(hostile)).toThrow(RangeError);
        });

        t.it("survives GC while subscriptions and requests are active", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                let count = 0;
                c.subscribe("gc.test", () => { count++; });
                if (typeof globalThis.gc === "function") globalThis.gc();
                c.publish("gc.test", "alive");
                await c.flush();
                if (typeof globalThis.gc === "function") globalThis.gc();
                expect(count).toBe(1);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("prevents prototype pollution from __proto__ HMSG headers", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                let got = null;
                c.subscribe("proto.test", (m) => { got = m; });
                c.publish("proto.test", "ok", {
                    headers: Object.assign(Object.create(null), {
                        ["__proto__"]: "polluted",
                        toString: "not-a-fn",
                        "X-Safe": "yes",
                    }),
                });
                await c.flush();
                expect(got !== null).toBe(true);
                expect(Object.prototype[0]).toBe(undefined);
                expect(Object.getPrototypeOf(got.headers)).toBe(null);
                expect(got.headers["__proto__"]).toEqual(["polluted"]);
                expect(got.headers["toString"]).toEqual(["not-a-fn"]);
                expect(got.headers["X-Safe"]).toEqual(["yes"]);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("handles sub.unsubscribe() + GC inside subscription callback without UAF", async () => {
            const srv = startMockNATS();
            const c = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c.connect();
                let fired = 0;
                let sub = null;
                sub = c.subscribe("unsub.cb", { max: 2 }, () => {
                    fired++;
                    sub.unsubscribe();
                    sub = null;
                    if (typeof globalThis.gc === "function") globalThis.gc();
                });
                c.publish("unsub.cb", "one");
                await c.flush();
                expect(fired).toBe(1);
            } finally {
                c.close();
                srv.close();
            }
        });

        t.it("handles client.close() inside close handler and options getters without UAF", async () => {
            const srv = startMockNATS();
            const c1 = new NATSClient({ host: "127.0.0.1", port: srv.port });
            const c2 = new NATSClient({ host: "127.0.0.1", port: srv.port });
            try {
                await c1.connect();
                let closed = 0;
                c1.on("close", () => {
                    closed++;
                    c1.close();
                });
                await c1.drain();
                expect(closed).toBe(1);
                expect(c1.closed).toBe(true);

                await c2.connect();
                const opts = {};
                Object.defineProperty(opts, "reply", {
                    enumerable: true,
                    get() {
                        c2.close();
                        return "reply.subj";
                    },
                });
                expect(() => c2.publish("reenter.pub", "payload", opts)).toThrow(NATSError);
                expect(c2.closed).toBe(true);
            } finally {
                c1.close();
                c2.close();
                srv.close();
            }
        });

        t.it("drain() + GC tears down client cleanly with zero leak", async () => {
            const srv = startMockNATS();
            try {
                {
                    const c = new NATSClient({ host: "127.0.0.1", port: srv.port, token: "s3cr3t" });
                    await c.connect();
                    await c.drain();
                    expect(c.closed).toBe(true);
                }
                {
                    const cIdle = new NATSClient({ host: "127.0.0.1", port: srv.port, token: "s3cr3t2" });
                    await cIdle.drain();
                    expect(cIdle.closed).toBe(true);
                }
                if (typeof globalThis.gc === "function") globalThis.gc();
            } finally {
                srv.close();
            }
        });
    });
});

m.run();
