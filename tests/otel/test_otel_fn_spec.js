// covers: contract dyna:otel.* -- OpenTelemetry traces, metrics, logs, W3C TraceContext, OTLP/Protobuf v1 encoding, HTTP loopback, adversarial & GC
import { describeModule, expect } from "dyna:test";
import {
    SpanKind,
    SpanStatus,
    Severity,
    Span,
    Tracer,
    Meter,
    OTelLogger,
    parseTraceparent,
    formatTraceparent,
    parseTracestate,
    formatTracestate,
    generateTraceId,
    generateSpanId,
    shouldSample,
    histogramBucket,
} from "dyna:otel";
import { App, fetch } from "dyna:http";

// Minimal protobuf wire-format walker to verify valid length-delimited/varint/fixed64 structure.
function parseProtoFields(bytes) {
    const out = [];
    let pos = 0;
    const readVarint = () => {
        let v = 0n;
        let shift = 0n;
        while (pos < bytes.length) {
            const b = bytes[pos++];
            v |= BigInt(b & 0x7f) << shift;
            if ((b & 0x80) === 0) return v;
            shift += 7n;
            if (shift >= 64n) throw new Error("varint overflow");
        }
        throw new Error("truncated varint");
    };
    while (pos < bytes.length) {
        const tag = readVarint();
        const field = Number(tag >> 3n);
        const wire = Number(tag & 7n);
        if (field === 0) throw new Error("zero field number");
        if (wire === 0) {
            out.push({ field, wire, value: readVarint() });
        } else if (wire === 1) {
            if (pos + 8 > bytes.length) throw new Error("truncated fixed64");
            const dv = new DataView(bytes.buffer, bytes.byteOffset + pos, 8);
            out.push({ field, wire, u64: dv.getBigUint64(0, true), f64: dv.getFloat64(0, true) });
            pos += 8;
        } else if (wire === 2) {
            const len = Number(readVarint());
            if (len < 0 || pos + len > bytes.length) throw new Error("truncated length-delimited");
            out.push({ field, wire, bytes: bytes.subarray(pos, pos + len) });
            pos += len;
        } else if (wire === 5) {
            if (pos + 4 > bytes.length) throw new Error("truncated fixed32");
            pos += 4;
            out.push({ field, wire });
        } else {
            throw new Error("invalid wire type " + wire);
        }
    }
    return out;
}

const m = describeModule("dyna:otel");

m.cls("Enums", (c) => {
    c.fn("SpanKind", (t) => {
        t.it("values and frozen", () => {
            expect(Object.isFrozen(SpanKind)).toBe(true);
            expect(SpanKind.UNSPECIFIED).toBe(0);
            expect(SpanKind.INTERNAL).toBe(1);
            expect(SpanKind.SERVER).toBe(2);
            expect(SpanKind.CLIENT).toBe(3);
            expect(SpanKind.PRODUCER).toBe(4);
            expect(SpanKind.CONSUMER).toBe(5);
            expect(() => { SpanKind.INTERNAL = 99; }).toThrow(TypeError);
        });
    });

    c.fn("SpanStatus", (t) => {
        t.it("values and frozen", () => {
            expect(Object.isFrozen(SpanStatus)).toBe(true);
            expect(SpanStatus.UNSET).toBe(0);
            expect(SpanStatus.OK).toBe(1);
            expect(SpanStatus.ERROR).toBe(2);
            expect(() => { SpanStatus.OK = 99; }).toThrow(TypeError);
        });
    });

    c.fn("Severity", (t) => {
        t.it("values and frozen", () => {
            expect(Object.isFrozen(Severity)).toBe(true);
            expect(Severity.UNSPECIFIED).toBe(0);
            expect(Severity.TRACE).toBe(1);
            expect(Severity.DEBUG).toBe(5);
            expect(Severity.INFO).toBe(9);
            expect(Severity.WARN).toBe(13);
            expect(Severity.ERROR).toBe(17);
            expect(Severity.FATAL).toBe(21);
            expect(() => { Severity.INFO = 0; }).toThrow(TypeError);
        });
    });
});

m.cls("TraceContext", (c) => {
    const VALID_TID = "4bf92f3577b34da6a3ce929d0e0e4736";
    const VALID_SID = "00f067aa0ba902b7";
    const VALID_TP = `00-${VALID_TID}-${VALID_SID}-01`;

    c.fn("parseTraceparent", (t) => {
        t.it("parses valid W3C traceparent", () => {
            const parsed = parseTraceparent(VALID_TP);
            expect(parsed).toEqual({
                version: 0,
                traceId: VALID_TID,
                spanId: VALID_SID,
                traceFlags: 1,
                sampled: true,
            });
            const unsampled = parseTraceparent(`00-${VALID_TID}-${VALID_SID}-00`);
            expect(unsampled.sampled).toBe(false);
            expect(unsampled.traceFlags).toBe(0);
        });

        t.it("returns null on malformed headers", () => {
            expect(parseTraceparent("")).toBe(null);
            expect(parseTraceparent("ff-" + VALID_TID + "-" + VALID_SID + "-01")).toBe(null);
            expect(parseTraceparent("00-00000000000000000000000000000000-" + VALID_SID + "-01")).toBe(null);
            expect(parseTraceparent("00-" + VALID_TID + "-0000000000000000-01")).toBe(null);
            expect(parseTraceparent("00-" + VALID_TID.toUpperCase() + "-" + VALID_SID + "-01")).toBe(null);
            expect(parseTraceparent(VALID_TP + "-extra")).toBe(null);
        });

        t.it("rejects NUL bytes and non-strings", () => {
            expect(() => parseTraceparent(VALID_TP + "\0")).toThrow(TypeError);
            expect(() => parseTraceparent(123)).toThrow(TypeError);
            expect(() => parseTraceparent()).toThrow(TypeError);
        });
    });

    c.fn("formatTraceparent", (t) => {
        t.it("formats and roundtrips traceparent", () => {
            expect(formatTraceparent({ traceId: VALID_TID, spanId: VALID_SID, sampled: true })).toBe(VALID_TP);
            expect(formatTraceparent({ traceId: VALID_TID, spanId: VALID_SID, traceFlags: 0x02, sampled: true }))
                .toBe(`00-${VALID_TID}-${VALID_SID}-03`);
            expect(formatTraceparent({ version: 1, traceId: VALID_TID, spanId: VALID_SID, traceFlags: 0 }))
                .toBe(`01-${VALID_TID}-${VALID_SID}-00`);
        });

        t.it("rejects invalid inputs and unknown options", () => {
            expect(() => formatTraceparent({ traceId: VALID_TID, spanId: VALID_SID, bogus: 1 })).toThrow(TypeError);
            expect(() => formatTraceparent({ version: 255, traceId: VALID_TID, spanId: VALID_SID })).toThrow(RangeError);
            expect(() => formatTraceparent({ traceId: "0".repeat(32), spanId: VALID_SID })).toThrow(TypeError);
            expect(() => formatTraceparent({ traceId: VALID_TID, spanId: "0".repeat(16) })).toThrow(TypeError);
            expect(() => formatTraceparent({ traceId: VALID_TID + "\0", spanId: VALID_SID })).toThrow(TypeError);
        });
    });

    c.fn("parseTracestate", (t) => {
        t.it("parses multi-vendor tracestate", () => {
            expect(parseTracestate("rojo=00f067aa0ba902b7, congo=t61rcWkgMzE")).toEqual([
                ["rojo", "00f067aa0ba902b7"],
                ["congo", "t61rcWkgMzE"],
            ]);
            expect(parseTracestate("")).toEqual([]);
        });

        t.it("rejects invalid tracestate, duplicates, >32 entries, NUL", () => {
            expect(() => parseTracestate("bad_entry")).toThrow(TypeError);
            expect(() => parseTracestate("a=1,a=2")).toThrow(TypeError);
            expect(() => parseTracestate("a=1\0")).toThrow(TypeError);
            const tooMany = Array.from({ length: 33 }, (_, i) => `k${i}=v${i}`).join(",");
            expect(() => parseTracestate(tooMany)).toThrow(RangeError);
        });
    });

    c.fn("formatTracestate", (t) => {
        t.it("formats and roundtrips tracestate", () => {
            const entries = [["rojo", "00f067aa0ba902b7"], ["tenant@vendor", "val-1"]];
            const s = formatTracestate(entries);
            expect(s).toBe("rojo=00f067aa0ba902b7,tenant@vendor=val-1");
            expect(parseTracestate(s)).toEqual(entries);
            expect(formatTracestate([])).toBe("");
        });

        t.it("rejects bad tuples, duplicates, >32 entries, NUL", () => {
            expect(() => formatTracestate("not-an-array")).toThrow(TypeError);
            expect(() => formatTracestate([["a", "1"], ["a", "2"]])).toThrow(TypeError);
            expect(() => formatTracestate([["BAD_UPPER", "1"]])).toThrow(TypeError);
            expect(() => formatTracestate([["a\0", "1"]])).toThrow(TypeError);
            const tooMany = Array.from({ length: 33 }, (_, i) => [`k${i}`, `v${i}`]);
            expect(() => formatTracestate(tooMany)).toThrow(RangeError);
        });
    });

    c.fn("generateTraceId", (t) => {
        t.it("generates unique non-zero 32-char lowercase hex IDs", () => {
            const seen = new Set();
            for (let i = 0; i < 64; i++) {
                const id = generateTraceId();
                expect(id.length).toBe(32);
                expect(/^[0-9a-f]{32}$/.test(id)).toBe(true);
                expect(id === "0".repeat(32)).toBe(false);
                seen.add(id);
            }
            expect(seen.size).toBe(64);
        });
    });

    c.fn("generateSpanId", (t) => {
        t.it("generates unique non-zero 16-char lowercase hex IDs", () => {
            const seen = new Set();
            for (let i = 0; i < 64; i++) {
                const id = generateSpanId();
                expect(id.length).toBe(16);
                expect(/^[0-9a-f]{16}$/.test(id)).toBe(true);
                expect(id === "0".repeat(16)).toBe(false);
                seen.add(id);
            }
            expect(seen.size).toBe(64);
        });
    });

    c.fn("shouldSample", (t) => {
        t.it("deterministic ratio sampling boundaries", () => {
            const lowTid = "00000000000000000000000000000001";
            const highTid = "ffffffffffffffffffffffffffffffff";
            expect(shouldSample(lowTid, 0)).toBe(false);
            expect(shouldSample(highTid, 1)).toBe(true);
            expect(shouldSample(lowTid, 0.5)).toBe(true);
            expect(shouldSample(highTid, 0.5)).toBe(false);
            expect(shouldSample(lowTid, NaN)).toBe(false);
            expect(() => shouldSample("bad", 0.5)).toThrow(TypeError);
        });
    });

    c.fn("histogramBucket", (t) => {
        t.it("works with number[] and Float64Array", () => {
            const bounds = [10, 50, 100];
            expect(histogramBucket(-5, bounds)).toBe(0);
            expect(histogramBucket(10, bounds)).toBe(0);
            expect(histogramBucket(10.1, bounds)).toBe(1);
            expect(histogramBucket(50, bounds)).toBe(1);
            expect(histogramBucket(100, bounds)).toBe(2);
            expect(histogramBucket(1000, bounds)).toBe(3);
            expect(histogramBucket(NaN, bounds)).toBe(3);
            expect(histogramBucket(25, new Float64Array([10, 50, 100]))).toBe(1);
            expect(histogramBucket(5, [])).toBe(0);
        });

        t.it("rejects SharedArrayBuffer and unsorted/non-finite bounds", () => {
            const sab = new SharedArrayBuffer(24);
            const f64 = new Float64Array(sab);
            f64[0] = 1; f64[1] = 2; f64[2] = 3;
            expect(() => histogramBucket(1.5, f64)).toThrow(TypeError);
            expect(() => histogramBucket(1.5, [10, 5])).toThrow(RangeError);
            expect(() => histogramBucket(1.5, [1, NaN])).toThrow(RangeError);
        });
    });
});

m.cls("Tracer", (c) => {
    c.fn("startSpan", (t) => {
        t.it("root and parent propagation from Span, TraceContext, and traceparent string", () => {
            const tracer = new Tracer({
                serviceName: "checkout",
                serviceVersion: "1.2.3",
                scopeName: "dyna.test",
                scopeVersion: "0.1.0",
                resource: { "deployment.environment": "test", "host.cpu": 8 },
            });

            const root = tracer.startSpan("http.request", {
                kind: SpanKind.SERVER,
                attributes: { "http.method": "POST", "http.status_code": 200, "http.tls": true, "http.latency_ms": 12.5 },
                startTimeUnixNano: 1700000000000000000n,
            });
            expect(root instanceof Span).toBe(true);
            expect(root.parentSpanId).toBe(null);
            expect(root.kind).toBe(SpanKind.SERVER);
            expect(root.sampled).toBe(true);
            expect(root.ended).toBe(false);
            expect(root.statusCode).toBe(SpanStatus.UNSET);

            const childFromSpan = tracer.startSpan("db.query", { parent: root, kind: SpanKind.CLIENT });
            expect(childFromSpan.traceId).toBe(root.traceId);
            expect(childFromSpan.parentSpanId).toBe(root.spanId);
            expect(childFromSpan.spanId !== root.spanId).toBe(true);

            const tpStr = childFromSpan.traceparent();
            const parsedTp = parseTraceparent(tpStr);
            expect(parsedTp.traceId).toBe(root.traceId);
            expect(parsedTp.spanId).toBe(childFromSpan.spanId);

            const childFromStr = tracer.startSpan("cache.get", { parent: tpStr });
            expect(childFromStr.traceId).toBe(root.traceId);
            expect(childFromStr.parentSpanId).toBe(childFromSpan.spanId);

            const childFromCtx = tracer.startSpan("rpc.call", { parent: parsedTp });
            expect(childFromCtx.traceId).toBe(root.traceId);
            expect(childFromCtx.parentSpanId).toBe(childFromSpan.spanId);

            expect(tracer.spanCount).toBe(4);
            expect(tracer.spans().length).toBe(4);
        });

        t.it("Span methods, events, recordException, toJSON null-proto, and end immutability", () => {
            const tracer = new Tracer({ serviceName: "svc" });
            const sp = tracer.startSpan("work", { startTimeUnixNano: 1000n });
            sp.setAttribute("a", "str")
              .setAttribute("b", true)
              .setAttribute("c", 42)
              .setAttribute("d", 3.25)
              .setAttribute("__proto__", "safe-val")
              .setAttributes({ k1: "v1", k2: 99n })
              .addEvent("checkpoint", { step: 1 }, 2000n)
              .recordException(new RangeError("boom"))
              .setStatus(SpanStatus.ERROR, "failed");

            sp.end(3000n);
            expect(sp.ended).toBe(true);
            expect(sp.statusCode).toBe(SpanStatus.ERROR);
            expect(sp.statusMessage).toBe("failed");

            // Post-end mutations are no-ops.
            sp.setAttribute("after", "ignored");
            sp.setStatus(SpanStatus.OK, "ignored");
            sp.end(9999n);
            expect(sp.statusCode).toBe(SpanStatus.ERROR);

            const j = sp.toJSON();
            expect(Object.getPrototypeOf(j.attributes)).toBe(null);
            expect(j.attributes["__proto__"]).toBe("safe-val");
            expect(j.attributes.a).toBe("str");
            expect(j.attributes.b).toBe(true);
            expect(j.attributes.c).toBe(42);
            expect(j.attributes.d).toBe(3.25);
            expect(j.attributes.after).toBe(undefined);
            expect(j.startTimeUnixNano).toBe(1000n);
            expect(j.endTimeUnixNano).toBe(3000n);
            expect(j.events.length).toBe(2);
            expect(j.events[0].name).toBe("checkpoint");
            expect(Object.getPrototypeOf(j.events[0].attributes)).toBe(null);
            expect(j.events[1].name).toBe("exception");
            expect(j.events[1].attributes["exception.type"]).toBe("RangeError");
            expect(j.events[1].attributes["exception.message"]).toBe("boom");
        });

        t.it("encodeOTLP, maxSpans cap, and clear", () => {
            const tracer = new Tracer({ serviceName: "capped", maxSpans: 2 });
            const s1 = tracer.startSpan("s1");
            const s2 = tracer.startSpan("s2");
            const s3 = tracer.startSpan("s3");
            s1.end(); s2.end(); s3.end();
            expect(tracer.spanCount).toBe(2);

            const bytes = tracer.encodeOTLP();
            expect(bytes instanceof Uint8Array).toBe(true);
            expect(bytes.length > 0).toBe(true);
            const top = parseProtoFields(bytes);
            expect(top.some((f) => f.field === 1 && f.wire === 2)).toBe(true);

            tracer.clear();
            expect(tracer.spanCount).toBe(0);
            expect(tracer.spans()).toEqual([]);
            // Detached Span handle still works safely after clear().
            expect(s1.name).toBe("s1");
            expect(s1.traceparent().length).toBe(55);
        });
    });
});

m.cls("Meter", (c) => {
    c.fn("instruments", (t) => {
        t.it("counter, gauge, histogram, encodeOTLP, reset", () => {
            const meter = new Meter({
                serviceName: "billing",
                scopeName: "billing.metrics",
                maxMetrics: 4,
            });
            const reqs = meter.counter("http.requests", { description: "Total requests", unit: "1" });
            reqs.add(1, { route: "/pay" });
            reqs.add(4);

            const mem = meter.gauge("process.memory", { unit: "By" });
            mem.record(1024 * 1024, { pool: "heap" });
            mem.record(2048 * 1024);

            const lat = meter.histogram("http.duration", {
                bounds: new Float64Array([10, 50, 100]),
                unit: "ms",
            });
            lat.record(5, { route: "/pay" });
            lat.record(25);
            lat.record(250);

            expect(meter.metricCount).toBe(3);

            const bytes = meter.encodeOTLP();
            expect(bytes instanceof Uint8Array).toBe(true);
            expect(bytes.length > 0).toBe(true);
            const top = parseProtoFields(bytes);
            expect(top.some((f) => f.field === 1 && f.wire === 2)).toBe(true);

            // Enforce maxMetrics cap.
            meter.counter("extra.ok");
            expect(meter.metricCount).toBe(4);
            expect(() => meter.counter("extra.overflow")).toThrow(RangeError);

            // Reject negative counter values and non-finite inputs.
            expect(() => reqs.add(-1)).toThrow(RangeError);
            expect(() => mem.record(NaN)).toThrow(RangeError);
            expect(() => lat.record(Infinity)).toThrow(RangeError);

            // Reset clears metrics; reusing handle re-attaches cleanly.
            meter.reset();
            expect(meter.metricCount).toBe(0);
            reqs.add(2);
            expect(meter.metricCount).toBe(1);
        });
    });
});

m.cls("OTelLogger", (c) => {
    c.fn("emit", (t) => {
        t.it("emits correlated logs, encodes OTLP, respects maxLogs and clear", () => {
            const tracer = new Tracer({ serviceName: "api" });
            const span = tracer.startSpan("handle");
            const logger = new OTelLogger({
                serviceName: "api",
                scopeName: "api.log",
                maxLogs: 2,
            });

            logger.emit(Severity.INFO, "request started", {
                span,
                attributes: { user: "alice", attempt: 1 },
                timeUnixNano: 1700000001000000000n,
            });
            logger.emit(Severity.ERROR, "db timeout", {
                severityText: "ERR_CUSTOM",
                traceId: span.traceId,
                spanId: span.spanId,
                traceFlags: 1,
            });
            // Third log is dropped cleanly at maxLogs=2.
            logger.emit(Severity.WARN, "dropped");

            expect(logger.logCount).toBe(2);
            const bytes = logger.encodeOTLP();
            expect(bytes instanceof Uint8Array).toBe(true);
            expect(bytes.length > 0).toBe(true);
            const top = parseProtoFields(bytes);
            expect(top.some((f) => f.field === 1 && f.wire === 2)).toBe(true);

            logger.clear();
            expect(logger.logCount).toBe(0);
        });
    });
});

m.cls("OTLP_HTTP_Export", (c) => {
    c.fn("loopback", (t) => {
        t.it("POSTs OTLP/Protobuf traces, metrics, and logs over dyna:http", async () => {
            const received = [];
            const app = new App({ host: "127.0.0.1", port: 0, compress: false });
            const handleOtlp = async (req) => {
                const reader = req.body.getReader();
                let total = 0;
                for (;;) {
                    const { done, value } = await reader.read();
                    if (done) break;
                    total += value.byteLength;
                }
                received.push({
                    path: req.path,
                    ctype: req.headers["content-type"],
                    bytes: total,
                });
                return { ok: true };
            };
            app.post("/v1/traces", handleOtlp, { streamBody: true });
            app.post("/v1/metrics", handleOtlp, { streamBody: true });
            app.post("/v1/logs", handleOtlp, { streamBody: true });
            app.start();

            try {
                const port = app.port;
                const tracer = new Tracer({ serviceName: "e2e-svc" });
                const sp = tracer.startSpan("GET /items", { kind: SpanKind.SERVER });
                sp.setAttribute("http.status_code", 200);
                sp.end();
                const tracePayload = tracer.encodeOTLP();

                const meter = new Meter({ serviceName: "e2e-svc" });
                meter.counter("e2e.hits").add(3);
                const metricPayload = meter.encodeOTLP();

                const logger = new OTelLogger({ serviceName: "e2e-svc" });
                logger.emit(Severity.INFO, "exported", { span: sp });
                const logPayload = logger.encodeOTLP();

                const r1 = await fetch(`http://127.0.0.1:${port}/v1/traces`, {
                    method: "POST",
                    headers: { "content-type": "application/x-protobuf" },
                    body: tracePayload,
                });
                expect(r1.status).toBe(200);

                const r2 = await fetch(`http://127.0.0.1:${port}/v1/metrics`, {
                    method: "POST",
                    headers: { "content-type": "application/x-protobuf" },
                    body: metricPayload,
                });
                expect(r2.status).toBe(200);

                const r3 = await fetch(`http://127.0.0.1:${port}/v1/logs`, {
                    method: "POST",
                    headers: { "content-type": "application/x-protobuf" },
                    body: logPayload,
                });
                expect(r3.status).toBe(200);

                expect(received.length).toBe(3);
                expect(received[0].path).toBe("/v1/traces");
                expect(received[0].ctype).toBe("application/x-protobuf");
                expect(received[0].bytes).toBe(tracePayload.length);
                expect(received[1].bytes).toBe(metricPayload.length);
                expect(received[2].bytes).toBe(logPayload.length);
            } finally {
                app.close();
            }
        });
    });
});

m.cls("Adversarial", (c) => {
    c.fn("traps", (t) => {
        t.it("unknown options, NUL bytes, SAB, hostile getters/Proxies, GC survival", () => {
            expect(() => new Span()).toThrow(TypeError);
            expect(() => new Tracer({ bogus: 1 })).toThrow(TypeError);
            expect(() => new Meter({ bogus: 1 })).toThrow(TypeError);
            expect(() => new OTelLogger({ bogus: 1 })).toThrow(TypeError);

            const tracer = new Tracer({ serviceName: "adv" });
            expect(() => tracer.startSpan("x", { bogus: 1 })).toThrow(TypeError);
            expect(() => tracer.startSpan("bad\0name")).toThrow(TypeError);

            const meter = new Meter();
            expect(() => meter.counter("c", { bogus: 1 })).toThrow(TypeError);
            expect(() => meter.gauge("g", { bogus: 1 })).toThrow(TypeError);
            expect(() => meter.histogram("h", { bogus: 1 })).toThrow(TypeError);
            const sab = new SharedArrayBuffer(16);
            expect(() => meter.histogram("h", { bounds: new Float64Array(sab) })).toThrow(TypeError);

            const logger = new OTelLogger();
            expect(() => logger.emit(Severity.INFO, "ok", { bogus: 1 })).toThrow(TypeError);
            expect(() => logger.emit(99, "bad-sev")).toThrow(RangeError);

            // Hostile getter / Proxy traps propagate cleanly without crash or leak.
            const boom = new Error("hostile-getter");
            const hostileOpts = Object.defineProperty({}, "serviceName", {
                enumerable: true,
                get() { throw boom; },
            });
            expect(() => new Tracer(hostileOpts)).toThrow("hostile-getter");

            const hostileAttrs = new Proxy({ a: 1 }, {
                get() { throw new Error("proxy-trap"); },
            });
            const sp = tracer.startSpan("proxy-test");
            expect(() => sp.setAttributes(hostileAttrs)).toThrow("proxy-trap");

            const hostileValueOf = { valueOf() { throw new Error("bad-valueOf"); } };
            expect(() => shouldSample(generateTraceId(), hostileValueOf)).toThrow("bad-valueOf");

            // GC churn survival: create & drop many objects, keep one live span & counter.
            let liveSpan = tracer.startSpan("survivor");
            let liveCounter = meter.counter("survivor.c");
            for (let i = 0; i < 200; i++) {
                const tr = new Tracer({ serviceName: "tmp-" + i });
                const s = tr.startSpan("tmp");
                s.setAttribute("i", i);
                s.end();
                tr.encodeOTLP();
            }
            liveSpan.setAttribute("alive", true);
            liveSpan.end();
            liveCounter.add(7);
            expect(liveSpan.ended).toBe(true);
            expect(meter.encodeOTLP().length > 0).toBe(true);
        });

        t.it("reentrancy regressions: recordException, addEvent, makeInstrument, formatTracestate, TOCTOU", () => {
            const tracer = new Tracer({ serviceName: "reent" });

            // 1. Hostile err.message getter calling span.addEvent() 6 times during recordException().
            const sp1 = tracer.startSpan("reent-exc");
            const hostileErr = {
                name: "ReentError",
                get message() {
                    for (let i = 0; i < 6; i++)
                        sp1.addEvent("nested-" + i, { idx: i });
                    return "boom-after-reent";
                },
                stack: "stack-line",
            };
            sp1.recordException(hostileErr);
            const j1 = sp1.toJSON();
            expect(j1.events.length).toBe(7);
            expect(j1.events[6].name).toBe("exception");
            expect(j1.events[6].attributes["exception.type"]).toBe("ReentError");
            expect(j1.events[6].attributes["exception.message"]).toBe("boom-after-reent");

            // Hostile err.message getter calling span.end() during recordException() drops exception cleanly.
            const sp1b = tracer.startSpan("reent-exc-end");
            sp1b.recordException({
                name: "EndErr",
                get message() {
                    sp1b.end();
                    return "late";
                },
            });
            expect(sp1b.toJSON().events.length).toBe(0);

            // 2. Hostile attrs getter calling span.addEvent() during span.addEvent().
            const sp2 = tracer.startSpan("reent-ev");
            const hostileEvAttrs = Object.defineProperty({}, "k", {
                enumerable: true,
                get() {
                    for (let i = 0; i < 6; i++)
                        sp2.addEvent("inner-" + i);
                    return "outer-val";
                },
            });
            sp2.addEvent("outer", hostileEvAttrs);
            const j2 = sp2.toJSON();
            expect(j2.events.length).toBe(7);
            expect(j2.events[6].name).toBe("outer");
            expect(j2.events[6].attributes.k).toBe("outer-val");

            // 3. Hostile opts getter calling meter.counter() / meter.reset() when maxMetrics: 1.
            const mFill = new Meter({ maxMetrics: 1 });
            const fillOpts = Object.defineProperty({}, "description", {
                enumerable: true,
                get() {
                    mFill.counter("sneaky");
                    return "desc";
                },
            });
            expect(() => mFill.counter("outer", fillOpts)).toThrow(RangeError);
            expect(mFill.metricCount).toBe(1);

            const mReset = new Meter({ maxMetrics: 1 });
            const resetOpts = Object.defineProperty({}, "description", {
                enumerable: true,
                get() {
                    mReset.reset();
                    return "desc";
                },
            });
            const cAfterReset = mReset.counter("fresh", resetOpts);
            expect(mReset.metricCount).toBe(1);
            cAfterReset.add(5);
            expect(mReset.metricCount).toBe(1);

            // 4. formatTracestate with Proxy element mutating outer array.
            const outer = [];
            const mutProxy = new Proxy(["a", "1"], {
                get(target, prop, recv) {
                    if (prop === "0") {
                        for (let i = 0; i < 20; i++)
                            outer.push(["extra" + i, "v"]);
                    }
                    return Reflect.get(target, prop, recv);
                },
            });
            outer.push(mutProxy, ["b", "2"]);
            expect(formatTracestate(outer)).toBe("a=1,b=2");

            // 5. Hostile getter TOCTOU on Span.setAttributes and Meter.reset() in add/record.
            const sp3 = tracer.startSpan("toctou-attrs");
            const endingAttrs = Object.defineProperty({}, "a", {
                enumerable: true,
                get() {
                    sp3.end();
                    return "should-not-stick";
                },
            });
            sp3.setAttributes(endingAttrs);
            expect(sp3.ended).toBe(true);
            expect(sp3.toJSON().attributes.a).toBe(undefined);

            const mToctou = new Meter({ maxMetrics: 2 });
            const ctr = mToctou.counter("reattach.c");
            const resettingAttrs = Object.defineProperty({}, "k", {
                enumerable: true,
                get() {
                    mToctou.reset();
                    return "v";
                },
            });
            ctr.add(3, resettingAttrs);
            expect(mToctou.metricCount).toBe(1);
        });

        t.it("strict numeric/bigint validation, duplicate bounds, and partial log trace correlation", () => {
            const tracer = new Tracer({ serviceName: "strict" });
            const maxU64 = (1n << 64n) - 1n;

            // Valid u64 BigInt boundaries accepted.
            const sMin = tracer.startSpan("ts-min", { startTimeUnixNano: 0n });
            sMin.end(maxU64);
            expect(sMin.toJSON().startTimeUnixNano).toBe(0n);
            expect(sMin.toJSON().endTimeUnixNano).toBe(maxU64);

            // Out-of-range BigInt timestamps throw RangeError.
            expect(() => tracer.startSpan("neg", { startTimeUnixNano: -1n })).toThrow(RangeError);
            expect(() => tracer.startSpan("hi", { startTimeUnixNano: 1n << 64n })).toThrow(RangeError);
            expect(() => tracer.startSpan("wrap", { startTimeUnixNano: -(1n << 64n) + 1n })).toThrow(RangeError);
            expect(() => tracer.startSpan("frac", { startTimeUnixNano: 1.9 })).toThrow(RangeError);

            // BigInt attribute range and safe/unsafe int64 toJSON conversion.
            const sAttr = tracer.startSpan("bi-attr");
            sAttr.setAttribute("safe", 42n);
            sAttr.setAttribute("big", (1n << 62n));
            expect(() => sAttr.setAttribute("too-big", 1n << 63n)).toThrow(RangeError);
            expect(() => sAttr.setAttribute("too-small", -(1n << 63n) - 1n)).toThrow(RangeError);
            const ja = sAttr.toJSON().attributes;
            expect(ja.safe).toBe(42);
            expect(ja.big).toBe(1n << 62n);

            // Strict integer validation for kind, status, severity, version, traceFlags.
            expect(() => tracer.startSpan("k1", { kind: NaN })).toThrow(RangeError);
            expect(() => tracer.startSpan("k2", { kind: 1.9 })).toThrow(RangeError);
            expect(() => sAttr.setStatus(NaN)).toThrow(RangeError);
            expect(() => sAttr.setStatus(1.9)).toThrow(RangeError);
            const logger = new OTelLogger({ serviceName: "strict" });
            expect(() => logger.emit(NaN, "x")).toThrow(RangeError);
            expect(() => logger.emit(1.9, "x")).toThrow(RangeError);
            expect(() => logger.emit(Severity.INFO, "x", { traceFlags: 1.5 })).toThrow(RangeError);
            expect(() => formatTraceparent({
                version: 0.5,
                traceId: "4bf92f3577b34da6a3ce929d0e0e4736",
                spanId: "00f067aa0ba902b7",
            })).toThrow(RangeError);
            expect(() => formatTraceparent({
                traceId: "4bf92f3577b34da6a3ce929d0e0e4736",
                spanId: "00f067aa0ba902b7",
                traceFlags: NaN,
            })).toThrow(RangeError);

            // Duplicate histogram bounds throw RangeError (both Array and Float64Array).
            expect(() => histogramBucket(1, [1, 1])).toThrow(RangeError);
            expect(() => histogramBucket(1, new Float64Array([1, 1]))).toThrow(RangeError);
            const meter = new Meter();
            expect(() => meter.histogram("dup", { bounds: [1, 1] })).toThrow(RangeError);

            // Partial trace correlation in OTelLogger.emit: traceId only must not emit empty spanId (field 10).
            const logPartial = new OTelLogger({ serviceName: "partial" });
            logPartial.emit(Severity.INFO, "trace-only", { traceId: "4bf92f3577b34da6a3ce929d0e0e4736" });
            const encoded = logPartial.encodeOTLP();
            const rl = parseProtoFields(encoded).find((f) => f.field === 1);
            const sl = parseProtoFields(rl.bytes).find((f) => f.field === 2);
            const lr = parseProtoFields(sl.bytes).find((f) => f.field === 2);
            const lrFields = parseProtoFields(lr.bytes);
            expect(lrFields.some((f) => f.field === 9 && f.bytes.length === 16)).toBe(true);
            expect(lrFields.some((f) => f.field === 10)).toBe(false);
        });
    });
});

await m.run();
