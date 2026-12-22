// covers: contract dyna:mqtt.* -- MQTT 3.1.1/5.0 client spec: CONNECT/CONNACK, QoS 0/1/2 publish/receive, SUB/UNSUB, PING, DISCONNECT, LWT, topic matching, errors, options, traps, GC
import { describeModule, expect } from "dyna:test";
import { MQTTClient, MQTTError, topicMatch, isValidTopic, isValidFilter } from "dyna:mqtt";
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

function u16be(v) {
    return new Uint8Array([(v >>> 8) & 0xff, v & 0xff]);
}

function encodeVbi(v) {
    const out = [];
    let x = v >>> 0;
    do {
        let b = x & 0x7f;
        x >>>= 7;
        if (x > 0) b |= 0x80;
        out.push(b);
    } while (x > 0);
    return new Uint8Array(out);
}

function decodeVbi(buf, off) {
    let val = 0;
    let shift = 0;
    for (let i = 0; i < 4; i++) {
        if (off + i >= buf.length) return null;
        const b = buf[off + i];
        val |= (b & 0x7f) << shift;
        if ((b & 0x80) === 0) return { val, len: i + 1 };
        shift += 7;
    }
    throw new Error("bad vbi");
}

function encodeUtf8(s) {
    const b = typeof s === "string" ? enc.encode(s) : s;
    return concat(u16be(b.length), b);
}

function makePacket(type, flags, body) {
    const b = body || new Uint8Array(0);
    return concat(new Uint8Array([((type & 0x0f) << 4) | (flags & 0x0f)]), encodeVbi(b.length), b);
}

function readU16(buf, pos) {
    return (buf[pos] << 8) | buf[pos + 1];
}

function readStr(buf, pos) {
    const len = readU16(buf, pos);
    const s = dec.decode(buf.subarray(pos + 2, pos + 2 + len));
    return { val: s, next: pos + 2 + len };
}

function readBin(buf, pos) {
    const len = readU16(buf, pos);
    const v = buf.slice(pos + 2, pos + 2 + len);
    return { val: v, next: pos + 2 + len };
}

function parseConnect(body) {
    let pos = 0;
    const proto = readStr(body, pos);
    pos = proto.next;
    const version = body[pos++];
    const flags = body[pos++];
    const keepAlive = readU16(body, pos);
    pos += 2;
    if (version === 5) {
        const plen = decodeVbi(body, pos);
        pos += plen.len + plen.val;
    }
    const cid = readStr(body, pos);
    pos = cid.next;
    let will = null;
    if (flags & 0x04) {
        if (version === 5) {
            const wplen = decodeVbi(body, pos);
            pos += wplen.len + wplen.val;
        }
        const wt = readStr(body, pos);
        pos = wt.next;
        const wp = readBin(body, pos);
        pos = wp.next;
        will = {
            topic: wt.val,
            payload: dec.decode(wp.val),
            qos: (flags >> 3) & 3,
            retain: !!(flags & 0x20),
        };
    }
    let username = null;
    if (flags & 0x80) {
        const u = readStr(body, pos);
        pos = u.next;
        username = u.val;
    }
    let password = null;
    if (flags & 0x40) {
        const p = readBin(body, pos);
        pos = p.next;
        password = dec.decode(p.val);
    }
    return {
        proto: proto.val,
        version,
        clean: !!(flags & 0x02),
        keepAlive,
        clientId: cid.val,
        will,
        username,
        password,
    };
}

function parsePublish(flags, body, version) {
    const dup = !!(flags & 0x08);
    const qos = (flags >> 1) & 3;
    const retain = !!(flags & 0x01);
    let pos = 0;
    const t = readStr(body, pos);
    pos = t.next;
    let packetId = 0;
    if (qos > 0) {
        packetId = readU16(body, pos);
        pos += 2;
    }
    let responseTopic = undefined;
    let contentType = undefined;
    let messageExpiry = undefined;
    if (version === 5) {
        const plen = decodeVbi(body, pos);
        pos += plen.len;
        const endProps = pos + plen.val;
        while (pos < endProps) {
            const id = body[pos++];
            if (id === 0x02) {
                messageExpiry =
                    ((body[pos] << 24) | (body[pos + 1] << 16) | (body[pos + 2] << 8) | body[pos + 3]) >>> 0;
                pos += 4;
            } else if (id === 0x03) {
                const ct = readStr(body, pos);
                contentType = ct.val;
                pos = ct.next;
            } else if (id === 0x08) {
                const rt = readStr(body, pos);
                responseTopic = rt.val;
                pos = rt.next;
            } else {
                break;
            }
        }
    }
    const payload = body.slice(pos);
    return { dup, qos, retain, topic: t.val, packetId, responseTopic, contentType, messageExpiry, payload };
}

function encodeBrokerPublish({ topic, payload, qos = 0, retain = false, dup = false, packetId = 0, version = 5, responseTopic, contentType }) {
    const flags = ((dup ? 1 : 0) << 3) | ((qos & 3) << 1) | (retain ? 1 : 0);
    const parts = [encodeUtf8(topic)];
    if (qos > 0) parts.push(u16be(packetId));
    if (version === 5) {
        const props = [];
        if (responseTopic) props.push(new Uint8Array([0x08]), encodeUtf8(responseTopic));
        if (contentType) props.push(new Uint8Array([0x03]), encodeUtf8(contentType));
        const pbuf = concat(...props);
        parts.push(encodeVbi(pbuf.length), pbuf);
    }
    parts.push(typeof payload === "string" ? enc.encode(payload) : payload);
    return makePacket(3, flags, concat(...parts));
}

function startMockBroker(opts = {}) {
    const connects = [];
    const publishes = [];
    const subscribes = [];
    const unsubscribes = [];
    const acks = [];
    const pings = [];
    const disconnects = [];
    const conns = [];

    const srv = new TCPServer({ port: 0 });
    const dataFns = new Map();
    srv.start({ connect: (conn) => {
        if (!conn) return;
        conns.push(conn);
        let buf = new Uint8Array(0);
        let version = 5;

        dataFns.set(conn, (chunk) => {
            buf = concat(buf, chunk);
            while (buf.length >= 2) {
                const hdr = buf[0];
                const type = hdr >>> 4;
                const flags = hdr & 0x0f;
                const vbi = decodeVbi(buf, 1);
                if (!vbi) break;
                const total = 1 + vbi.len + vbi.val;
                if (buf.length < total) break;
                const body = buf.subarray(1 + vbi.len, total);
                buf = buf.slice(total);

                if (type === 1) {
                    const c = parseConnect(body);
                    version = c.version;
                    connects.push(c);
                    if (opts.silent) continue;
                    const sp = opts.sessionPresent ? 1 : 0;
                    const rc = opts.connackCode ?? 0;
                    const caBody = version === 5 ? new Uint8Array([sp, rc, 0]) : new Uint8Array([sp, rc]);
                    conn.write(makePacket(2, 0, caBody));
                } else if (type === 3) {
                    const p = parsePublish(flags, body, version);
                    publishes.push(p);
                    if (opts.holdPub) continue;
                    if (p.qos === 1) {
                        const rc = opts.pubackCode ?? 0;
                        const ab = version === 5 && rc !== 0 ? concat(u16be(p.packetId), new Uint8Array([rc])) : u16be(p.packetId);
                        conn.write(makePacket(4, 0, ab));
                    } else if (p.qos === 2) {
                        conn.write(makePacket(5, 0, u16be(p.packetId)));
                    }
                } else if (type === 4) {
                    acks.push({ type: "PUBACK", packetId: readU16(body, 0) });
                } else if (type === 5) {
                    const pid = readU16(body, 0);
                    acks.push({ type: "PUBREC", packetId: pid });
                    if (opts.autoPubrel !== false) {
                        conn.write(makePacket(6, 2, u16be(pid)));
                    }
                } else if (type === 6) {
                    const pid = readU16(body, 0);
                    acks.push({ type: "PUBREL", packetId: pid });
                    conn.write(makePacket(7, 0, u16be(pid)));
                } else if (type === 7) {
                    acks.push({ type: "PUBCOMP", packetId: readU16(body, 0) });
                } else if (type === 8) {
                    let pos = 0;
                    const pid = readU16(body, pos);
                    pos += 2;
                    if (version === 5) {
                        const plen = decodeVbi(body, pos);
                        pos += plen.len + plen.val;
                    }
                    const items = [];
                    const codes = [];
                    while (pos < body.length) {
                        const f = readStr(body, pos);
                        pos = f.next;
                        const q = body[pos++];
                        items.push({ filter: f.val, qos: q & 3 });
                        codes.push(opts.subackCode ?? (q & 3));
                    }
                    subscribes.push({ packetId: pid, items });
                    const sb = version === 5
                        ? concat(u16be(pid), new Uint8Array([0]), new Uint8Array(codes))
                        : concat(u16be(pid), new Uint8Array(codes));
                    conn.write(makePacket(9, 0, sb));
                } else if (type === 10) {
                    let pos = 0;
                    const pid = readU16(body, pos);
                    pos += 2;
                    if (version === 5) {
                        const plen = decodeVbi(body, pos);
                        pos += plen.len + plen.val;
                    }
                    const filters = [];
                    while (pos < body.length) {
                        const f = readStr(body, pos);
                        pos = f.next;
                        filters.push(f.val);
                    }
                    unsubscribes.push({ packetId: pid, filters });
                    const ub = version === 5
                        ? concat(u16be(pid), new Uint8Array([0]), new Uint8Array(filters.length))
                        : u16be(pid);
                    conn.write(makePacket(11, 0, ub));
                } else if (type === 12) {
                    pings.push(Date.now());
                    conn.write(makePacket(13, 0, new Uint8Array(0)));
                } else if (type === 14) {
                    disconnects.push({ reasonCode: body.length > 0 ? body[0] : 0 });
                }
            }
        });
    }, data: (conn, chunk) => { const f = dataFns.get(conn); if (f) f(chunk); }, close: (conn) => { dataFns.delete(conn); } });

    return {
        srv,
        port: srv.port,
        connects,
        publishes,
        subscribes,
        unsubscribes,
        acks,
        pings,
        disconnects,
        sendToClient(idx, pkt) {
            conns[idx].write(pkt);
        },
        close() {
            for (const c of conns) {
                try { c.close(); } catch {}
            }
            srv.close();
        },
    };
}

function delay(ms) {
    return new Promise((r) => setTimeout(r, ms));
}

const m = describeModule("dyna:mqtt");

m.fn("pure topic helpers", (t) => {
    t.test("isValidTopic validates MQTT topic names", () => {
        expect(isValidTopic("sensors/temp")).toBe(true);
        expect(isValidTopic("/")).toBe(true);
        expect(isValidTopic("$SYS/broker/uptime")).toBe(true);
        expect(isValidTopic("")).toBe(false);
        expect(isValidTopic("a/+/b")).toBe(false);
        expect(isValidTopic("a/#")).toBe(false);
        expect(isValidTopic("a\0b")).toBe(false);
        expect(() => isValidTopic(123)).toThrow(TypeError);
    });

    t.test("isValidFilter validates MQTT topic filters", () => {
        expect(isValidFilter("#")).toBe(true);
        expect(isValidFilter("+")).toBe(true);
        expect(isValidFilter("a/+/c/#")).toBe(true);
        expect(isValidFilter("/+")).toBe(true);
        expect(isValidFilter("+/+")).toBe(true);
        expect(isValidFilter("")).toBe(false);
        expect(isValidFilter("a#")).toBe(false);
        expect(isValidFilter("#/a")).toBe(false);
        expect(isValidFilter("a+")).toBe(false);
        expect(isValidFilter("a/+b")).toBe(false);
        expect(isValidFilter("a\0b")).toBe(false);
        expect(() => isValidFilter(null)).toThrow(TypeError);
    });

    t.test("topicMatch implements MQTT section 4.7 including $SYS exclusion", () => {
        expect(topicMatch("sport/tennis/player1/#", "sport/tennis/player1")).toBe(true);
        expect(topicMatch("sport/tennis/player1/#", "sport/tennis/player1/ranking")).toBe(true);
        expect(topicMatch("sport/tennis/player1/#", "sport/tennis/player1/score/wimbledon")).toBe(true);
        expect(topicMatch("sport/+/player1", "sport/tennis/player1")).toBe(true);
        expect(topicMatch("sport/+/player1", "sport/tennis/player2")).toBe(false);
        expect(topicMatch("+", "/finance")).toBe(false);
        expect(topicMatch("+/+", "/finance")).toBe(true);
        expect(topicMatch("/+", "/finance")).toBe(true);
        // $ topics must not match leading # or +
        expect(topicMatch("#", "$SYS/broker/load")).toBe(false);
        expect(topicMatch("+/monitor/Clients", "$SYS/monitor/Clients")).toBe(false);
        expect(topicMatch("$SYS/#", "$SYS/broker/load")).toBe(true);
        expect(topicMatch("$SYS/monitor/+", "$SYS/monitor/Clients")).toBe(true);
        expect(topicMatch("invalid#filter", "a")).toBe(false);
        expect(topicMatch("#", "invalid+topic")).toBe(false);
    });
});

m.fn("CONNECT, CONNACK, auth, LWT", (t) => {
    t.test("MQTT 5.0 connect with credentials and LWT", async () => {
        const b = startMockBroker({ sessionPresent: true });
        try {
            const c = new MQTTClient(`mqtt://alice:s%40cret@127.0.0.1:${b.port}`, {
                clientId: "cli-v5",
                clean: false,
                keepAlive: 30,
                will: { topic: "status/cli-v5", payload: "offline", qos: 1, retain: true },
            });
            expect(c.connected).toBe(false);
            expect(c.clientId).toBe("cli-v5");
            expect(c.protocolVersion).toBe(5);

            const ack = await c.connect();
            expect(ack.sessionPresent).toBe(true);
            expect(ack.reasonCode).toBe(0);
            expect(c.connected).toBe(true);

            expect(b.connects.length).toBe(1);
            expect(b.connects[0].proto).toBe("MQTT");
            expect(b.connects[0].version).toBe(5);
            expect(b.connects[0].clientId).toBe("cli-v5");
            expect(b.connects[0].username).toBe("alice");
            expect(b.connects[0].password).toBe("s@cret");
            expect(b.connects[0].clean).toBe(false);
            expect(b.connects[0].keepAlive).toBe(30);
            expect(b.connects[0].will).toEqual({
                topic: "status/cli-v5",
                payload: "offline",
                qos: 1,
                retain: true,
            });

            await c.disconnect(0x04);
            expect(c.connected).toBe(false);
            await delay(20);
            expect(b.disconnects.length).toBe(1);
            expect(b.disconnects[0].reasonCode).toBe(0x04);
            c.close();
            expect(c.closed).toBe(true);
        } finally {
            b.close();
        }
    });

    t.test("await using / [Symbol.asyncDispose]() sends DISCONNECT before closing, and a repeat resolves", async () => {
        const b = startMockBroker();
        try {
            const c = new MQTTClient({ host: "127.0.0.1", port: b.port, protocolVersion: 4, clientId: "cli-ad" });
            await c.connect();
            expect(await c[Symbol.asyncDispose]()).toBe(undefined);
            expect(c.closed).toBe(true);
            await new Promise((r) => setTimeout(r, 50));
            expect(b.disconnects.length).toBe(1);
            expect(await c[Symbol.asyncDispose]()).toBe(undefined);
        } finally {
            b.close();
        }
    });

    t.test("MQTT 3.1.1 connect and CONNACK rejection", async () => {
        const b = startMockBroker();
        try {
            const c = new MQTTClient({
                host: "127.0.0.1",
                port: b.port,
                protocolVersion: 4,
                clientId: "cli-311",
                username: "bob",
                password: new Uint8Array([112, 119]),
            });
            expect(c.protocolVersion).toBe(4);
            const ack = await c.connect();
            expect(ack.reasonCode).toBe(0);
            expect(b.connects[0].version).toBe(4);
            expect(b.connects[0].username).toBe("bob");
            expect(b.connects[0].password).toBe("pw");
            await c.disconnect();
            c.close();
        } finally {
            b.close();
        }

        const b2 = startMockBroker({ connackCode: 0x86 });
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b2.port}`);
            let caught = null;
            try {
                await c.connect();
            } catch (e) {
                caught = e;
            }
            expect(caught instanceof MQTTError).toBe(true);
            expect(caught.code).toBe("CONNACK");
            expect(caught.reasonCode).toBe(0x86);
            c.close();
        } finally {
            b2.close();
        }
    });
});

m.fn("publish, subscribe, unsubscribe, incoming messages, ping", (t) => {
    t.test("publish QoS 0, QoS 1, QoS 2 and MQTT 5.0 properties", async () => {
        const b = startMockBroker();
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`);
            await c.connect();

            await c.publish("t/q0", "hello");
            await c.publish("t/q1", new Uint8Array([1, 2, 3]), {
                qos: 1,
                retain: true,
                responseTopic: "resp/q1",
                contentType: "application/octet-stream",
                messageExpiry: 60,
            });
            await c.publish("t/q2", new Uint8Array([9, 8]).buffer, { qos: 2 });

            await delay(20);
            expect(b.publishes.length).toBe(3);
            expect(b.publishes[0].topic).toBe("t/q0");
            expect(b.publishes[0].qos).toBe(0);
            expect(dec.decode(b.publishes[0].payload)).toBe("hello");

            expect(b.publishes[1].topic).toBe("t/q1");
            expect(b.publishes[1].qos).toBe(1);
            expect(b.publishes[1].retain).toBe(true);
            expect(b.publishes[1].responseTopic).toBe("resp/q1");
            expect(b.publishes[1].contentType).toBe("application/octet-stream");
            expect(b.publishes[1].messageExpiry).toBe(60);
            expect(Array.from(b.publishes[1].payload)).toEqual([1, 2, 3]);

            expect(b.publishes[2].topic).toBe("t/q2");
            expect(b.publishes[2].qos).toBe(2);
            expect(Array.from(b.publishes[2].payload)).toEqual([9, 8]);
            // Broker must have received PUBREL for QoS 2
            expect(b.acks.some((a) => a.type === "PUBREL" && a.packetId === b.publishes[2].packetId)).toBe(true);

            await c.disconnect();
            c.close();
        } finally {
            b.close();
        }
    });

    t.test("subscribe, unsubscribe, incoming QoS 0/1/2 messages, and ping", async () => {
        const b = startMockBroker();
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`);
            const msgs = [];
            const handler = (msg) => msgs.push(msg);
            expect(c.on("message", handler)).toBe(c);

            await c.connect();
            const codes = await c.subscribe(["sensors/+", "alerts/#"], { qos: 2 });
            expect(codes).toEqual([2, 2]);
            expect(b.subscribes[0].items.length).toBe(2);

            // Broker pushes QoS 0, QoS 1, and QoS 2 (with duplicate redelivery)
            b.sendToClient(0, encodeBrokerPublish({
                topic: "sensors/temp",
                payload: "22.5",
                qos: 0,
                responseTopic: "reply/temp",
                contentType: "text/plain",
            }));
            b.sendToClient(0, encodeBrokerPublish({
                topic: "alerts/fire",
                payload: "hot",
                qos: 1,
                retain: true,
                packetId: 41,
            }));
            b.sendToClient(0, encodeBrokerPublish({
                topic: "alerts/exact",
                payload: "once",
                qos: 2,
                packetId: 42,
            }));
            // Duplicate QoS 2 before PUBREL should not double-dispatch
            b.sendToClient(0, encodeBrokerPublish({
                topic: "alerts/exact",
                payload: "once",
                qos: 2,
                dup: true,
                packetId: 42,
            }));

            await delay(40);
            expect(msgs.length).toBe(3);
            expect(msgs[0].topic).toBe("sensors/temp");
            expect(dec.decode(msgs[0].payload)).toBe("22.5");
            expect(msgs[0].qos).toBe(0);
            expect(msgs[0].responseTopic).toBe("reply/temp");
            expect(msgs[0].contentType).toBe("text/plain");

            expect(msgs[1].topic).toBe("alerts/fire");
            expect(msgs[1].qos).toBe(1);
            expect(msgs[1].retain).toBe(true);
            expect(msgs[1].packetId).toBe(41);

            expect(msgs[2].topic).toBe("alerts/exact");
            expect(msgs[2].qos).toBe(2);
            expect(msgs[2].packetId).toBe(42);

            // Verify client sent PUBACK(41), PUBREC(42), and PUBCOMP(42)
            expect(b.acks.some((a) => a.type === "PUBACK" && a.packetId === 41)).toBe(true);
            expect(b.acks.some((a) => a.type === "PUBREC" && a.packetId === 42)).toBe(true);
            expect(b.acks.some((a) => a.type === "PUBCOMP" && a.packetId === 42)).toBe(true);

            // Test off()
            expect(c.off("message", handler)).toBe(c);
            b.sendToClient(0, encodeBrokerPublish({ topic: "sensors/temp", payload: "ignored", qos: 0 }));
            await delay(20);
            expect(msgs.length).toBe(3);

            // Ping
            await c.ping();
            expect(b.pings.length).toBe(1);

            // Unsubscribe
            await c.unsubscribe("sensors/+");
            expect(b.unsubscribes[0].filters).toEqual(["sensors/+"]);

            await c.disconnect();
            c.close();
        } finally {
            b.close();
        }
    });

    t.test("close() and Symbol.dispose reject pending promises", async () => {
        const b = startMockBroker({ holdPub: true });
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`);
            await c.connect();
            const p = c.publish("hold/topic", "x", { qos: 1 });
            c[Symbol.dispose]();
            expect(c.closed).toBe(true);
            let caught = null;
            try {
                await p;
            } catch (e) {
                caught = e;
            }
            expect(caught instanceof MQTTError).toBe(true);
            expect(caught.code).toBe("CLOSED");
        } finally {
            b.close();
        }
    });
});

m.fn("adversarial inputs, timeouts, and GC", (t) => {
    t.test("strict options, NUL bytes, SharedArrayBuffer, invalid topics/filters", async () => {
        // Unknown option keys
        expect(() => new MQTTClient({ unknownKey: 1 })).toThrow(TypeError);
        expect(() => new MQTTClient({ will: { topic: "a", badOpt: true } })).toThrow(TypeError);

        // NUL bytes
        expect(() => new MQTTClient("mqtt://127.0.0.1\0:1883")).toThrow(TypeError);
        expect(() => new MQTTClient({ host: "127.0.0.1\0" })).toThrow(TypeError);
        expect(() => new MQTTClient({ clientId: "bad\0id" })).toThrow(TypeError);
        expect(() => new MQTTClient({ username: "bad\0user" })).toThrow(TypeError);

        // Invalid ranges
        expect(() => new MQTTClient({ port: 0 })).toThrow(RangeError);
        expect(() => new MQTTClient({ port: 70000 })).toThrow(RangeError);
        expect(() => new MQTTClient({ protocolVersion: 3 })).toThrow(RangeError);
        expect(() => new MQTTClient({ protocolVersion: 4, password: "pw" })).toThrow(TypeError);
        expect(() => new MQTTClient({ will: { topic: "a/#" } })).toThrow(TypeError);

        // SharedArrayBuffer rejection
        const sab = new SharedArrayBuffer(8);
        const sabView = new Uint8Array(sab);
        expect(() => new MQTTClient({ password: sab })).toThrow(TypeError);
        expect(() => new MQTTClient({ password: sabView })).toThrow(TypeError);
        expect(() => new MQTTClient({ will: { topic: "w", payload: sab } })).toThrow(TypeError);

        const c = new MQTTClient({ host: "127.0.0.1", port: 1883 });
        try {
            expect(() => c.publish("a/+", "x")).toThrow(TypeError);
            expect(() => c.publish("a/b", sab)).toThrow(TypeError);
            expect(() => c.publish("a/b", sabView)).toThrow(TypeError);
            expect(() => c.publish("a/b", "x", { bogus: 1 })).toThrow(TypeError);
            expect(() => c.publish("a/b", "x", { qos: 0, dup: true })).toThrow(TypeError);
            expect(() => c.subscribe("a#")).toThrow(TypeError);
            expect(() => c.subscribe("a/b", { bogus: 1 })).toThrow(TypeError);
            expect(() => c.unsubscribe("bad#filter")).toThrow(TypeError);
            expect(() => c.on("bogus", () => {})).toThrow(TypeError);
        } finally {
            c.close();
        }
    });

    t.test("connectTimeoutMs rejects against silent broker", async () => {
        const b = startMockBroker({ silent: true });
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`, { connectTimeoutMs: 60 });
            let caught = null;
            try {
                await c.connect();
            } catch (e) {
                caught = e;
            }
            expect(caught instanceof MQTTError).toBe(true);
            expect(caught.code).toBe("TIMEOUT");
            c.close();
        } finally {
            b.close();
        }
    });

    t.test("hostile getters and Proxy options throw cleanly", () => {
        const hostile = {};
        Object.defineProperty(hostile, "host", {
            enumerable: true,
            get() { throw new RangeError("boom-getter"); },
        });
        expect(() => new MQTTClient(hostile)).toThrow(RangeError);

        const proxy = new Proxy({}, {
            ownKeys() { return ["host"]; },
            getOwnPropertyDescriptor() { return { enumerable: true, configurable: true }; },
            get() { throw new TypeError("boom-proxy"); },
        });
        expect(() => new MQTTClient(proxy)).toThrow(TypeError);
    });

    t.test("GC survival while async connect/publish is in flight", async () => {
        const b = startMockBroker();
        try {
            const p = (async () => {
                const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`);
                await c.connect();
                await c.publish("gc/test", "alive", { qos: 1 });
                await c.disconnect();
                c.close();
                return "ok";
            })();
            if (typeof globalThis.gc === "function") globalThis.gc();
            expect(await p).toBe("ok");
            expect(b.publishes.length).toBe(1);
            expect(b.publishes[0].topic).toBe("gc/test");
        } finally {
            b.close();
        }
    });

    t.test("handles client.close() inside publish options getter without UAF", async () => {
        const b = startMockBroker();
        try {
            const c = new MQTTClient(`mqtt://127.0.0.1:${b.port}`);
            await c.connect();
            const opts = {};
            Object.defineProperty(opts, "qos", {
                enumerable: true,
                get() {
                    c.close();
                    return 1;
                },
            });
            let caught = null;
            try {
                await c.publish("reenter/pub", "payload", opts);
            } catch (e) {
                caught = e;
            }
            expect(caught instanceof MQTTError).toBe(true);
            expect(caught.code).toBe("NOT_CONNECTED");
            expect(c.closed).toBe(true);
        } finally {
            b.close();
        }
    });
});

m.run();
