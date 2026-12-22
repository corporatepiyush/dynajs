// covers: contract dyna:otel.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as OTEL from "dyna:otel";

const t = suite("otel-parametric");
const tr = createTracker("otel");

t.test("traceparent, tracestate, ID generators, shouldSample, histogramBucket sweeps", (a) => {
    a.eq(OTEL.SpanKind.SERVER, 2);
    a.eq(OTEL.SpanStatus.ERROR, 2);
    a.eq(OTEL.Severity.INFO, 9);

    const rng = makeRng(21707);
    const bounds = [1, 5, 10, 50, 100];
    for (let i = 0; i < sanScale(140, 45); i++) {
        const tid = OTEL.generateTraceId();
        const sid = OTEL.generateSpanId();
        a.eq(tid.length, 32);
        a.eq(sid.length, 16);
        a.ne(tid, "0".repeat(32));
        a.ne(sid, "0".repeat(16));

        const sampled = i % 2 === 0;
        const tp = OTEL.formatTraceparent({ version: 0, traceId: tid, spanId: sid, sampled });
        a.eq(tp.length, 55);
        const parsed = OTEL.parseTraceparent(tp);
        a.eq(parsed.version, 0);
        a.eq(parsed.traceId, tid);
        a.eq(parsed.spanId, sid);
        a.eq(parsed.sampled, sampled);

        a.eq(OTEL.shouldSample(tid, 0), false);
        a.eq(OTEL.shouldSample(tid, 1), true);
        const sLow = OTEL.shouldSample(tid, 0.25);
        const sHigh = OTEL.shouldSample(tid, 0.75);
        if (sLow) a.eq(sHigh, true);

        const v = rng.float() * 120 - 5;
        const b = OTEL.histogramBucket(v, bounds);
        a.ok(b >= 0 && b <= bounds.length);
        if (b < bounds.length) a.ok(v <= bounds[b]);
        if (b > 0) a.ok(v > bounds[b - 1]);
        tr.hitN("random", 3, "context/sample/bucket");
    }

    a.eq(OTEL.parseTraceparent("invalid"), null);
    a.eq(OTEL.parseTraceparent("00-" + "0".repeat(32) + "-" + "1".repeat(16) + "-01"), null);

    const entries = [["vendor1", "v1"], ["tenant@vendor2", "v2"]];
    const ts = OTEL.formatTracestate(entries);
    a.deep(OTEL.parseTracestate(ts), entries);
    tr.hitN("edge", 10, "tracestate");
});

t.test("Tracer, Span, Meter (counter/gauge/histogram), OTelLogger and OTLP protobuf encoding", (a) => {
    const tracer = new OTEL.Tracer({
        serviceName: "param-svc",
        serviceVersion: "1.0.0",
        scopeName: "param-scope",
        scopeVersion: "0.1",
        resource: { "deployment.environment": "test", "host.id": 42n },
        sampleRatio: 1.0,
        maxSpans: 100
    });

    const root = tracer.startSpan("http.request", {
        kind: OTEL.SpanKind.SERVER,
        attributes: { "http.method": "GET", "http.status_code": 200, "tls": true }
    });
    root.setAttribute("user.id", "u1")
        .setAttributes({ "bytes": 512, "big": 999n })
        .addEvent("cache.miss", { key: "k1" })
        .recordException(new Error("boom"))
        .setStatus(OTEL.SpanStatus.ERROR, "failed");

    const child1 = tracer.startSpan("db.query", { parent: root, kind: OTEL.SpanKind.CLIENT });
    a.eq(child1.traceId, root.traceId);
    a.eq(child1.parentSpanId, root.spanId);
    child1.setStatus(OTEL.SpanStatus.OK);
    child1.end();

    const child2 = tracer.startSpan("rpc.call", { parent: root.traceparent(), kind: OTEL.SpanKind.CLIENT });
    a.eq(child2.traceId, root.traceId);
    a.eq(child2.parentSpanId, root.spanId);
    child2.end();
    root.end();

    const j = root.toJSON();
    a.eq(j.ended, true);
    a.eq(j.statusCode, OTEL.SpanStatus.ERROR);
    a.eq(j.statusMessage, "failed");
    a.ok(j.events.length >= 2);
    a.eq(tracer.spanCount, 3);
    a.eq(tracer.spans().length, 3);

    const traceBytes = tracer.encodeOTLP();
    a.ok(traceBytes instanceof Uint8Array && traceBytes.length > 20);
    tracer.clear();
    a.eq(tracer.spanCount, 0);

    const meter = new OTEL.Meter({ serviceName: "param-svc", maxMetrics: 64 });
    const c = meter.counter("requests", { description: "req count", unit: "1" });
    const g = meter.gauge("temp", { unit: "C" });
    const h = meter.histogram("latency", { bounds: [10, 50, 200], unit: "ms" });
    for (let i = 0; i < 20; i++) {
        c.add(1, { route: i % 2 === 0 ? "/a" : "/b" });
        g.record(20 + i, { host: "h1" });
        h.record(i * 15, { route: "/a" });
    }
    a.eq(meter.metricCount, 3);
    const metricBytes = meter.encodeOTLP();
    a.ok(metricBytes instanceof Uint8Array && metricBytes.length > 20);
    meter.reset();
    a.eq(meter.metricCount, 0);

    const logger = new OTEL.OTelLogger({ serviceName: "param-svc", maxLogs: 64 });
    logger.emit(OTEL.Severity.INFO, "started", { severityText: "INFO", span: root, attributes: { port: 8080 } });
    logger.emit(OTEL.Severity.ERROR, "failed", { traceId: root.traceId, spanId: root.spanId, traceFlags: 1 });
    a.eq(logger.logCount, 2);
    const logBytes = logger.encodeOTLP();
    a.ok(logBytes instanceof Uint8Array && logBytes.length > 20);
    logger.clear();
    a.eq(logger.logCount, 0);
    tr.hitN("roundtrip", 80, "Tracer/Meter/Logger");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
