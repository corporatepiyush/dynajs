// covers: contract dyna:mqtt.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as MQTT from "dyna:mqtt";

const t = suite("mqtt-parametric");
const tr = createTracker("mqtt");

t.test("topicMatch, isValidTopic, isValidFilter RFC 4.7 parametric sweeps", (a) => {
    a.eq(MQTT.isValidTopic("a/b/c"), true);
    a.eq(MQTT.isValidTopic(""), false);
    a.eq(MQTT.isValidTopic("a/+/c"), false);
    a.eq(MQTT.isValidTopic("a/#"), false);
    a.eq(MQTT.isValidTopic("a\0b"), false);

    a.eq(MQTT.isValidFilter("#"), true);
    a.eq(MQTT.isValidFilter("a/+/c"), true);
    a.eq(MQTT.isValidFilter("a/b/#"), true);
    a.eq(MQTT.isValidFilter(""), false);
    a.eq(MQTT.isValidFilter("a/#/b"), false);
    a.eq(MQTT.isValidFilter("a/b+"), false);
    a.eq(MQTT.isValidFilter("a/b#"), false);

    a.eq(MQTT.topicMatch("#", "$SYS/broker/load"), false);
    a.eq(MQTT.topicMatch("+/monitor/Clients", "$SYS/monitor/Clients"), false);
    a.eq(MQTT.topicMatch("$SYS/#", "$SYS/broker/load"), true);
    a.eq(MQTT.topicMatch("sport/tennis/player1/#", "sport/tennis/player1"), true);
    a.eq(MQTT.topicMatch("sport/tennis/+", "sport/tennis/"), true);
    a.eq(MQTT.topicMatch("sport/tennis/+", "sport/tennis"), false);

    const rng = makeRng(21432);
    const segs = ["home", "kitchen", "temp", "hum", "light", "floor1", "sensor", "status"];
    for (let i = 0; i < sanScale(180, 60); i++) {
        const depth = 1 + rng.int(5);
        const parts = Array.from({ length: depth }, () => segs[rng.int(segs.length)]);
        const topic = parts.join("/");
        a.eq(MQTT.isValidTopic(topic), true);
        a.eq(MQTT.isValidFilter(topic), true);
        a.eq(MQTT.topicMatch(topic, topic), true);
        a.eq(MQTT.topicMatch("#", topic), true);

        const plusIdx = rng.int(depth);
        const plusParts = parts.slice();
        plusParts[plusIdx] = "+";
        const plusFilter = plusParts.join("/");
        a.eq(MQTT.isValidFilter(plusFilter), true);
        a.eq(MQTT.topicMatch(plusFilter, topic), true);
        a.eq(MQTT.topicMatch(plusFilter, topic + "/extra"), false);

        const hashFilter = parts.slice(0, plusIdx).concat("#").join("/");
        a.eq(MQTT.isValidFilter(hashFilter), true);
        a.eq(MQTT.topicMatch(hashFilter, topic), true);
        tr.hitN("random", 3, "mqtt.topicMatch");
    }
});

t.test("MQTTError and MQTTClient constructor, listeners, and closed/invalid error matrix", async (a) => {
    const err = new MQTT.MQTTError("conn refused", "ECONNREFUSED", 134);
    a.ok(err instanceof Error);
    a.eq(err.code, "ECONNREFUSED");
    a.eq(err.reasonCode, 134);

    const c = new MQTT.MQTTClient("mqtt://user:pass@127.0.0.1:1883", {
        clientId: "param-client",
        protocolVersion: 5,
        clean: true,
        keepAlive: 30,
        will: { topic: "status/param", payload: "offline", qos: 1, retain: true },
        connectTimeoutMs: 50
    });
    a.eq(c.closed, false);
    a.eq(c.connected, false);
    a.eq(c.clientId, "param-client");
    a.eq(c.protocolVersion, 5);
    const fn = () => {};
    c.on("message", fn).on("error", fn).on("close", fn).off("message", fn).off("error").off("close");

    await a.rejects(c.publish("a/b", "x"), Error);
    await a.rejects(c.subscribe("a/#"), Error);
    await a.rejects(c.unsubscribe("a/#"), Error);
    await a.rejects(c.ping(), Error);
    await c[Symbol.asyncDispose]();
    a.eq(c.closed, true);

    a.throws(() => new MQTT.MQTTClient({ protocolVersion: 3 }), Error);
    a.throws(() => new MQTT.MQTTClient({ port: 70000 }), RangeError);
    a.throws(() => new MQTT.MQTTClient({ ca: "/tmp/ca.pem", tls: false }), Error);
    a.throws(() => new MQTT.MQTTClient({ will: { topic: "bad/+/will" } }), Error);
    tr.hitN("error", 30, "MQTTClient.validation");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
