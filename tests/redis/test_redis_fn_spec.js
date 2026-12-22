// covers: contract dyna:redis.* -- function-level spec for Redis RESP2/RESP3 commands, pipelining, pubsub, and options
import { describeModule, verify } from "dyna:test";
import { TCPServer } from "dyna:net";
import { Redis } from "dyna:redis";

const m = describeModule("dyna:redis");

// ============================================================================
// Loopback RESP2 / RESP3 Wire-Protocol Mock Server (127.0.0.1:0)
// ============================================================================

function toBytes(s) {
    const u = new Uint8Array(s.length);
    for (let i = 0; i < s.length; i++) u[i] = s.charCodeAt(i) & 0xff;
    return u;
}

function fromLatin1(u8) {
    let s = "";
    for (let i = 0; i < u8.length; i++) s += String.fromCharCode(u8[i]);
    return s;
}

function bulk(s) {
    if (s === null) return "$-1\r\n";
    return "$" + s.length + "\r\n" + s + "\r\n";
}

function parseRespCommand(s) {
    if (s.length === 0) return null;
    if (s[0] !== "*") throw new Error("mock: expected array command");
    const i = s.indexOf("\r\n");
    if (i < 0) return null;
    const count = parseInt(s.slice(1, i), 10);
    let p = i + 2;
    const args = [];
    for (let k = 0; k < count; k++) {
        if (p >= s.length) return null;
        if (s[p] !== "$") throw new Error("mock: expected bulk string arg");
        const j = s.indexOf("\r\n", p);
        if (j < 0) return null;
        const len = parseInt(s.slice(p + 1, j), 10);
        if (s.length < j + 2 + len + 2) return null;
        args.push(s.slice(j + 2, j + 2 + len));
        p = j + 2 + len + 2;
    }
    return { args, used: p };
}

function makeRespServer(handler) {
    const bufs = new Map();
    const srv = new TCPServer({ port: 0 });
    const commands = [];
    srv.start({
        data: (conn, chunk) => {
            bufs.set(conn, (bufs.get(conn) || "") + fromLatin1(chunk));
            for (;;) {
                let parsed;
                try {
                    parsed = parseRespCommand(bufs.get(conn));
                } catch (_) {
                    bufs.set(conn, "");
                    return;
                }
                if (!parsed) return;
                bufs.set(conn, bufs.get(conn).slice(parsed.used));
                commands.push(parsed.args);
                const out = handler(parsed.args, conn, commands);
                if (out !== null && out !== undefined) {
                    try { conn.write(toBytes(out)); } catch (_) {}
                }
            }
        },
        close: (conn) => {
            bufs.delete(conn);
        },
    });
    return {
        srv,
        commands,
        get port() { return srv.port; },
        close() { srv.close(); },
    };
}

function makeModernServer() {
    const store = new Map();
    const txQueues = new Map();
    return makeRespServer((args, conn) => {
        const cmd = args[0].toUpperCase();
        if (cmd === "HELLO") {
            return "%3\r\n" + bulk("server") + bulk("mock-redis") +
                bulk("proto") + ":3\r\n" +
                bulk("id") + ":1\r\n";
        }
        if (cmd === "AUTH") {
            return args[args.length - 1] === "secret" ? "+OK\r\n" : "-WRONGPASS invalid credentials\r\n";
        }
        if (cmd === "SELECT") {
            return "+OK\r\n";
        }
        if (cmd === "MULTI") {
            txQueues.set(conn, []);
            return "+OK\r\n";
        }
        if (cmd === "DISCARD") {
            txQueues.delete(conn);
            return "+OK\r\n";
        }
        if (cmd === "EXEC") {
            const q = txQueues.get(conn);
            txQueues.delete(conn);
            if (!q) return "-ERR EXEC without MULTI\r\n";
            let out = "*" + q.length + "\r\n";
            for (const item of q) {
                const sub = item[0].toUpperCase();
                if (sub === "SET") {
                    store.set(item[1], item[2]);
                    out += "+OK\r\n";
                } else if (sub === "GET") {
                    out += bulk(store.has(item[1]) ? store.get(item[1]) : null);
                } else if (sub === "INCR") {
                    const next = (parseInt(store.get(item[1]) || "0", 10) || 0) + 1;
                    store.set(item[1], String(next));
                    out += ":" + next + "\r\n";
                } else {
                    out += "+OK\r\n";
                }
            }
            return out;
        }
        if (txQueues.has(conn)) {
            txQueues.get(conn).push(args);
            return "+QUEUED\r\n";
        }
        if (cmd === "PING") return args.length > 1 ? bulk(args[1]) : "+PONG\r\n";
        if (cmd === "SET") {
            store.set(args[1], args[2]);
            return "+OK\r\n";
        }
        if (cmd === "GET") return bulk(store.has(args[1]) ? store.get(args[1]) : null);
        if (cmd === "DEL") {
            const had = store.delete(args[1]) ? 1 : 0;
            return ":" + had + "\r\n";
        }
        if (cmd === "INCR") {
            const next = (parseInt(store.get(args[1]) || "0", 10) || 0) + 1;
            store.set(args[1], String(next));
            return ":" + next + "\r\n";
        }
        if (cmd === "RAW") return args[1] || "+OK\r\n";
        if (cmd === "BOOM") return "-ERR boom failure\r\n";
        if (cmd === "WRONGTYPE") return "-WRONGTYPE Operation against wrong kind\r\n";
        if (cmd === "SUBSCRIBE") {
            for (let i = 1; i < args.length; i++) {
                conn.write(toBytes(">3\r\n" + bulk("subscribe") + bulk(args[i]) + ":" + i + "\r\n"));
            }
            if (args.length === 2) {
                conn.write(toBytes(">3\r\n" + bulk("message") + bulk(args[1]) + bulk("hello-pubsub")));
            }
            return null;
        }
        if (cmd === "SLOW") return null;
        return "-ERR unknown command '" + args[0] + "'\r\n";
    });
}

function makeLegacyServer() {
    return makeRespServer((args) => {
        const cmd = args[0].toUpperCase();
        if (cmd === "HELLO") return "-ERR unknown command 'HELLO'\r\n";
        if (cmd === "AUTH") {
            return args[args.length - 1] === "s3cret" ? "+OK\r\n" : "-WRONGPASS bad password\r\n";
        }
        if (cmd === "SELECT") return "+OK\r\n";
        if (cmd === "PING") return "+PONG\r\n";
        if (cmd === "ECHO") return bulk(args[1] || "");
        return "-ERR unknown\r\n";
    });
}

let sharedModern = null;
let sharedLegacy = null;

m.beforeAll(() => {
    sharedModern = makeModernServer();
    sharedLegacy = makeLegacyServer();
});

m.afterAll(() => {
    if (sharedModern) {
        try { sharedModern.close(); } catch (_) {}
        sharedModern = null;
    }
    if (sharedLegacy) {
        try { sharedLegacy.close(); } catch (_) {}
        sharedLegacy = null;
    }
});

// ============================================================================
// Redis
// ============================================================================

m.cls("Redis", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts default and full option bags", (a) => {
            const r1 = new Redis({
                host: "127.0.0.1",
                port: sharedModern.port,
                db: 0,
                username: "default",
                password: "secret",
                tls: false,
                binary: false,
                bigint: false,
                maxReplyBytes: 1024 * 1024,
                maxPending: 64,
                connectTimeoutMs: 2000,
                commandTimeoutMs: 2000,
            });
            try {
                a.expect(r1).toBeInstanceOf(Redis);
                a.expect(r1.closed).toBe(false);
                a.expect(r1.pending).toBeGreaterThanOrEqual(0);
            } finally {
                r1.close();
            }

            const rTls = new Redis({
                host: "127.0.0.1",
                port: 9,
                tls: true,
                ca: "/nonexistent-ca.pem",
                connectTimeoutMs: 100,
            });
            rTls.on("error", () => {});
            try {
                a.expect(rTls.closed).toBe(false);
            } finally {
                rTls.close();
            }
        });

        t.it("rejects unknown option keys with TypeError naming valid keys", (a) => {
            a.expect(() => new Redis({ host: "127.0.0.1", portz: 6379 }))
                .toThrow({ type: TypeError, message: /unknown option "portz"/ });
        });

        t.it("rejects ca without tls: true and non-boolean tls values", (a) => {
            verify.rejectsAll(a, (opts) => {
                const r = new Redis({ host: "127.0.0.1", port: 9, ...opts });
                r.close();
            }, [
                { ca: "/c.pem" },
                { tls: false, ca: "/c.pem" },
                { tls: undefined, ca: "/c.pem" },
                { tls: 0 },
                { tls: 1 },
                { tls: "true" },
                { tls: null },
                { tls: {} },
                { tls: true, ca: 123 },
                { tls: true, ca: null },
                { tls: true, ca: {} },
            ], TypeError);
        });

        t.it("validates string, boolean, and integer option types strictly", (a) => {
            verify.rejectsAll(a, (opts) => {
                const r = new Redis({ host: "127.0.0.1", port: 9, ...opts });
                r.close();
            }, [
                { host: 123 },
                { path: 123 },
                { username: true },
                { password: {} },
                { binary: "true" },
                { binary: 1 },
                { bigint: "false" },
                { bigint: 0 },
                { port: "6379" },
                { db: "0" },
                { maxReplyBytes: "100" },
                { maxPending: null },
                { connectTimeoutMs: true },
                { commandTimeoutMs: {} },
            ], TypeError);

            verify.rejectsAll(a, (opts) => {
                const r = new Redis({ host: "127.0.0.1", ...opts });
                r.close();
            }, [
                { port: -1 },
                { port: 1.5 },
                { port: NaN },
                { port: Infinity },
                { db: -1 },
                { db: 1.5 },
                { maxReplyBytes: 1.5 },
                { maxReplyBytes: 2 ** 31 },
                { maxPending: 1.5 },
                { maxPending: Infinity },
                { connectTimeoutMs: NaN },
                { commandTimeoutMs: 1.5 },
            ], RangeError);
        });

        t.it("survives hostile arguments and getters without crashing", (a) => {
            verify.hostileArgs(a, (arg) => {
                const r = new Redis(arg);
                r.close();
            });
            const boom = new Error("getter-boom");
            const opts = { host: "127.0.0.1", port: 9 };
            Object.defineProperty(opts, "password", {
                enumerable: true,
                get() { throw boom; },
            });
            a.expect(() => new Redis(opts)).toThrow(/getter-boom/);
        });
    });

    c.fn("command", (t) => {
        t.it("executes RESP3 commands and decodes all RESP3 reply types", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                a.expect(await r.command("PING")).toBe("PONG");
                a.expect(r.ready).toBe(true);
                a.expect(r.protocol).toBe(3);

                a.expect(await r.command("SET", "k1", "val1")).toBe("OK");
                a.expect(await r.command("GET", "k1")).toBe("val1");
                a.expect(await r.command("GET", "missing-key")).toBeNull();
                a.expect(await r.command("DEL", "k1")).toBe(1);

                // RESP3 scalar and aggregate types
                a.expect(await r.command("RAW", "_\r\n")).toBeNull();
                a.expect(await r.command("RAW", "#t\r\n")).toBe(true);
                a.expect(await r.command("RAW", "#f\r\n")).toBe(false);
                a.expect(await r.command("RAW", ",3.5\r\n")).toBe(3.5);
                a.expect(await r.command("RAW", "(12345678901234567890123\r\n")).toBe("12345678901234567890123");
                a.expect(await r.command("RAW", "=15\r\ntxt:Some string\r\n")).toBe("Some string");
                a.expect(await r.command("RAW", "*2\r\n$1\r\na\r\n$1\r\nb\r\n")).toEqual(["a", "b"]);
                a.expect(await r.command("RAW", "%1\r\n$1\r\nk\r\n:9\r\n")).toEqual({ k: 9 });
                a.expect(await r.command("RAW", "|1\r\n$3\r\nttl\r\n:60\r\n+real\r\n")).toBe("real");

                // RESP3 streamed string and streamed array
                a.expect(await r.command("RAW", "$?\r\n;2\r\nhi\r\n;3\r\n!!!\r\n;0\r\n")).toBe("hi!!!");
                a.expect(await r.command("RAW", "*?\r\n:10\r\n:20\r\n.\r\n")).toEqual([10, 20]);
            } finally {
                r.close();
            }
        });

        t.it("supports all RedisArg types and preserves CRLF safely", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                const payload = "v\r\n*1\r\n$8\r\nFLUSHALL\r\n";
                a.expect(await r.command("SET", "crlf", payload)).toBe("OK");
                a.expect(await r.command("GET", "crlf")).toBe(payload);

                const samples = [
                    ["text", "text"],
                    [42, "42"],
                    [9007199254740993n, "9007199254740993"],
                    [new Uint8Array([97, 98, 99]), "abc"],
                    [new Uint8Array([100, 101]).buffer, "de"],
                    [new DataView(new Uint8Array([102, 103]).buffer), "fg"],
                    [new Uint8Array(0), ""],
                ];
                for (const [val, expected] of samples) {
                    await r.command("SET", "argtest", val);
                    a.expect(await r.command("GET", "argtest")).toBe(expected);
                }
            } finally {
                r.close();
            }
        });

        t.it("supports binary: true and bigint: true decoding modes", async (a) => {
            const rBin = new Redis({ host: "127.0.0.1", port: sharedModern.port, binary: true });
            const rBig = new Redis({ host: "127.0.0.1", port: sharedModern.port, bigint: true });
            try {
                await rBin.command("SET", "bk", new Uint8Array([0, 1, 255]));
                const got = await rBin.command("GET", "bk");
                a.expect(got).toBeInstanceOf(Uint8Array);
                a.expect(Array.from(got)).toEqual([0, 1, 255]);

                const small = await rBig.command("RAW", ":42\r\n");
                const large = await rBig.command("RAW", ":9007199254740993\r\n");
                a.expect(small).toBe(42n);
                a.expect(large).toBe(9007199254740993n);
            } finally {
                rBin.close();
                rBig.close();
            }
        });

        t.it("falls back to RESP2 with AUTH and SELECT on legacy servers", async (a) => {
            const r = new Redis({
                host: "127.0.0.1",
                port: sharedLegacy.port,
                password: "s3cret",
                db: 2,
            });
            try {
                a.expect(await r.command("PING")).toBe("PONG");
                a.expect(r.protocol).toBe(2);
                a.expect(r.ready).toBe(true);
                a.expect(await r.command("ECHO", "resp2")).toBe("resp2");
            } finally {
                r.close();
            }

            const rBad = new Redis({
                host: "127.0.0.1",
                port: sharedLegacy.port,
                password: "wrong",
            });
            rBad.on("error", () => {});
            try {
                await a.rejects(() => rBad.command("PING"), /authentication|WRONGPASS|bad password/i);
            } finally {
                rBad.close();
            }
        });

        t.it("executes MULTI/EXEC and MULTI/DISCARD transactions", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                a.expect(await r.command("MULTI")).toBe("OK");
                a.expect(await r.command("SET", "txk", "10")).toBe("QUEUED");
                a.expect(await r.command("INCR", "txk")).toBe("QUEUED");
                a.expect(await r.command("GET", "txk")).toBe("QUEUED");
                const execRes = await r.command("EXEC");
                a.expect(execRes).toEqual(["OK", 11, "11"]);

                a.expect(await r.command("MULTI")).toBe("OK");
                a.expect(await r.command("SET", "txk", "999")).toBe("QUEUED");
                a.expect(await r.command("DISCARD")).toBe("OK");
                a.expect(await r.command("GET", "txk")).toBe("11");
            } finally {
                r.close();
            }
        });

        t.it("rejects server errors, forbidden commands, invalid args, and protocol violations", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                await a.rejects(() => r.command("BOOM"), /boom failure/);
                await a.rejects(() => r.command("WRONGTYPE"), /WRONGTYPE/);

                // Connection remains usable after server error replies
                a.expect(await r.command("PING")).toBe("PONG");

                // Forbidden commands that alter reply framing
                a.expect(() => r.command("HELLO", "3")).toThrow(/HELLO/);
                a.expect(() => r.command("CLIENT", "REPLY", "OFF")).toThrow(/CLIENT REPLY/);

                // Invalid RedisArg values
                verify.rejectsAll(a, (bad) => r.command("SET", "k", bad), [
                    null,
                    undefined,
                    true,
                    false,
                    {},
                    [],
                    Symbol("s"),
                    () => 1,
                ], TypeError);
            } finally {
                r.close();
            }

            // Malformed RESP reply and maxReplyBytes cap
            const rBadResp = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            rBadResp.on("error", () => {});
            try {
                await a.rejects(() => rBadResp.command("RAW", "@invalid\r\n"));
            } finally {
                rBadResp.close();
            }

            const rCap = new Redis({
                host: "127.0.0.1",
                port: sharedModern.port,
                maxReplyBytes: 8,
            });
            rCap.on("error", () => {});
            try {
                await a.rejects(() => rCap.command("RAW", "$12\r\n0123456789ab\r\n"));
            } finally {
                rCap.close();
            }

            // Command timeout
            const rSlow = new Redis({
                host: "127.0.0.1",
                port: sharedModern.port,
                commandTimeoutMs: 150,
            });
            rSlow.on("error", () => {});
            try {
                await a.rejects(() => rSlow.command("SLOW"), /timed out|timeout/i);
            } finally {
                rSlow.close();
            }
        });
    });

    c.fn("pipeline", (t) => {
        t.it("executes batched commands in strict FIFO order", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                const res = await r.pipeline([
                    ["PING"],
                    ["SET", "pk", "pv"],
                    ["GET", "pk"],
                    ["DEL", "pk"],
                    ["GET", "pk"],
                ]);
                a.expect(res).toEqual(["PONG", "OK", "pv", 1, null]);
            } finally {
                r.close();
            }
        });

        t.it("rejects subscribe commands and invalid pipeline arguments", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                a.expect(() => r.pipeline([["SUBSCRIBE", "ch"]])).toThrow();
                a.expect(() => r.pipeline([["PSUBSCRIBE", "ch*"]])).toThrow();
                a.expect(() => r.pipeline([["SSUBSCRIBE", "ch"]])).toThrow();

                verify.rejectsAll(a, (bad) => r.pipeline(bad), [
                    null,
                    undefined,
                    "PING",
                    123,
                    {},
                ], TypeError);

                a.expect(() => r.pipeline([["SET", "k", null]])).toThrow(TypeError);
            } finally {
                r.close();
            }
        });
    });

    c.fn("on", (t) => {
        t.it("receives push and message events during SUBSCRIBE and returns this", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                const pushes = [];
                const messages = [];
                let onDelivery = null;
                const delivered = new Promise((resolve, reject) => {
                    const tm = setTimeout(() => reject(new Error("timed out waiting for pubsub delivery")), 2000);
                    onDelivery = () => {
                        clearTimeout(tm);
                        resolve();
                    };
                });
                const ret1 = r.on("push", (d) => {
                    pushes.push(d);
                    if (onDelivery) onDelivery();
                });
                const ret2 = r.on("message", (d) => {
                    messages.push(d);
                    if (onDelivery) onDelivery();
                });
                const ret3 = r.on("error", () => {});
                a.expect(ret1).toBe(r);
                a.expect(ret2).toBe(r);
                a.expect(ret3).toBe(r);

                await r.command("SUBSCRIBE", "news");
                await delivered;
                a.expect(pushes.length + messages.length).toBeGreaterThanOrEqual(1);
                const allPayload = JSON.stringify({ pushes, messages });
                a.expect(allPayload).toContain("news");
            } finally {
                r.close();
            }
        });

        t.it("rejects unknown event names, missing handler, and NUL event names", (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                verify.rejectsAll(a, (ev) => r.on(ev, () => {}), [
                    "unknown",
                    "data",
                    "close",
                ], RangeError);
                a.expect(() => r.on("push")).toThrow(TypeError);
                a.expect(() => r.on("push\0x", () => {})).toThrow(TypeError);
                a.expect(() => r.on(123, () => {})).toThrow(TypeError);
            } finally {
                r.close();
            }
        });
    });

    c.fn("protocol", (t) => {
        t.it("reports negotiated protocol version 3 or 2", async (a) => {
            const r3 = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            const r2 = new Redis({ host: "127.0.0.1", port: sharedLegacy.port });
            try {
                await r3.command("PING");
                await r2.command("PING");
                a.expect(r3.protocol).toBe(3);
                a.expect(r2.protocol).toBe(2);
            } finally {
                r3.close();
                r2.close();
            }
        });
    });

    c.fn("ready", (t) => {
        t.it("transitions from false to true after handshake completes", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                a.expect(r.ready).toBe(false);
                await r.command("PING");
                a.expect(r.ready).toBe(true);
            } finally {
                r.close();
            }
        });
    });

    c.fn("pending", (t) => {
        t.it("tracks in-flight commands and returns to 0 after settlement", async (a) => {
            const r = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            try {
                await r.command("PING");
                a.expect(r.pending).toBe(0);
                const p1 = r.command("PING");
                const p2 = r.command("PING");
                a.expect(r.pending).toBeGreaterThanOrEqual(2);
                await Promise.all([p1, p2]);
                a.expect(r.pending).toBe(0);
            } finally {
                r.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("supports close(), dispose(), Symbol.dispose, and closed idempotently", async (a) => {
            const r1 = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            a.expect(r1.closed).toBe(false);
            await r1.command("PING");
            r1.close();
            a.expect(r1.closed).toBe(true);
            r1.close();
            a.expect(r1.closed).toBe(true);

            const r2 = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            r2.dispose();
            a.expect(r2.closed).toBe(true);

            const r3 = new Redis({ host: "127.0.0.1", port: sharedModern.port });
            r3[Symbol.dispose]();
            a.expect(r3.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const r4 = new Redis({ host: "127.0.0.1", port: sharedModern.port });
                r4.close();
            });
        });
    });
});

m.run();
