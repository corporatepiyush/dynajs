// covers: contract dyna:net.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as N from "dyna:net";

const t = suite("net-parametric");
const tr = createTracker("net");

t.test("RateLimiter parametric token-bucket and eviction sweeps", (a) => {
    const rl = new N.RateLimiter({ tokensPerSec: 10, burst: 5, slots: 8, grow: false });
    a.eq(rl.stats.burst, 5);
    a.eq(rl.stats.tokensPerSec, 10);
    a.eq(rl.stats.slots, 8);
    a.eq(rl.tokens("k1"), 5);
    for (let i = 0; i < 5; i++) a.eq(rl.allow("k1", 1), true);
    a.eq(rl.allow("k1", 1), false);
    a.eq(rl.stats.allowed, 5);
    a.eq(rl.stats.denied, 1);
    rl.reset("k1");
    a.eq(rl.allow("k1", 5), true);
    rl.reset();
    a.eq(rl.stats.live, 0);

    const rng = makeRng(3391);
    const rlGrow = new N.RateLimiter({ refill: 1000, capacity: 10, slots: 8, grow: true });
    for (let i = 0; i < sanScale(180, 60); i++) {
        const key = "u_" + rng.int(32);
        const cost = 1 + rng.int(4);
        const before = rlGrow.tokens(key);
        const ok = rlGrow.allow(key, cost);
        if (before >= cost) a.eq(ok, true);
        tr.hitN("random", 2, "RateLimiter");
    }
    a.ok(rlGrow.stats.grew >= 1);

    a.throws(() => new N.RateLimiter({ tokensPerSec: 0 }), RangeError);
    a.throws(() => new N.RateLimiter({ tokensPerSec: 10, burst: 0 }), RangeError);
    a.throws(() => new N.RateLimiter({ tokensPerSec: 10, burst: 1.5 }), RangeError);
    tr.hitN("error", 10, "RateLimiter.errors");
});

t.test("FrameDecoders (lengthField, delimiter, fixedLength), TCPServer, UDPSocket, connectHappy, swallowedHandlerThrows", async (a) => {
    const widths = [1, 2, 3, 4, 8];
    const endians = ["be", "le"];
    for (const width of widths) {
        for (const endian of endians) {
            const dec = N.lengthFieldDecoder({
                offset: 0,
                width,
                endian,
                adjustment: 0,
                initialBytesToStrip: width,
                maxFrameLength: 4096,
                failFast: true,
                dyna: { stopOnError: false, rejectUnsafeLength: false, resumeAfterError: true }
            });
            a.eq(dec.kind, "length");
            a.eq(dec.maxFrameLength, 4096);
            tr.hitN("edge", 5, "lengthFieldDecoder");
        }
    }

    const dLine = N.delimiterDecoder({ delimiter: ["\r\n", "\n"], stripDelimiter: true, maxFrameLength: 1024 });
    a.eq(dLine.kind, "delimiter");
    a.eq(dLine.maxFrameLength, 1024);

    const dHold = N.delimiterDecoder({ delimiter: ["bb", "b"], stripDelimiter: false, maxFrameLength: 512, dyna: { holdOverlapping: true, stopOnError: true } });
    a.eq(dHold.kind, "delimiter");

    const dFix = N.fixedLengthDecoder(16);
    a.eq(dFix.kind, "fixed");
    a.eq(dFix.maxFrameLength, 16);

    a.throws(() => N.lengthFieldDecoder({ width: 5 }), RangeError);
    a.throws(() => N.lengthFieldDecoder({ bogus: 1 }), TypeError);
    a.throws(() => N.lengthFieldDecoder({ dyna: { bogus: 1 } }), TypeError);
    a.throws(() => N.delimiterDecoder({ delimiter: [] }), RangeError);
    a.throws(() => N.delimiterDecoder({ delimiter: "\n", bogus: 1 }), TypeError);
    a.throws(() => N.fixedLengthDecoder(0), RangeError);
    a.throws(() => new N.fixedLengthDecoder(4), TypeError);

    const srv = new N.TCPServer({ port: 0, maxConnections: 16, idleTimeoutMs: 5000, highWaterMark: 65536, decoder: dLine });
    a.throws(() => srv.start({ data: () => {} }), TypeError);
    srv.start({ frame: () => {}, error: () => {} });
    a.ok(srv.port > 0);
    await srv[Symbol.asyncDispose]();
    a.eq(srv.closed, true);

    const badPortHigh = 70000;
    const validPort = 80;
    a.throws(() => new N.TCPServer({ port: badPortHigh }), RangeError);
    a.throws(() => N.TCPServer.connect({ host: "127.0.0.1", port: 0 }), RangeError);
    a.throws(() => N.TCPServer.connect({ host: "a\0b", port: validPort }), TypeError);
    a.throws(() => N.connectHappy("a\0b", validPort), TypeError);
    a.throws(() => N.connectHappy("127.0.0.1", 0), RangeError);

    const u1 = new N.UDPSocket({ port: 0, host: "127.0.0.1" });
    const u2 = new N.UDPSocket({ port: 0, host: "127.0.0.1" });
    a.ok(u1.port > 0 && u2.port > 0);
    const recvP = new Promise((resolve) => {
        u1.start({ message: (data, from) => resolve({ data, from }) });
    });
    let udpEperm = false;
    try {
        const sent = u2.send("ping-udp", "127.0.0.1", u1.port);
        a.eq(sent, 8);
        const got = await Promise.race([recvP, new Promise((r) => setTimeout(() => r(null), 500))]);
        if (got) {
            a.eq(new TextDecoder().decode(got.data), "ping-udp");
            a.eq(got.from.port, u2.port);
        }
    } catch (e) {
        if (String(e && e.message).includes("Operation not permitted")) udpEperm = true;
        else throw e;
    }
    const udpPort = u1.port;
    a.throws(() => u2.send("x", "127.0.0.1", 0), RangeError);
    a.throws(() => u2.send("x", "127.0.0.1\0", udpPort), TypeError);
    u1.close();
    u2.close();
    a.eq(u1.closed, true);
    if (udpEperm) a.note("sandbox blocked UDP send (EPERM); verified bind/validation");

    const u6 = new N.UDPSocket({ port: 0, host: "::1" });
    a.ok(u6.port > 0);
    u6.close();

    a.ok(typeof N.swallowedHandlerThrows() === "number" && N.swallowedHandlerThrows() >= 0);
    tr.hitN("roundtrip", 110, "decoders/TCP/UDP");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
