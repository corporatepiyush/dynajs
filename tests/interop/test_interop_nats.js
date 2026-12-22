// covers: integration dyna:nats.NATSClient -- real NATS 2.x wire interop
import { NATSClient, NATSError } from "dyna:nats";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live NATS interop";

const t = suite("interop_nats");
let nc = null;
const dec = new TextDecoder();

function natsOpts(extra = {}) {
    return {
        host: sys.getEnv("DYNA_INTEROP_NATS_HOST") || "127.0.0.1",
        port: Number(sys.getEnv("DYNA_INTEROP_NATS_PORT") || "14222"),
        name: "dyna-interop",
        connectTimeoutMs: 5000,
        ...extra,
    };
}

function makePatternBytes(len, seed = 53) {
    const buf = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        buf[i] = (i * 43 + seed + (i >> 8)) & 0xff;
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
    return `${prefix}.${sys.pid()}.${Math.floor(Math.random() * 1e6)}`;
}

t.before(async () => {
    if (!LIVE) return;
    nc = new NATSClient(natsOpts());
    await nc.connect();
});

t.after(() => {
    if (nc && !nc.closed) nc.close();
});

t.test("pub/sub, multi-value headers, and * / > wildcards", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = uniq("dyna.interop");
    const subStar = nc.subscribe(`${prefix}.*`, { maxPendingBytes: 1024 * 1024 });
    const subGt = nc.subscribe(`${prefix}.deep.>`, { maxPendingBytes: 1024 * 1024 });
    await nc.flush();

    nc.publish(`${prefix}.a`, "hello-nats", {
        headers: {
            "X-Dyna": "1",
            "X-Multi": ["one", "two", "three"],
        },
    });
    nc.publish(`${prefix}.b`, "second-msg");
    nc.publish(`${prefix}.deep.x.y`, "deep-msg-1");
    nc.publish(`${prefix}.deep.z`, "deep-msg-2");
    await nc.flush();

    const { value: m1 } = await subStar.next();
    a.eq(m1.subject, `${prefix}.a`);
    a.eq(dec.decode(m1.data), "hello-nats");
    a.eq(m1.headers["X-Dyna"][0], "1");
    a.eq(m1.headers["X-Multi"].length, 3);
    a.eq(m1.headers["X-Multi"][0], "one");
    a.eq(m1.headers["X-Multi"][2], "three");

    const { value: m2 } = await subStar.next();
    a.eq(m2.subject, `${prefix}.b`);
    a.eq(dec.decode(m2.data), "second-msg");

    const { value: d1 } = await subGt.next();
    a.eq(d1.subject, `${prefix}.deep.x.y`);
    a.eq(dec.decode(d1.data), "deep-msg-1");

    const { value: d2 } = await subGt.next();
    a.eq(d2.subject, `${prefix}.deep.z`);
    a.eq(dec.decode(d2.data), "deep-msg-2");

    subStar.unsubscribe();
    subGt.unsubscribe();
});

t.test("request/reply round-trip and 503 No Responders", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subj = uniq("dyna.rpc");
    const sub = nc.subscribe(subj);
    await nc.flush();

    const responder = (async () => {
        const { value: req } = await sub.next();
        nc.publish(req.reply, `echo:${dec.decode(req.data)}`);
        await nc.flush();
    })();

    const rep = await nc.request(subj, "ping", { timeoutMs: 5000 });
    await responder;
    a.eq(dec.decode(rep.data), "echo:ping");
    sub.unsubscribe();

    // 503 No Responders when no subscriber listens on subject
    const nobody = uniq("dyna.nobody");
    let noRespErr = null;
    try {
        await nc.request(nobody, "hello?", { timeoutMs: 3000 });
    } catch (e) {
        noRespErr = e;
    }
    a.ok(noRespErr !== null, "request to unsubscribed subject rejects");
    a.ok(
        noRespErr instanceof NATSError ||
        String(noRespErr.code || "").includes("NO_RESPONDERS") ||
        String(noRespErr.message).includes("503") ||
        String(noRespErr.message).toLowerCase().includes("no responder"),
        `expected 503 No Responders error, got: ${noRespErr && noRespErr.message}`
    );
});

t.test("queue groups: 2 subscribers share 40 messages with exactly-once delivery", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subj = uniq("dyna.queue");
    const seen1 = [];
    const seen2 = [];
    let total = 0;
    let doneResolve = null;
    const allDone = new Promise((res, rej) => {
        doneResolve = res;
        setTimeout(() => rej(new Error(`queue group timeout: got ${total}/40`)), 5000);
    });

    const sub1 = nc.subscribe(subj, { queue: "workers" }, (msg) => {
        seen1.push(Number(dec.decode(msg.data)));
        if (++total === 40 && doneResolve) doneResolve();
    });
    const sub2 = nc.subscribe(subj, { queue: "workers" }, (msg) => {
        seen2.push(Number(dec.decode(msg.data)));
        if (++total === 40 && doneResolve) doneResolve();
    });
    await nc.flush();

    for (let i = 0; i < 40; i++) {
        nc.publish(subj, String(i));
    }
    await nc.flush();
    await allDone;

    sub1.unsubscribe();
    sub2.unsubscribe();

    a.eq(seen1.length + seen2.length, 40, "all 40 messages delivered");
    a.ok(seen1.length > 0 && seen2.length > 0, `both queue members received work (${seen1.length}, ${seen2.length})`);
    const all = new Set([...seen1, ...seen2]);
    a.eq(all.size, 40, "no duplicate deliveries across queue group");
});

t.test("max auto-unsubscribe and sub.drain()", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subjMax = uniq("dyna.max");
    const subMax = nc.subscribe(subjMax, { max: 3 });
    await nc.flush();

    for (let i = 0; i < 6; i++) {
        nc.publish(subjMax, `m-${i}`);
    }
    await nc.flush();

    const gotMax = [];
    for await (const msg of subMax) {
        gotMax.push(dec.decode(msg.data));
    }
    a.eq(gotMax.length, 3, "max:3 auto-unsubscribed after 3 messages");
    a.eq(gotMax[0], "m-0");
    a.eq(gotMax[2], "m-2");

    // sub.drain() delivers in-flight messages then closes
    const subjDrain = uniq("dyna.drain");
    const drained = [];
    const subDrain = nc.subscribe(subjDrain, (msg) => {
        drained.push(dec.decode(msg.data));
    });
    await nc.flush();

    for (let i = 0; i < 10; i++) {
        nc.publish(subjDrain, `d-${i}`);
    }
    await subDrain.drain();
    a.eq(drained.length, 10, "sub.drain() delivered all 10 in-flight messages");
    a.ok(subDrain.closed, "sub.closed is true after drain()");
});

t.test("large payload round-trip: 256 KiB and 512 KiB", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subj = uniq("dyna.large");
    const sub = nc.subscribe(subj, { maxPendingBytes: 4 * 1024 * 1024 });
    await nc.flush();

    const p256 = makePatternBytes(256 * 1024, 7);
    const p512 = makePatternBytes(512 * 1024, 19);

    nc.publish(subj, p256);
    nc.publish(subj, p512);
    await nc.flush();

    const { value: m1 } = await sub.next();
    a.ok(bytesEqual(m1.data, p256), "256 KiB payload matches");

    const { value: m2 } = await sub.next();
    a.ok(bytesEqual(m2.data, p512), "512 KiB payload matches");

    sub.unsubscribe();
});

t.test("500-message rapid burst coalescing (flush_soon)", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subj = uniq("dyna.burst500");
    const sub = nc.subscribe(subj, { maxPendingBytes: 4 * 1024 * 1024 });
    await nc.flush();

    for (let i = 0; i < 500; i++) {
        nc.publish(subj, `burst-${i}`);
    }
    await nc.flush();

    let count = 0;
    while (count < 500) {
        const { value: msg, done } = await sub.next();
        if (done) break;
        a.eq(dec.decode(msg.data), `burst-${count}`, `burst order at ${count}`);
        count++;
    }
    a.eq(count, 500, "received all 500 burst messages in order");
    sub.unsubscribe();
});

t.test("maxPendingBytes slow-consumer / backpressure behavior", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const subj = uniq("dyna.backpressure");
    const pub = new NATSClient(natsOpts({ name: "dyna-bp-pub" }));
    const subClient = new NATSClient(natsOpts({ name: "dyna-bp-sub" }));
    try {
        await pub.connect();
        await subClient.connect();

        let slowErr = null;
        subClient.on("error", (err) => {
            slowErr = err;
        });

        const sub = subClient.subscribe(subj, { maxPendingBytes: 8192 });
        await subClient.flush();

        // Publish 40 KiB of messages before reading from sub
        const chunk = makePatternBytes(1024, 3);
        for (let i = 0; i < 40; i++) {
            pub.publish(subj, chunk);
        }
        await pub.flush();

        // Give the server/client a brief moment to hit the 8 KiB queue water mark
        await new Promise((r) => setTimeout(r, 150));

        // Now drain the subscription; expect either full delivery via recv-pause backpressure
        // or a clean NATSError slow-consumer rejection once maxPendingBytes is exceeded.
        let received = 0;
        const deadline = Date.now() + 5000;
        try {
            while (received < 40 && Date.now() < deadline) {
                const nextP = sub.next();
                const res = await Promise.race([
                    nextP,
                    new Promise((r) => setTimeout(() => r({ timeout: true }), 1000)),
                ]);
                if (res.timeout || res.done) break;
                a.eq(res.value.data.length, 1024, `bp msg ${received} intact`);
                received++;
            }
        } catch (err) {
            slowErr = err;
        }
        a.ok(
            received === 40 || (slowErr !== null && String(slowErr.message).toLowerCase().includes("slow consumer")),
            `backpressure delivered all 40 (${received}) or signaled slow consumer (${slowErr})`
        );
        sub.unsubscribe();
    } finally {
        pub.close();
        subClient.close();
    }
});

await t.run();
