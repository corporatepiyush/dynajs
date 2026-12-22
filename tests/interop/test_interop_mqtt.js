// covers: integration dyna:mqtt.MQTTClient -- real Mosquitto 2.x MQTT 5.0 wire interop
import { MQTTClient } from "dyna:mqtt";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live MQTT interop";

const t = suite("interop_mqtt");
let mc = null;
const dec = new TextDecoder();

function mqttOpts(extra = {}) {
    return {
        host: sys.getEnv("DYNA_INTEROP_MQTT_HOST") || "127.0.0.1",
        port: Number(sys.getEnv("DYNA_INTEROP_MQTT_PORT") || "11883"),
        clientId: `dyna-interop-${sys.pid()}-${Math.floor(Math.random() * 1e6)}`,
        protocolVersion: 5,
        clean: true,
        connectTimeoutMs: 5000,
        ...extra,
    };
}

function makePatternBytes(len, seed = 67) {
    const buf = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        buf[i] = (i * 59 + seed + (i >> 8)) & 0xff;
    }
    return buf;
}

function bytesEqual(a, b) {
    if (!(a instanceof Uint8Array) || !(b instanceof Uint8Array)) return false;
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (a[i] !== b[i]) return false;
    }
    return true;
}

function uniq(prefix) {
    return `${prefix}/${sys.pid()}/${Math.floor(Math.random() * 1e6)}`;
}

t.before(async () => {
    if (!LIVE) return;
    mc = new MQTTClient(mqttOpts({ protocolVersion: 5 }));
    const ack = await mc.connect();
    if (ack.reasonCode !== 0) throw new Error(`CONNACK reasonCode=${ack.reasonCode}`);
});

t.after(async () => {
    if (mc && !mc.closed) {
        try { await mc.disconnect(); } catch (_) {}
    }
});

async function runQosAndWildcardTest(a, client, protoLabel) {
    const base = uniq(`dyna/qos/${protoLabel}`);
    const got = [];
    let waitResolve = null;
    const handler = (msg) => {
        if (!msg.topic.startsWith(base)) return;
        got.push({ topic: msg.topic, text: dec.decode(msg.payload), qos: msg.qos });
        if (got.length >= 4 && waitResolve) {
            const r = waitResolve;
            waitResolve = null;
            r();
        }
    };
    client.on("message", handler);
    try {
        await client.subscribe([`${base}/+/leaf`, `${base}/deep/#`], { qos: 2 });
        const allGot = new Promise((res, rej) => {
            waitResolve = res;
            setTimeout(() => rej(new Error(`${protoLabel} timed out (got ${got.length}/4)`)), 5000);
        });

        await client.publish(`${base}/q0/leaf`, "msg-qos0", { qos: 0 });
        await client.publish(`${base}/q1/leaf`, "msg-qos1", { qos: 1 });
        await client.publish(`${base}/q2/leaf`, "msg-qos2", { qos: 2 });
        await client.publish(`${base}/deep/a/b/c`, "msg-multi-wildcard", { qos: 1 });
        await allGot;

        a.eq(got.length, 4, `${protoLabel}: received 4 messages`);
        const byTopic = Object.fromEntries(got.map((g) => [g.topic, g]));
        a.eq(byTopic[`${base}/q0/leaf`].text, "msg-qos0");
        a.eq(byTopic[`${base}/q1/leaf`].text, "msg-qos1");
        a.eq(byTopic[`${base}/q2/leaf`].text, "msg-qos2");
        a.eq(byTopic[`${base}/deep/a/b/c`].text, "msg-multi-wildcard");
        await client.unsubscribe([`${base}/+/leaf`, `${base}/deep/#`]);
    } finally {
        client.off("message", handler);
    }
}

t.test("MQTT 5.0 QoS 0/1/2 and +/# wildcard publish/subscribe round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    a.eq(mc.protocolVersion, 5);
    await runQosAndWildcardTest(a, mc, "v5");
});

t.test("MQTT 3.1.1 (protocolVersion: 4) QoS 0/1/2 and +/# wildcard round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const c4 = new MQTTClient(mqttOpts({ protocolVersion: 4 }));
    try {
        const ack = await c4.connect();
        a.eq(ack.reasonCode, 0, "MQTT 3.1.1 CONNACK accepted");
        a.eq(c4.protocolVersion, 4);
        await runQosAndWildcardTest(a, c4, "v311");
        await c4.ping();
    } finally {
        if (!c4.closed) {
            try { await c4.disconnect(); } catch (_) { c4.close(); }
        }
    }
});

t.test("retained message delivered to fresh subscriber, then cleared", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const topic = uniq("dyna/retain");
    const sentinelTopic = uniq("dyna/retain/sentinel");
    const sub1 = new MQTTClient(mqttOpts());
    const sub2 = new MQTTClient(mqttOpts());
    try {
        await mc.publish(topic, "retained-state-v1", { qos: 1, retain: true });

        await sub1.connect();
        const retainedMsg = await new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("retained message timeout")), 5000);
            sub1.on("message", (msg) => {
                if (msg.topic === topic) {
                    clearTimeout(timer);
                    resolve(msg);
                }
            });
            sub1.subscribe(topic, { qos: 1 }).catch(reject);
        });
        a.eq(dec.decode(retainedMsg.payload), "retained-state-v1");
        a.eq(retainedMsg.retain, true, "retained flag set on delivery");

        // Clear retained message with empty retained payload
        await mc.publish(topic, "", { qos: 1, retain: true });

        await sub2.connect();
        let sawCleared = false;
        const sentinelGot = new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("sentinel timeout")), 5000);
            sub2.on("message", (msg) => {
                if (msg.topic === topic) sawCleared = true;
                if (msg.topic === sentinelTopic) {
                    clearTimeout(timer);
                    resolve();
                }
            });
        });
        await sub2.subscribe([topic, sentinelTopic], { qos: 1 });
        await mc.publish(sentinelTopic, "done", { qos: 1 });
        await sentinelGot;
        a.eq(sawCleared, false, "cleared retained message is not delivered to fresh subscriber");
    } finally {
        await mc.publish(topic, "", { qos: 1, retain: true }).catch(() => {});
        if (!sub1.closed) { try { await sub1.disconnect(); } catch (_) { sub1.close(); } }
        if (!sub2.closed) { try { await sub2.disconnect(); } catch (_) { sub2.close(); } }
    }
});

t.test("Last Will & Testament (LWT) delivered on abrupt close()", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const willTopic = uniq("dyna/lwt");
    const watcher = new MQTTClient(mqttOpts());
    const mortal = new MQTTClient(mqttOpts({
        will: {
            topic: willTopic,
            payload: "client-a-dropped",
            qos: 1,
            retain: false,
        },
    }));
    try {
        await watcher.connect();
        const lwtReceived = new Promise((resolve, reject) => {
            const timer = setTimeout(() => reject(new Error("LWT timeout")), 5000);
            watcher.on("message", (msg) => {
                if (msg.topic === willTopic) {
                    clearTimeout(timer);
                    resolve(msg);
                }
            });
        });
        await watcher.subscribe(willTopic, { qos: 1 });

        const ack = await mortal.connect();
        a.eq(ack.reasonCode, 0);
        // Abrupt TCP close without sending MQTT DISCONNECT
        mortal.close();

        const msg = await lwtReceived;
        a.eq(msg.topic, willTopic);
        a.eq(dec.decode(msg.payload), "client-a-dropped");
    } finally {
        if (!mortal.closed) mortal.close();
        if (!watcher.closed) { try { await watcher.disconnect(); } catch (_) { watcher.close(); } }
    }
});

t.test("keepalive ping(), 256 KiB QoS 1 payload, and 100-message rapid burst", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    await mc.ping();

    // 256 KiB QoS 1 payload round-trip
    const bigTopic = uniq("dyna/big256k");
    const bigPayload = makePatternBytes(256 * 1024, 19);
    const bigReceived = new Promise((resolve, reject) => {
        const timer = setTimeout(() => reject(new Error("256 KiB MQTT timeout")), 10000);
        const h = (msg) => {
            if (msg.topic === bigTopic) {
                clearTimeout(timer);
                mc.off("message", h);
                resolve(msg);
            }
        };
        mc.on("message", h);
    });
    await mc.subscribe(bigTopic, { qos: 1 });
    await mc.publish(bigTopic, bigPayload, { qos: 1 });
    const gotBig = await bigReceived;
    a.ok(bytesEqual(gotBig.payload, bigPayload), "256 KiB QoS 1 payload matches byte-for-byte");
    await mc.unsubscribe(bigTopic);

    // 100-message rapid burst coalescing
    const burstTopic = uniq("dyna/burst100");
    const seen = new Set();
    let burstDone = null;
    const allBurst = new Promise((resolve, reject) => {
        burstDone = resolve;
        setTimeout(() => reject(new Error(`burst timeout: got ${seen.size}/100`)), 10000);
    });
    const burstHandler = (msg) => {
        if (msg.topic === burstTopic) {
            seen.add(dec.decode(msg.payload));
            if (seen.size === 100 && burstDone) {
                const r = burstDone;
                burstDone = null;
                r();
            }
        }
    };
    mc.on("message", burstHandler);
    try {
        await mc.subscribe(burstTopic, { qos: 1 });
        const pubs = [];
        for (let i = 0; i < 100; i++) {
            pubs.push(mc.publish(burstTopic, `b-${i}`, { qos: 1 }));
        }
        await Promise.all(pubs);
        await allBurst;
        a.eq(seen.size, 100, "all 100 burst messages received");
        for (let i = 0; i < 100; i++) {
            a.ok(seen.has(`b-${i}`), `missing burst msg b-${i}`);
        }
    } finally {
        mc.off("message", burstHandler);
        await mc.unsubscribe(burstTopic).catch(() => {});
    }
});

await t.run();
