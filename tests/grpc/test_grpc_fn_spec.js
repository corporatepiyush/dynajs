// covers: contract dyna:grpc.* -- HTTP/2 gRPC client & server spec: unary, streaming, protobuf codec, metadata, compression, flow control, errors, deadlines, options, traps, GC
import { describeModule, expect } from "dyna:test";
import {
    GrpcStatus,
    GrpcError,
    GrpcMetadata,
    GrpcClient,
    GrpcServer,
    GrpcReadableStream,
    GrpcWritableCall,
    GrpcBidiStream,
    encodeFrame,
    decodeFrame,
    encodeTimeout,
    decodeTimeout,
} from "dyna:grpc";
import { Proto } from "dyna:protobuf";
import { sleep } from "dyna:async";
import { TCPServer } from "dyna:net";

const enc = new TextEncoder();
const dec = new TextDecoder();

const HelloReqSchema = {
    fields: [
        { name: "name", number: 1, type: "string" },
        { name: "count", number: 2, type: "int32" },
    ],
};

const HelloResSchema = {
    fields: [
        { name: "greeting", number: 1, type: "string" },
        { name: "echoCount", number: 2, type: "int32" },
    ],
};

describeModule("dyna:grpc", (m) => {
    m.fn("GrpcStatus", (t) => {
        t.case("frozen status codes 0..16 and statusName", () => {
            expect(Object.isFrozen(GrpcStatus)).toBe(true);
            expect(GrpcStatus.OK).toBe(0);
            expect(GrpcStatus.CANCELLED).toBe(1);
            expect(GrpcStatus.DEADLINE_EXCEEDED).toBe(4);
            expect(GrpcStatus.RESOURCE_EXHAUSTED).toBe(8);
            expect(GrpcStatus.UNIMPLEMENTED).toBe(12);
            expect(GrpcStatus.INTERNAL).toBe(13);
            expect(GrpcStatus.UNAVAILABLE).toBe(14);
            expect(GrpcStatus.UNAUTHENTICATED).toBe(16);
            expect(GrpcStatus.statusName(0)).toBe("OK");
            expect(GrpcStatus.statusName(12)).toBe("UNIMPLEMENTED");
            expect(GrpcStatus.statusName(16)).toBe("UNAUTHENTICATED");
            expect(GrpcStatus.statusName(99)).toBe("UNKNOWN");
            expect(() => GrpcStatus.statusName("bad")).toThrow(TypeError);
        });
    });

    m.fn("GrpcError", (t) => {
        t.case("constructs with code, details, and metadata", () => {
            const md = new GrpcMetadata({ "x-reason": "quota" });
            const err = new GrpcError(GrpcStatus.RESOURCE_EXHAUSTED, "too big", md);
            expect(err instanceof Error).toBe(true);
            expect(err instanceof GrpcError).toBe(true);
            expect(err.code).toBe(8);
            expect(err.statusName).toBe("RESOURCE_EXHAUSTED");
            expect(err.details).toBe("too big");
            expect(err.message).toBe("RESOURCE_EXHAUSTED: too big");
            expect(err.metadata.getFirst("x-reason")).toBe("quota");
            expect(() => new GrpcError(-1)).toThrow(RangeError);
            expect(() => new GrpcError(17)).toThrow(RangeError);
            expect(() => new GrpcError("nope")).toThrow(TypeError);
        });
    });

    m.fn("GrpcMetadata", (t) => {
        t.case("ASCII and binary *-bin keys, CRUD, clone, validation", () => {
            const bin = new Uint8Array([0, 1, 2, 255]);
            const md = new GrpcMetadata({ "x-req": "abc", "x-raw-bin": bin });
            expect(md.size).toBe(2);
            expect(md.has("x-req")).toBe(true);
            expect(md.getFirst("x-req")).toBe("abc");
            expect(md.get("x-req")).toEqual(["abc"]);
            const gotBin = md.getFirst("x-raw-bin");
            expect(gotBin instanceof Uint8Array).toBe(true);
            expect(Array.from(gotBin)).toEqual([0, 1, 2, 255]);

            md.add("x-req", "def");
            expect(md.get("x-req")).toEqual(["abc", "def"]);
            expect(md.size).toBe(3);

            md.set("x-req", "only");
            expect(md.get("x-req")).toEqual(["only"]);
            expect(md.keys()).toEqual(["x-raw-bin", "x-req"]);
            expect(md.entries().length).toBe(2);

            const copy = md.clone();
            expect(copy.getFirst("x-req")).toBe("only");
            expect(md.delete("x-req")).toBe(true);
            expect(md.delete("x-req")).toBe(false);
            expect(copy.has("x-req")).toBe(true);

            expect(() => md.set("BAD-UPPER", "v")).toThrow(TypeError);
            expect(() => md.set("x-nul\0k", "v")).toThrow(TypeError);
            expect(() => md.set("x-ascii", "bad\0val")).toThrow(TypeError);
            expect(() => md.set("x-data-bin", "not-bytes")).toThrow(TypeError);
            expect(() => md.set("x-ascii", new Uint8Array([1]))).toThrow(TypeError);

            const sab = new SharedArrayBuffer(4);
            expect(() => md.set("x-sab-bin", new Uint8Array(sab))).toThrow(TypeError);
        });
    });

    m.fn("encodeFrame/decodeFrame", (t) => {
        t.case("roundtrips frames, handles incomplete and limits", () => {
            const payload = enc.encode("hello-grpc");
            const f0 = encodeFrame(payload, false);
            expect(f0.length).toBe(5 + payload.length);
            expect(f0[0]).toBe(0);
            const d0 = decodeFrame(f0);
            expect(d0.compressed).toBe(false);
            expect(dec.decode(d0.payload)).toBe("hello-grpc");
            expect(d0.bytesConsumed).toBe(f0.length);

            const f1 = encodeFrame(payload, true);
            const d1 = decodeFrame(f1);
            expect(d1.compressed).toBe(true);
            expect(dec.decode(d1.payload)).toBe("hello-grpc");

            expect(decodeFrame(f0.subarray(0, 3))).toBe(null);
            expect(decodeFrame(f0.subarray(0, f0.length - 1))).toBe(null);
            expect(() => decodeFrame(f0, 4)).toThrow(RangeError);

            const sab = new SharedArrayBuffer(8);
            expect(() => encodeFrame(new Uint8Array(sab))).toThrow(TypeError);
            expect(() => decodeFrame(new Uint8Array(sab))).toThrow(TypeError);
        });
    });

    m.fn("encodeTimeout/decodeTimeout", (t) => {
        t.case("roundtrips positive millisecond timeouts and rejects invalid", () => {
            for (const ms of [1, 50, 1500, 60000, 3600000]) {
                const hdr = encodeTimeout(ms);
                expect(typeof hdr).toBe("string");
                expect(decodeTimeout(hdr)).toBe(ms);
            }
            expect(decodeTimeout("500m")).toBe(500);
            expect(decodeTimeout("2S")).toBe(2000);
            expect(decodeTimeout("1M")).toBe(60000);
            expect(() => encodeTimeout(0)).toThrow(RangeError);
            expect(() => encodeTimeout(-5)).toThrow(RangeError);
            expect(() => decodeTimeout("bad")).toThrow(TypeError);
            expect(() => decodeTimeout("10m\0")).toThrow(TypeError);
        });
    });

    m.cls("GrpcClient", (c) => {
        c.fn("unary", (t) => {
            t.case("raw Uint8Array, protobuf codec, metadata, compression, large payload, multiplexing", async () => {
                const server = new GrpcServer();
                server.register("/test.Echo/Raw", "unary", (req, ctx) => {
                    expect(ctx.path).toBe("/test.Echo/Raw");
                    expect(ctx.metadata.getFirst("x-client")).toBe("dyna");
                    const bin = ctx.metadata.getFirst("x-trace-bin");
                    expect(Array.from(bin)).toEqual([7, 8, 9]);

                    const initMd = new GrpcMetadata({ "x-srv-hdr": "ok" });
                    ctx.sendHeaders(initMd);
                    const trlMd = new GrpcMetadata({ "x-srv-trl": "done", "x-sig-bin": new Uint8Array([42, 43]) });
                    ctx.setTrailers(trlMd);
                    return req;
                });

                const helloCodec = {
                    encode: (v) => Proto.encode(v, HelloReqSchema),
                    decode: (b) => Proto.decode(b, HelloReqSchema),
                };
                const helloResCodec = {
                    encode: (v) => Proto.encode(v, HelloResSchema),
                    decode: (b) => Proto.decode(b, HelloResSchema),
                };
                server.addService("test.Greeter", {
                    SayHello: {
                        kind: "unary",
                        codec: {
                            encode: helloResCodec.encode,
                            decode: helloCodec.decode,
                        },
                        handler: async (req) => {
                            return { greeting: `Hello, ${req.name}!`, echoCount: req.count + 1 };
                        },
                    },
                });

                const addr = await server.listen(0, "127.0.0.1");
                expect(server.port).toBe(addr.port);
                expect(server.address.port).toBe(addr.port);

                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const reqMd = new GrpcMetadata({
                        "x-client": "dyna",
                        "x-trace-bin": new Uint8Array([7, 8, 9]),
                    });
                    const r1 = await client.unary("/test.Echo/Raw", enc.encode("ping"), { metadata: reqMd });
                    expect(r1.status).toBe(GrpcStatus.OK);
                    expect(dec.decode(r1.message)).toBe("ping");
                    expect(r1.headers.getFirst("x-srv-hdr")).toBe("ok");
                    expect(r1.trailers.getFirst("x-srv-trl")).toBe("done");
                    expect(Array.from(r1.trailers.getFirst("x-sig-bin"))).toEqual([42, 43]);
                    expect(client.ready).toBe(true);

                    // Protobuf codec
                    const r2 = await client.unary("/test.Greeter/SayHello", { name: "World", count: 41 }, {
                        codec: {
                            encode: helloCodec.encode,
                            decode: helloResCodec.decode,
                        },
                    });
                    expect(r2.message.greeting).toBe("Hello, World!");
                    expect(r2.message.echoCount).toBe(42);

                    // gzip and deflate compression
                    const compPayload = enc.encode("repeat-me-".repeat(200));
                    const rGzip = await client.unary("/test.Echo/Raw", compPayload, {
                        metadata: reqMd,
                        encoding: "gzip",
                    });
                    expect(rGzip.message.length).toBe(compPayload.length);
                    expect(dec.decode(rGzip.message)).toBe(dec.decode(compPayload));

                    const rDeflate = await client.unary("/test.Echo/Raw", compPayload, {
                        metadata: reqMd,
                        encoding: "deflate",
                    });
                    expect(dec.decode(rDeflate.message)).toBe(dec.decode(compPayload));

                    // Large payload spanning multiple DATA frames & WINDOW_UPDATE (> 128 KiB)
                    const big = new Uint8Array(180 * 1024);
                    for (let i = 0; i < big.length; i++) big[i] = i & 0xff;
                    const rBig = await client.unary("/test.Echo/Raw", big, { metadata: reqMd });
                    expect(rBig.message.length).toBe(big.length);
                    expect(rBig.message[0]).toBe(0);
                    expect(rBig.message[big.length - 1]).toBe((big.length - 1) & 0xff);

                    // Concurrent multiplexed streams
                    const many = await Promise.all(
                        Array.from({ length: 12 }, (_, i) =>
                            client.unary("/test.Echo/Raw", enc.encode(`msg-${i}`), { metadata: reqMd })
                        )
                    );
                    for (let i = 0; i < many.length; i++) {
                        expect(dec.decode(many[i].message)).toBe(`msg-${i}`);
                    }
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("serverStream", (t) => {
            t.case("streams multiple messages, headers/trailers, and early cancel", async () => {
                const server = new GrpcServer();
                server.register("/test.Stream/Server", "serverStream", async (req, stream, ctx) => {
                    const n = parseInt(dec.decode(req), 10);
                    ctx.sendHeaders(new GrpcMetadata({ "x-stream": "yes" }));
                    ctx.setTrailers(new GrpcMetadata({ "x-count": String(n) }));
                    for (let i = 0; i < n; i++) {
                        if (ctx.cancelled) break;
                        await stream.send(enc.encode(`item-${i}`));
                    }
                });
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const s = client.serverStream("/test.Stream/Server", enc.encode("5"));
                    expect(s instanceof GrpcReadableStream).toBe(true);
                    const got = [];
                    for await (const chunk of s) got.push(dec.decode(chunk));
                    expect(got).toEqual(["item-0", "item-1", "item-2", "item-3", "item-4"]);
                    const hdrs = await s.headers;
                    const trls = await s.trailers;
                    expect(hdrs.getFirst("x-stream")).toBe("yes");
                    expect(trls.getFirst("x-count")).toBe("5");

                    // Early break -> RST_STREAM
                    const s2 = client.serverStream("/test.Stream/Server", enc.encode("20"));
                    const partial = [];
                    for await (const chunk of s2) {
                        partial.push(dec.decode(chunk));
                        if (partial.length === 2) break;
                    }
                    expect(partial).toEqual(["item-0", "item-1"]);
                } finally {
                    client.close();
                    server.close();
                }
            });

            t.case("queued message plus partial large message exhausting stream window does not deadlock", async () => {
                const msg1 = new Uint8Array(200 * 1024);
                const msg2 = new Uint8Array(400 * 1024);
                msg1.fill(0x41);
                msg2.fill(0x42);
                const server = new GrpcServer();
                server.register("/test.Stream/FlowDeadlock", "serverStream", async (_req, writer) => {
                    await writer.send(msg1);
                    await writer.send(msg2);
                });
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const s = client.serverStream("/test.Stream/FlowDeadlock", new Uint8Array(0));
                    // Wait for msg1 to queue unread and msg2 to fill the 512 KiB stream receive window.
                    await sleep(80);
                    const got = [];
                    const drain = (async () => {
                        for await (const chunk of s) got.push(chunk);
                        return "done";
                    })();
                    const outcome = await Promise.race([drain, sleep(4000).then(() => "timeout")]);
                    expect(outcome).toBe("done");
                    expect(got.length).toBe(2);
                    expect(got[0].length).toBe(msg1.length);
                    expect(got[1].length).toBe(msg2.length);
                    expect(got[0][0]).toBe(0x41);
                    expect(got[1][0]).toBe(0x42);
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("clientStream", (t) => {
            t.case("streams multiple requests to server and receives single response", async () => {
                const server = new GrpcServer();
                server.register("/test.Stream/Client", "clientStream", async (stream) => {
                    let sum = 0;
                    for await (const msg of stream) sum += parseInt(dec.decode(msg), 10);
                    return enc.encode(String(sum));
                });
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const call = client.clientStream("/test.Stream/Client");
                    expect(call instanceof GrpcWritableCall).toBe(true);
                    await call.send(enc.encode("10"));
                    await call.send(enc.encode("20"));
                    await call.send(enc.encode("12"));
                    const res = await call.end();
                    expect(res.status).toBe(GrpcStatus.OK);
                    expect(dec.decode(res.message)).toBe("42");
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("bidiStream", (t) => {
            t.case("interleaved send and receive over bidirectional stream", async () => {
                const server = new GrpcServer();
                server.register("/test.Stream/Bidi", "bidiStream", async (stream, ctx) => {
                    ctx.sendHeaders(new GrpcMetadata({ "x-bidi": "1" }));
                    for await (const msg of stream) {
                        await stream.send(enc.encode("echo:" + dec.decode(msg)));
                    }
                });
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const bidi = client.bidiStream("/test.Stream/Bidi");
                    expect(bidi instanceof GrpcBidiStream).toBe(true);
                    await bidi.send(enc.encode("one"));
                    await bidi.send(enc.encode("two"));
                    await bidi.send(enc.encode("three"));
                    bidi.end();

                    const out = [];
                    for await (const msg of bidi) out.push(dec.decode(msg));
                    expect(out).toEqual(["echo:one", "echo:two", "echo:three"]);
                    expect((await bidi.headers).getFirst("x-bidi")).toBe("1");
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("errors and deadlines", (t) => {
            t.case("UNIMPLEMENTED, custom GrpcError with UTF-8 details, INTERNAL, DEADLINE_EXCEEDED, RESOURCE_EXHAUSTED", async () => {
                const server = new GrpcServer({ maxMessageBytes: 2048 });
                server.register("/test.Err/Custom", "unary", () => {
                    const md = new GrpcMetadata({ "x-err": "custom" });
                    throw new GrpcError(GrpcStatus.PERMISSION_DENIED, "denied: café 日本語", md);
                });
                server.register("/test.Err/Boom", "unary", () => {
                    throw new Error("boom");
                });
                server.register("/test.Err/Slow", "unary", async (req) => {
                    await sleep(400);
                    return req;
                });
                server.register("/test.Err/Echo", "unary", (req) => req);

                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`, { maxMessageBytes: 4096 });
                try {
                    // UNIMPLEMENTED (Trailers-Only)
                    let caught = null;
                    try {
                        await client.unary("/test.Err/NoSuchMethod", enc.encode("x"));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.UNIMPLEMENTED);

                    // Custom GrpcError with UTF-8 details & trailing metadata
                    caught = null;
                    try {
                        await client.unary("/test.Err/Custom", enc.encode("x"));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.PERMISSION_DENIED);
                    expect(caught.details).toBe("denied: café 日本語");
                    expect(caught.metadata.getFirst("x-err")).toBe("custom");

                    // Plain Error -> INTERNAL
                    caught = null;
                    try {
                        await client.unary("/test.Err/Boom", enc.encode("x"));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.INTERNAL);

                    // DEADLINE_EXCEEDED
                    caught = null;
                    try {
                        await client.unary("/test.Err/Slow", enc.encode("x"), { timeoutMs: 40 });
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.DEADLINE_EXCEEDED);

                    // RESOURCE_EXHAUSTED (client > maxMessageBytes)
                    caught = null;
                    try {
                        await client.unary("/test.Err/Echo", new Uint8Array(5000));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.RESOURCE_EXHAUSTED);

                    // RESOURCE_EXHAUSTED (server maxMessageBytes = 2048)
                    caught = null;
                    try {
                        await client.unary("/test.Err/Echo", new Uint8Array(3000));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.RESOURCE_EXHAUSTED);
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("options, adversarial traps, close/dispose, GC survival", (t) => {
            t.case("rejects unknown options, NUL bytes, SABs, hostile getters; close rejects pending; survives GC", async () => {
                expect(() => new GrpcClient("127.0.0.1:50051", { __bogus: 1 })).toThrow(TypeError);
                expect(() => new GrpcClient("127.0.0.1:50051\0")).toThrow(TypeError);
                expect(() => new GrpcServer({ __bogus: 1 })).toThrow(TypeError);

                const hostile = new Proxy({}, {
                    ownKeys() { throw new Error("proxy-trap"); },
                    getOwnPropertyDescriptor() { return { enumerable: true, configurable: true }; },
                });
                expect(() => new GrpcServer(hostile)).toThrow();

                const server = new GrpcServer();
                expect(() => server.register("/a/b", "unary", () => {}, { __bogus: 1 })).toThrow(TypeError);
                server.register("/test.Life/Hold", "unary", async (req) => {
                    await sleep(200);
                    return req;
                });
                server.register("/test.Life/Quick", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");

                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                const sab = new SharedArrayBuffer(8);
                expect(() => client.unary("/test.Life/Quick", new Uint8Array(sab))).toThrow(TypeError);
                expect(() => client.unary("/test.Life/Quick", enc.encode("x"), { __bogus: 1 })).toThrow(TypeError);
                expect(() => client.unary("bad-path", enc.encode("x"))).toThrow(TypeError);

                // GC survival mid-RPC
                const pQuick = client.unary("/test.Life/Quick", enc.encode("survive"));
                if (typeof gc === "function") gc();
                const rQuick = await pQuick;
                expect(dec.decode(rQuick.message)).toBe("survive");

                // close() / [Symbol.dispose]() rejects pending calls
                const pHold = client.unary("/test.Life/Hold", enc.encode("pending"));
                client[Symbol.dispose]();
                expect(client.closed).toBe(true);
                let closeErr = null;
                try {
                    await pHold;
                } catch (e) {
                    closeErr = e;
                }
                expect(closeErr instanceof GrpcError).toBe(true);

                server[Symbol.dispose]();
                expect(server.closed).toBe(true);
            });
        });

        c.fn("regression: deferred trailers, re-entrant close, truncated LPM, IPv6 authority", (t) => {
            t.case("large unary response (> 700 KiB) exceeds 512 KiB HTTP/2 window without truncation", async () => {
                const size = 768 * 1024;
                const payload = new Uint8Array(size);
                for (let i = 0; i < size; i++) payload[i] = (i * 31 + 7) & 0xff;

                const server = new GrpcServer({ maxMessageBytes: 2 * 1024 * 1024 });
                server.register("/test.Big/Get", "unary", (_req, ctx) => {
                    ctx.setTrailers(new GrpcMetadata({ "x-big-done": "yes" }));
                    return payload;
                });
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`, { maxMessageBytes: 2 * 1024 * 1024 });
                try {
                    const res = await client.unary("/test.Big/Get", enc.encode("go"));
                    expect(res.status).toBe(GrpcStatus.OK);
                    expect(res.message.length).toBe(size);
                    expect(res.message[0]).toBe(payload[0]);
                    expect(res.message[size >> 1]).toBe(payload[size >> 1]);
                    expect(res.message[size - 1]).toBe(payload[size - 1]);
                    expect(res.trailers.getFirst("x-big-done")).toBe("yes");
                } finally {
                    client.close();
                    server.close();
                }
            });

            t.case("re-entrant client.close() inside codec.decode causes no UAF", async () => {
                const server = new GrpcServer();
                server.register("/test.Reentrant/Echo", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                let decodeCalled = false;
                try {
                    let caught = null;
                    try {
                        await client.unary("/test.Reentrant/Echo", enc.encode("boom"), {
                            codec: {
                                encode: (v) => v,
                                decode: (bytes) => {
                                    decodeCalled = true;
                                    client.close();
                                    if (typeof gc === "function") gc();
                                    return bytes;
                                },
                            },
                        });
                    } catch (e) {
                        caught = e;
                    }
                    expect(decodeCalled).toBe(true);
                    expect(client.closed).toBe(true);
                    expect(caught instanceof GrpcError).toBe(true);
                } finally {
                    client.close();
                    server.close();
                }
            });

            t.case("truncated trailing LPM bytes rejected with INTERNAL", async () => {
                const makeFrame = (type, flags, streamId, payload) => {
                    const len = payload.length;
                    const out = new Uint8Array(9 + len);
                    out[0] = (len >>> 16) & 0xff;
                    out[1] = (len >>> 8) & 0xff;
                    out[2] = len & 0xff;
                    out[3] = type;
                    out[4] = flags;
                    out[5] = (streamId >>> 24) & 0x7f;
                    out[6] = (streamId >>> 16) & 0xff;
                    out[7] = (streamId >>> 8) & 0xff;
                    out[8] = streamId & 0xff;
                    out.set(payload, 9);
                    return out;
                };
                const hpackLit = (name, val) => {
                    const nb = enc.encode(name);
                    const vb = enc.encode(val);
                    const out = new Uint8Array(1 + 1 + nb.length + 1 + vb.length);
                    out[0] = 0x00;
                    out[1] = nb.length;
                    out.set(nb, 2);
                    out[2 + nb.length] = vb.length;
                    out.set(vb, 3 + nb.length);
                    return out;
                };
                const concat = (...arrs) => {
                    let n = 0;
                    for (const a of arrs) n += a.length;
                    const out = new Uint8Array(n);
                    let off = 0;
                    for (const a of arrs) {
                        out.set(a, off);
                        off += a.length;
                    }
                    return out;
                };

                const srv = new TCPServer({ host: "127.0.0.1", port: 0 });
                let responded = false;
                let rxBytes = 0;
                srv.start({
                    connect(c) {
                        c.write(makeFrame(0x04, 0x00, 0, new Uint8Array(0)));
                    },
                    data(c, b) {
                        rxBytes += b.length;
                        if (!responded && rxBytes > 30) {
                            responded = true;
                            const initHdrs = concat(new Uint8Array([0x88]), hpackLit("content-type", "application/grpc"));
                            const trlHdrs = hpackLit("grpc-status", "0");
                            const resp = concat(
                                makeFrame(0x01, 0x04, 1, initHdrs),
                                makeFrame(0x00, 0x00, 1, new Uint8Array([0x00, 0x00, 0x00])),
                                makeFrame(0x01, 0x05, 1, trlHdrs),
                            );
                            c.write(resp);
                        }
                    },
                });
                const client = new GrpcClient(`127.0.0.1:${srv.port}`);
                try {
                    let caught = null;
                    try {
                        await client.unary("/test.Trunc/Call", enc.encode("hi"));
                    } catch (e) {
                        caught = e;
                    }
                    expect(caught instanceof GrpcError).toBe(true);
                    expect(caught.code).toBe(GrpcStatus.INTERNAL);
                } finally {
                    client.close();
                    srv.close();
                }
            });

            t.case("IPv6 target formats bracketed :authority ([::1]:port)", async () => {
                const server = new GrpcServer();
                server.register("/test.V6/Ping", "unary", (req) => req);
                let addr = null;
                try {
                    addr = await server.listen(0, "::1");
                } catch (_e) {
                    server.close();
                    // Fallback: at least verify IPv6 client construction does not fail
                    const c = new GrpcClient("[::1]:50051");
                    c.close();
                    return;
                }
                const client = new GrpcClient(`[::1]:${addr.port}`);
                try {
                    const res = await client.unary("/test.V6/Ping", enc.encode("v6-ok"));
                    expect(res.status).toBe(GrpcStatus.OK);
                    expect(dec.decode(res.message)).toBe("v6-ok");
                } finally {
                    client.close();
                    server.close();
                }
            });
        });

        c.fn("flow control, Rapid Reset (CVE-2023-44487), and connection hardening", (t) => {
            const makeH2Frame = (type, flags, streamId, payload) => {
                const len = payload.length;
                const out = new Uint8Array(9 + len);
                out[0] = (len >>> 16) & 0xff;
                out[1] = (len >>> 8) & 0xff;
                out[2] = len & 0xff;
                out[3] = type;
                out[4] = flags;
                out[5] = (streamId >>> 24) & 0x7f;
                out[6] = (streamId >>> 16) & 0xff;
                out[7] = (streamId >>> 8) & 0xff;
                out[8] = streamId & 0xff;
                out.set(payload, 9);
                return out;
            };

            const concatBytes = (...arrs) => {
                let n = 0;
                for (const a of arrs) n += a.length;
                const out = new Uint8Array(n);
                let off = 0;
                for (const a of arrs) {
                    out.set(a, off);
                    off += a.length;
                }
                return out;
            };

            const H2_PREFACE = enc.encode("PRI * HTTP/2.0\r\n\r\nSM\r\n\r\n");

            t.case("serverStream flow control drains > 512 KiB on JS consumption and recovers window on cancel", async () => {
                const server = new GrpcServer();
                const chunk = new Uint8Array(4096);
                for (let i = 0; i < chunk.length; i++) chunk[i] = i & 0xff;
                server.register("/test.Flow/Burst", "serverStream", async (_req, stream) => {
                    for (let i = 0; i < 180; i++) {
                        await stream.send(chunk);
                    }
                });
                server.register("/test.Flow/Echo", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                const client = new GrpcClient(`127.0.0.1:${addr.port}`);
                try {
                    const s1 = client.serverStream("/test.Flow/Burst", enc.encode("go"));
                    await sleep(40);
                    let count = 0;
                    for await (const msg of s1) {
                        expect(msg.length).toBe(4096);
                        count++;
                    }
                    expect(count).toBe(180);

                    const s2 = client.serverStream("/test.Flow/Burst", enc.encode("cancel-me"));
                    await sleep(40);
                    s2.cancel();
                    const res = await client.unary("/test.Flow/Echo", enc.encode("still-alive"));
                    expect(res.status).toBe(GrpcStatus.OK);
                    expect(dec.decode(res.message)).toBe("still-alive");
                } finally {
                    client.close();
                    server.close();
                }
            });

            t.case("CVE-2023-44487 rapid RST_STREAM flood triggers GOAWAY ENHANCE_YOUR_CALM (0x0b)", async () => {
                const server = new GrpcServer();
                server.register("/test.Rst/Noop", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                let rx = new Uint8Array(0);
                let closed = false;
                let doneResolve = null;
                const done = new Promise((r) => { doneResolve = r; });

                const raw = TCPServer.connect(
                    { host: "127.0.0.1", port: addr.port },
                    {
                        connect(c) {
                            const frames = [H2_PREFACE, makeH2Frame(0x04, 0x00, 0, new Uint8Array(0))];
                            const rstPayload = new Uint8Array([0, 0, 0, 8]);
                            for (let i = 0; i < 105; i++) {
                                frames.push(makeH2Frame(0x03, 0x00, 1 + i * 2, rstPayload));
                            }
                            c.write(concatBytes(...frames));
                        },
                        data(_c, b) {
                            rx = concatBytes(rx, b);
                        },
                        close() {
                            closed = true;
                            if (doneResolve) doneResolve();
                        },
                    },
                );
                try {
                    await Promise.race([done, sleep(2000)]);
                    expect(closed).toBe(true);
                    let foundEnhanceYourCalm = false;
                    let off = 0;
                    while (off + 9 <= rx.length) {
                        const flen = (rx[off] << 16) | (rx[off + 1] << 8) | rx[off + 2];
                        const ftype = rx[off + 3];
                        if (off + 9 + flen > rx.length) break;
                        if (ftype === 0x07 && flen >= 8) {
                            const errCode = ((rx[off + 9 + 4] << 24) | (rx[off + 9 + 5] << 16)
                                | (rx[off + 9 + 6] << 8) | rx[off + 9 + 7]) >>> 0;
                            if (errCode === 0x0b) foundEnhanceYourCalm = true;
                        }
                        off += 9 + flen;
                    }
                    expect(foundEnhanceYourCalm).toBe(true);
                } finally {
                    raw.close();
                    server.close();
                }
            });

            t.case("maxConnections rejects excess connections and validates option bounds", async () => {
                expect(() => new GrpcServer({ maxConnections: 0 })).toThrow(RangeError);
                expect(() => new GrpcServer({ maxConnections: 70000 })).toThrow(RangeError);
                expect(() => new GrpcServer({ prefaceTimeoutMs: -1 })).toThrow(RangeError);
                expect(() => new GrpcServer({ idleTimeoutMs: -1 })).toThrow(RangeError);

                const server = new GrpcServer({ maxConnections: 1 });
                server.register("/test.Cap/Ping", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                const client1 = new GrpcClient(`127.0.0.1:${addr.port}`);
                let secondClosed = false;
                let doneResolve = null;
                const done = new Promise((r) => { doneResolve = r; });
                let raw2 = null;
                try {
                    const r1 = await client1.unary("/test.Cap/Ping", enc.encode("one"));
                    expect(dec.decode(r1.message)).toBe("one");

                    raw2 = TCPServer.connect(
                        { host: "127.0.0.1", port: addr.port },
                        {
                            close() {
                                secondClosed = true;
                                if (doneResolve) doneResolve();
                            },
                        },
                    );
                    await Promise.race([done, sleep(2000)]);
                    expect(secondClosed).toBe(true);
                } finally {
                    if (raw2) raw2.close();
                    client1.close();
                    server.close();
                }
            });

            t.case("prefaceTimeoutMs closes silent clients that never send HTTP/2 preface", async () => {
                const server = new GrpcServer({ prefaceTimeoutMs: 120 });
                server.register("/test.Pre/Ping", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                let closed = false;
                let doneResolve = null;
                const done = new Promise((r) => { doneResolve = r; });
                const raw = TCPServer.connect(
                    { host: "127.0.0.1", port: addr.port },
                    {
                        close() {
                            closed = true;
                            if (doneResolve) doneResolve();
                        },
                    },
                );
                try {
                    await Promise.race([done, sleep(2000)]);
                    expect(closed).toBe(true);
                } finally {
                    raw.close();
                    server.close();
                }
            });

            t.case("idleTimeoutMs closes idle open connections with 0 active streams", async () => {
                const server = new GrpcServer({ idleTimeoutMs: 150 });
                server.register("/test.Idle/Ping", "unary", (req) => req);
                const addr = await server.listen(0, "127.0.0.1");
                let closed = false;
                let doneResolve = null;
                const done = new Promise((r) => { doneResolve = r; });
                const raw = TCPServer.connect(
                    { host: "127.0.0.1", port: addr.port },
                    {
                        connect(c) {
                            c.write(concatBytes(H2_PREFACE, makeH2Frame(0x04, 0x00, 0, new Uint8Array(0))));
                        },
                        close() {
                            closed = true;
                            if (doneResolve) doneResolve();
                        },
                    },
                );
                try {
                    await Promise.race([done, sleep(2000)]);
                    expect(closed).toBe(true);
                } finally {
                    raw.close();
                    server.close();
                }
            });
        });
    });
});
