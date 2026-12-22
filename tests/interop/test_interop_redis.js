// covers: integration dyna:redis.Redis -- real Redis 7 RESP3 wire interop
import { Redis } from "dyna:redis";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live Redis interop";

const t = suite("interop_redis");
let client = null;

function redisOpts(extra = {}) {
    return {
        host: sys.getEnv("DYNA_INTEROP_REDIS_HOST") || "127.0.0.1",
        port: Number(sys.getEnv("DYNA_INTEROP_REDIS_PORT") || "16379"),
        connectTimeoutMs: 5000,
        commandTimeoutMs: 10000,
        ...extra,
    };
}

function makePatternBytes(len, seed = 41) {
    const buf = new Uint8Array(len);
    for (let i = 0; i < len; i++) {
        buf[i] = (i * 37 + seed + (i >> 8)) & 0xff;
    }
    // Inject NUL, CR, LF, 0xFF explicitly
    if (len >= 8) {
        buf[0] = 0x00;
        buf[1] = 0x0d;
        buf[2] = 0x0a;
        buf[3] = 0xff;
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
    return `${prefix}:${sys.pid()}:${Math.floor(Math.random() * 1e6)}`;
}

t.before(async () => {
    if (!LIVE) return;
    client = new Redis(redisOpts());
});

t.after(() => {
    if (client && !client.closed) client.close();
});

t.test("PING and RESP3 handshake", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const pong = await client.command("PING", "dyna-interop");
    a.eq(pong, "dyna-interop");
    a.ok(client.ready, "client ready after handshake");
    a.ok(client.protocol === 3 || client.protocol === 2, "negotiated RESP protocol");
});

t.test("strings, hashes, lists, and binary values", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = uniq("dyna:interop");
    try {
        a.eq(await client.command("SET", `${prefix}:k`, "hello-redis"), "OK");
        a.eq(await client.command("GET", `${prefix}:k`), "hello-redis");
        a.eq(await client.command("INCR", `${prefix}:cnt`), 1);
        a.eq(await client.command("INCRBY", `${prefix}:cnt`, 41), 42);

        await client.command("HSET", `${prefix}:h`, "a", "1", "b", "2");
        a.eq(await client.command("HGET", `${prefix}:h`, "b"), "2");

        await client.command("RPUSH", `${prefix}:list`, "x", "y", "z");
        const items = await client.command("LRANGE", `${prefix}:list`, 0, -1);
        a.eq(items.length, 3);
        a.eq(items[0], "x");
        a.eq(items[2], "z");

        const binClient = new Redis(redisOpts({ binary: true }));
        try {
            const payload = new Uint8Array([0, 1, 2, 127, 128, 254, 255]);
            await binClient.command("SET", `${prefix}:bin`, payload);
            const got = await binClient.command("GET", `${prefix}:bin`);
            a.ok(got instanceof Uint8Array, "binary mode returns Uint8Array");
            a.ok(bytesEqual(got, payload), "small binary payload matches");
        } finally {
            binClient.close();
        }
    } finally {
        await client.command("DEL", `${prefix}:k`, `${prefix}:cnt`, `${prefix}:h`, `${prefix}:list`, `${prefix}:bin`).catch(() => {});
    }
});

t.test("pipeline and pub/sub (channels + PSUBSCRIBE patterns) across two clients", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = uniq("dyna:pipe");
    const replies = await client.pipeline([
        ["SET", `${prefix}:1`, "one"],
        ["SET", `${prefix}:2`, "two"],
        ["MGET", `${prefix}:1`, `${prefix}:2`],
        ["DEL", `${prefix}:1`, `${prefix}:2`],
    ]);
    a.eq(replies.length, 4);
    a.eq(replies[0], "OK");
    a.eq(replies[1], "OK");
    a.eq(replies[2][0], "one");
    a.eq(replies[2][1], "two");
    a.eq(replies[3], 2);

    const chan = `${prefix}:chan`;
    const patBase = `${prefix}:pat`;
    const sub = new Redis(redisOpts());
    try {
        const events = [];
        let wake = null;
        const onEvent = (ev) => {
            events.push(ev);
            if (wake) {
                const w = wake;
                wake = null;
                w();
            }
        };
        sub.on("message", (msg) => onEvent({ kind: "message", raw: msg }));
        sub.on("push", (msg) => {
            if (Array.isArray(msg) && (msg[0] === "message" || msg[0] === "pmessage")) {
                onEvent({ kind: msg[0], raw: msg });
            }
        });

        async function waitForCount(n, timeoutMs = 5000) {
            const deadline = Date.now() + timeoutMs;
            while (events.length < n) {
                const rem = deadline - Date.now();
                if (rem <= 0) throw new Error(`pubsub timeout (got ${events.length}/${n})`);
                await new Promise((res) => {
                    const tmr = setTimeout(res, Math.min(rem, 200));
                    wake = () => {
                        clearTimeout(tmr);
                        res();
                    };
                });
            }
        }

        await sub.command("SUBSCRIBE", chan);
        await client.command("PUBLISH", chan, "ping-pubsub");
        await waitForCount(1);
        const firstText = JSON.stringify(events[0].raw);
        a.ok(firstText.includes("ping-pubsub"), "channel subscriber received published payload");

        await sub.command("PSUBSCRIBE", `${patBase}:*`);
        await client.command("PUBLISH", `${patBase}:alpha`, "pattern-payload-1");
        await client.command("PUBLISH", `${patBase}:beta`, "pattern-payload-2");
        await waitForCount(3);
        const allText = JSON.stringify(events);
        a.ok(allText.includes("pattern-payload-1"), "PSUBSCRIBE received alpha");
        a.ok(allText.includes("pattern-payload-2"), "PSUBSCRIBE received beta");

        await sub.command("UNSUBSCRIBE", chan);
        await sub.command("PUNSUBSCRIBE", `${patBase}:*`);
    } finally {
        sub.close();
    }
});

t.test("Streams: XADD, XRANGE, and XREAD", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const stream = uniq("dyna:stream");
    try {
        const id1 = await client.command("XADD", stream, "*", "evt", "login", "uid", "101");
        const id2 = await client.command("XADD", stream, "*", "evt", "click", "uid", "102");
        a.ok(typeof id1 === "string" && id1.includes("-"), "XADD returned stream ID 1");
        a.ok(typeof id2 === "string" && id2.includes("-"), "XADD returned stream ID 2");

        const range = await client.command("XRANGE", stream, "-", "+");
        a.eq(range.length, 2, "XRANGE returned 2 entries");
        a.eq(range[0][0], id1);
        a.eq(range[1][0], id2);

        const read = await client.command("XREAD", "COUNT", 10, "STREAMS", stream, "0-0");
        const serialized = JSON.stringify(read);
        a.ok(serialized.includes(id1) && serialized.includes("login"), "XREAD contains first entry");
        a.ok(serialized.includes(id2) && serialized.includes("click"), "XREAD contains second entry");
    } finally {
        await client.command("DEL", stream).catch(() => {});
    }
});

t.test("MULTI/EXEC transaction and WATCH abort", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const k1 = uniq("dyna:tx:a");
    const k2 = uniq("dyna:tx:b");
    const other = new Redis(redisOpts());
    try {
        a.eq(await client.command("MULTI"), "OK");
        a.eq(await client.command("SET", k1, "10"), "QUEUED");
        a.eq(await client.command("INCRBY", k1, 5), "QUEUED");
        const execRes = await client.command("EXEC");
        a.ok(Array.isArray(execRes), "EXEC returned array");
        a.eq(execRes[0], "OK");
        a.eq(execRes[1], 15);

        // WATCH abort when another client mutates the watched key
        await client.command("SET", k2, "initial");
        a.eq(await client.command("WATCH", k2), "OK");
        await other.command("SET", k2, "concurrent-write");

        a.eq(await client.command("MULTI"), "OK");
        a.eq(await client.command("SET", k2, "should-abort"), "QUEUED");
        const aborted = await client.command("EXEC");
        a.eq(aborted, null, "WATCHed MULTI/EXEC aborts with null");
        a.eq(await client.command("GET", k2), "concurrent-write");
    } finally {
        other.close();
        await client.command("DEL", k1, k2).catch(() => {});
    }
});

t.test("Lua EVAL and SCRIPT LOAD + EVALSHA", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const key = uniq("dyna:lua");
    try {
        const script = "local v = tonumber(redis.call('GET', KEYS[1]) or '0') + tonumber(ARGV[1]); redis.call('SET', KEYS[1], v); return v";
        const r1 = await client.command("EVAL", script, 1, key, "17");
        a.eq(r1, 17);

        const sha = await client.command("SCRIPT", "LOAD", script);
        a.ok(typeof sha === "string" && sha.length === 40, "SCRIPT LOAD returned 40-char SHA1");

        const r2 = await client.command("EVALSHA", sha, 1, key, "25");
        a.eq(r2, 42);
    } finally {
        await client.command("DEL", key).catch(() => {});
    }
});

t.test("500-command pipeline burst", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = uniq("dyna:burst500");
    const cmds = [];
    for (let i = 0; i < 250; i++) {
        cmds.push(["SET", `${prefix}:${i}`, `val-${i}`]);
    }
    for (let i = 0; i < 250; i++) {
        cmds.push(["GET", `${prefix}:${i}`]);
    }
    try {
        const res = await client.pipeline(cmds);
        a.eq(res.length, 500);
        a.eq(res[0], "OK");
        a.eq(res[249], "OK");
        a.eq(res[250], "val-0");
        a.eq(res[499], "val-249");
    } finally {
        const delArgs = [];
        for (let i = 0; i < 250; i++) delArgs.push(`${prefix}:${i}`);
        await client.command("DEL", ...delArgs).catch(() => {});
    }
});

t.test("SCAN cursor iteration", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const prefix = uniq("dyna:scan");
    const keys = [];
    const setCmds = [];
    for (let i = 0; i < 50; i++) {
        const k = `${prefix}:${i}`;
        keys.push(k);
        setCmds.push(["SET", k, String(i)]);
    }
    try {
        await client.pipeline(setCmds);
        const found = new Set();
        let cursor = "0";
        let iters = 0;
        do {
            const reply = await client.command("SCAN", cursor, "MATCH", `${prefix}:*`, "COUNT", 10);
            cursor = String(reply[0]);
            for (const k of reply[1]) found.add(k);
            iters++;
            if (iters > 200) throw new Error("SCAN did not terminate");
        } while (cursor !== "0");

        a.eq(found.size, 50, "SCAN discovered all 50 keys");
        for (const k of keys) {
            a.ok(found.has(k), `missing key ${k}`);
        }
    } finally {
        await client.command("DEL", ...keys).catch(() => {});
    }
});

t.test("binary-safe 256 KiB and 1 MiB value round-trip", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const k256 = uniq("dyna:big256k");
    const k1m = uniq("dyna:big1m");
    const binClient = new Redis(redisOpts({ binary: true }));
    try {
        const p256 = makePatternBytes(256 * 1024, 5);
        const p1m = makePatternBytes(1024 * 1024, 13);

        await binClient.command("SET", k256, p256);
        const g256 = await binClient.command("GET", k256);
        a.ok(bytesEqual(g256, p256), "256 KiB binary value round-trip matches");

        await binClient.command("SET", k1m, p1m);
        const g1m = await binClient.command("GET", k1m);
        a.ok(bytesEqual(g1m, p1m), "1 MiB binary value round-trip matches");
    } finally {
        await binClient.command("DEL", k256, k1m).catch(() => {});
        binClient.close();
    }
});

t.test("error recovery (WRONGTYPE) keeps connection healthy", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    const key = uniq("dyna:wrongtype");
    try {
        await client.command("SET", key, "a-string");
        let err = null;
        try {
            await client.command("LPUSH", key, "item");
        } catch (e) {
            err = e;
        }
        a.ok(err !== null, "WRONGTYPE rejects");
        a.ok(String(err.message).includes("WRONGTYPE"), "error message contains WRONGTYPE");

        // Same connection remains healthy
        a.eq(await client.command("GET", key), "a-string");
        a.eq(await client.command("PING"), "PONG");
    } finally {
        await client.command("DEL", key).catch(() => {});
    }
});

await t.run();
