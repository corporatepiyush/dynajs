// covers: integration dyna:otel.Tracer dyna:otel.Meter dyna:otel.OTelLogger -- real OpenTelemetry Collector OTLP/HTTP protobuf interop
import {
    Tracer,
    Meter,
    OTelLogger,
    SpanKind,
    SpanStatus,
    Severity,
    parseTraceparent,
    generateTraceId,
    generateSpanId,
} from "dyna:otel";
import { fetch } from "dyna:http";
import { Proto } from "dyna:protobuf";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 (or run docker/interop-test.sh) for live OpenTelemetry Collector interop";

const OTEL_URL = sys.getEnv("DYNA_INTEROP_OTEL_URL") ||
    `http://127.0.0.1:${sys.getEnv("DYNA_INTEROP_OTEL_PORT") || "14318"}`;

// OTLP Export*ServiceResponse schemas (field 1 = partial_success)
const TraceRespSchema = {
    fields: [{
        name: "partialSuccess",
        number: 1,
        type: "message",
        message: {
            fields: [
                { name: "rejectedSpans", number: 1, type: "int64" },
                { name: "errorMessage", number: 2, type: "string" },
            ],
        },
    }],
};

const MetricsRespSchema = {
    fields: [{
        name: "partialSuccess",
        number: 1,
        type: "message",
        message: {
            fields: [
                { name: "rejectedDataPoints", number: 1, type: "int64" },
                { name: "errorMessage", number: 2, type: "string" },
            ],
        },
    }],
};

const LogsRespSchema = {
    fields: [{
        name: "partialSuccess",
        number: 1,
        type: "message",
        message: {
            fields: [
                { name: "rejectedLogRecords", number: 1, type: "int64" },
                { name: "errorMessage", number: 2, type: "string" },
            ],
        },
    }],
};

async function postOtlp(path, payload) {
    const res = await fetch(`${OTEL_URL}${path}`, {
        method: "POST",
        headers: { "Content-Type": "application/x-protobuf" },
        body: payload,
    });
    const bytes = new Uint8Array(await res.arrayBuffer());
    return { status: res.status, bytes };
}

const t = suite("interop_otel");

t.test("OTLP Traces: parent/child/traceparent hierarchy, events, exceptions, error status, rich attributes, 100-span burst", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const tracer = new Tracer({
        serviceName: "dyna-interop-service",
        serviceVersion: "2.0.0",
        scopeName: "dyna.interop.tracer",
        scopeVersion: "1.2.3",
        resource: {
            "deployment.environment": "interop-deep",
            "service.instance.id": `pid-${sys.pid()}`,
            "host.cpus": 8,
            "telemetry.dyna": true,
        },
    });

    // 1. Parent + child + traceparent-propagated grandchild with rich attributes, events, and error status
    const root = tracer.startSpan("http.server.request", {
        kind: SpanKind.SERVER,
        attributes: {
            "http.request.method": "POST",
            "url.path": "/api/v2/orders",
            "http.response.status_code": 201,
            "order.total_usd": 149.95,
            "order.id_u64": 9007199254740993n,
            "order.express": true,
            "order.retry": false,
        },
    });
    root.addEvent("auth.verified", { "auth.scheme": "bearer", "auth.latency_ms": 1.75, "auth.cached": true });
    root.setAttribute("http.user_agent", "dynajs-interop/2.0");

    const dbSpan = tracer.startSpan("postgresql.query", {
        parent: root,
        kind: SpanKind.CLIENT,
        attributes: {
            "db.system": "postgresql",
            "db.operation.name": "INSERT",
            "db.rows_affected": 3,
        },
    });
    a.eq(dbSpan.traceId, root.traceId, "child shares root traceId");
    a.eq(dbSpan.parentSpanId, root.spanId, "child parentSpanId equals root spanId");
    dbSpan.setStatus(SpanStatus.OK);
    dbSpan.end();

    // Propagate via W3C traceparent string to a grandchild span that records an exception and ERROR status
    const tp = root.traceparent();
    const parsedTp = parseTraceparent(tp);
    a.ok(parsedTp !== null, "traceparent parses cleanly");
    a.eq(parsedTp.traceId, root.traceId);
    a.eq(parsedTp.spanId, root.spanId);

    const errSpan = tracer.startSpan("payment.charge", {
        parent: tp,
        kind: SpanKind.CLIENT,
        attributes: { "payment.provider": "stripe", "payment.attempt": 2 },
    });
    a.eq(errSpan.traceId, root.traceId, "grandchild via traceparent shares traceId");
    a.eq(errSpan.parentSpanId, root.spanId, "grandchild parentSpanId matches traceparent");
    errSpan.addEvent("retry.scheduled", { "retry.backoff_ms": 250 });
    errSpan.recordException(new Error("upstream gateway timeout after 5000ms"));
    errSpan.setStatus(SpanStatus.ERROR, "upstream gateway timeout after 5000ms");
    errSpan.end();

    const prodSpan = tracer.startSpan("events.publish", {
        parent: root,
        kind: SpanKind.PRODUCER,
        attributes: { "messaging.system": "nats", "messaging.destination.name": "orders.created" },
    });
    prodSpan.end();

    const consSpan = tracer.startSpan("events.consume", {
        parent: prodSpan,
        kind: SpanKind.CONSUMER,
        attributes: { "messaging.system": "nats", "messaging.operation": "process" },
    });
    consSpan.setStatus(SpanStatus.OK);
    consSpan.end();

    root.setStatus(SpanStatus.OK);
    root.end();

    a.eq(tracer.spanCount, 5, "5 structured spans buffered");
    const structuredPayload = tracer.encodeOTLP();
    a.ok(structuredPayload instanceof Uint8Array && structuredPayload.length > 0);

    const res1 = await postOtlp("/v1/traces", structuredPayload);
    a.eq(res1.status, 200, "OTLP /v1/traces structured batch returned 200 OK");
    if (res1.bytes.length > 0) {
        const decoded = Proto.decode(res1.bytes, TraceRespSchema);
        const rejected = Number(decoded.partialSuccess?.rejectedSpans ?? 0n);
        a.eq(rejected, 0, `zero rejected spans in structured batch (err=${decoded.partialSuccess?.errorMessage || ""})`);
    }

    // 2. 100-span batch burst
    tracer.clear();
    a.eq(tracer.spanCount, 0, "tracer cleared");

    const batchRoot = tracer.startSpan("batch.root", { kind: SpanKind.INTERNAL });
    const kinds = [SpanKind.INTERNAL, SpanKind.SERVER, SpanKind.CLIENT, SpanKind.PRODUCER, SpanKind.CONSUMER];
    for (let i = 0; i < 99; i++) {
        const sp = tracer.startSpan(`batch.worker.${i}`, {
            parent: batchRoot,
            kind: kinds[i % kinds.length],
            attributes: {
                "batch.index": i,
                "batch.ratio": i * 0.25,
                "batch.even": (i % 2) === 0,
                "batch.label": `item-${i}`,
                "batch.big": BigInt(i) * 1000000000n,
            },
        });
        if (i % 10 === 0) {
            sp.addEvent("checkpoint", { seq: i });
        }
        if (i % 25 === 0) {
            sp.setStatus(SpanStatus.ERROR, `synthetic error #${i}`);
        } else {
            sp.setStatus(SpanStatus.OK);
        }
        sp.end();
    }
    batchRoot.setStatus(SpanStatus.OK);
    batchRoot.end();

    a.eq(tracer.spanCount, 100, "100 spans buffered in burst");
    const burstPayload = tracer.encodeOTLP();
    a.ok(burstPayload.length > 1000, `100-span OTLP payload substantial (${burstPayload.length} bytes)`);

    const res2 = await postOtlp("/v1/traces", burstPayload);
    a.eq(res2.status, 200, "OTLP /v1/traces 100-span burst returned 200 OK");
    if (res2.bytes.length > 0) {
        const decoded = Proto.decode(res2.bytes, TraceRespSchema);
        const rejected = Number(decoded.partialSuccess?.rejectedSpans ?? 0n);
        a.eq(rejected, 0, `zero rejected spans in 100-span burst (err=${decoded.partialSuccess?.errorMessage || ""})`);
    }
});

t.test("OTLP Metrics: Counter, Gauge, and Histogram with custom buckets and rich attributes", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const meter = new Meter({
        serviceName: "dyna-interop-service",
        serviceVersion: "2.0.0",
        scopeName: "dyna.interop.meter",
        scopeVersion: "1.2.3",
        resource: { "deployment.environment": "interop-deep" },
    });

    // 1. Monotonic Counters across multiple attribute combinations
    const reqCounter = meter.counter("dyna_http_requests_total", {
        description: "Total HTTP requests handled",
        unit: "1",
    });
    reqCounter.add(10, { method: "GET", route: "/health", status: 200 });
    reqCounter.add(5, { method: "GET", route: "/health", status: 200 });
    reqCounter.add(3, { method: "POST", route: "/orders", status: 201 });
    reqCounter.add(1, { method: "POST", route: "/orders", status: 500, retry: true });

    const bytesCounter = meter.counter("dyna_network_tx_bytes_total", {
        description: "Total bytes transmitted",
        unit: "By",
    });
    bytesCounter.add(4096.5, { interface: "eth0" });
    bytesCounter.add(8192.25, { interface: "eth0" });

    // 2. Gauges (positive, negative, floating-point, overwrite last value)
    const tempGauge = meter.gauge("dyna_sensor_celsius", {
        description: "Sensor temperature reading",
        unit: "Cel",
    });
    tempGauge.record(21.5, { zone: "rack-a" });
    tempGauge.record(22.75, { zone: "rack-a" });
    tempGauge.record(-4.25, { zone: "freezer-1" });

    const poolGauge = meter.gauge("dyna_pool_connections", {
        description: "Active DB pool connections",
        unit: "1",
    });
    poolGauge.record(12, { pool: "primary", tls: true });
    poolGauge.record(0, { pool: "replica", tls: false });

    // 3. Histogram with custom explicit bucket boundaries (underflow, exact bounds, middle, overflow)
    const latencyHist = meter.histogram("dyna_request_duration_ms", {
        bounds: [1, 5, 10, 25, 50, 100, 250, 500],
        description: "Request latency distribution",
        unit: "ms",
    });
    const samplesFast = [0.2, 0.9, 1.0, 3.5, 5.0, 9.8, 12.3, 25.0];
    for (const v of samplesFast) {
        latencyHist.record(v, { route: "/fast", cached: true });
    }
    const samplesSlow = [42.0, 75.5, 100.0, 180.0, 499.9, 500.0, 1250.75];
    for (const v of samplesSlow) {
        latencyHist.record(v, { route: "/slow", cached: false });
    }

    a.eq(meter.metricCount, 5, "5 metric instruments registered");
    const metricPayload = meter.encodeOTLP();
    a.ok(metricPayload instanceof Uint8Array && metricPayload.length > 0);

    const res = await postOtlp("/v1/metrics", metricPayload);
    a.eq(res.status, 200, "OTLP /v1/metrics returned 200 OK");
    if (res.bytes.length > 0) {
        const decoded = Proto.decode(res.bytes, MetricsRespSchema);
        const rejected = Number(decoded.partialSuccess?.rejectedDataPoints ?? 0n);
        a.eq(rejected, 0, `zero rejected metric data points (err=${decoded.partialSuccess?.errorMessage || ""})`);
    }
});

t.test("OTLP Logs: all severity levels, trace correlation (span & explicit IDs), structured attributes, 50-record batch", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);

    const tracer = new Tracer({ serviceName: "dyna-interop-service" });
    const activeSpan = tracer.startSpan("log.correlation.root", { kind: SpanKind.SERVER });
    activeSpan.end();

    const logger = new OTelLogger({
        serviceName: "dyna-interop-service",
        serviceVersion: "2.0.0",
        scopeName: "dyna.interop.logger",
        scopeVersion: "1.2.3",
        resource: { "deployment.environment": "interop-deep" },
    });

    // 1. All severity levels (TRACE, DEBUG, INFO, WARN, ERROR, FATAL) with span correlation
    const levels = [
        [Severity.TRACE, "TRACE", "trace-level diagnostic event"],
        [Severity.DEBUG, "DEBUG", "debug-level state dump"],
        [Severity.INFO, "INFO", "info-level request completed"],
        [Severity.WARN, "WARN", "warn-level approaching pool capacity"],
        [Severity.ERROR, "ERROR", "error-level upstream call failed"],
        [Severity.FATAL, "FATAL", "fatal-level unrecoverable fault"],
    ];
    for (const [sev, text, body] of levels) {
        logger.emit(sev, body, {
            severityText: text,
            span: activeSpan,
            attributes: {
                "log.level": text,
                "log.numeric": sev,
                "log.correlated": true,
                "log.weight": sev * 0.5,
                "log.big_id": 123456789012345n,
            },
        });
    }

    // 2. Explicit traceId + spanId + traceFlags correlation
    const extTraceId = generateTraceId();
    const extSpanId = generateSpanId();
    logger.emit(Severity.INFO, "explicit traceId/spanId correlated record", {
        severityText: "INFO",
        traceId: extTraceId,
        spanId: extSpanId,
        traceFlags: 1,
        attributes: { "correlation.mode": "explicit" },
    });

    a.eq(logger.logCount, 7, "7 structured log records buffered");
    const payload1 = logger.encodeOTLP();
    const res1 = await postOtlp("/v1/logs", payload1);
    a.eq(res1.status, 200, "OTLP /v1/logs severity batch returned 200 OK");
    if (res1.bytes.length > 0) {
        const decoded = Proto.decode(res1.bytes, LogsRespSchema);
        const rejected = Number(decoded.partialSuccess?.rejectedLogRecords ?? 0n);
        a.eq(rejected, 0, `zero rejected log records in severity batch (err=${decoded.partialSuccess?.errorMessage || ""})`);
    }

    // 3. 50-record batch burst
    logger.clear();
    a.eq(logger.logCount, 0, "logger cleared");

    const burstSevs = [
        [Severity.DEBUG, "DEBUG"],
        [Severity.INFO, "INFO"],
        [Severity.WARN, "WARN"],
        [Severity.ERROR, "ERROR"],
    ];
    for (let i = 0; i < 50; i++) {
        const [sev, sevText] = burstSevs[i % burstSevs.length];
        logger.emit(sev, `batch log record #${i}: processed item ${i}`, {
            severityText: sevText,
            span: activeSpan,
            attributes: {
                "record.seq": i,
                "record.ok": sev < Severity.ERROR,
                "record.latency_ms": (i + 1) * 1.25,
                "record.tag": `tag-${i % 5}`,
            },
        });
    }

    a.eq(logger.logCount, 50, "50 log records buffered");
    const payload2 = logger.encodeOTLP();
    a.ok(payload2.length > 500, `50-record OTLP log payload substantial (${payload2.length} bytes)`);

    const res2 = await postOtlp("/v1/logs", payload2);
    a.eq(res2.status, 200, "OTLP /v1/logs 50-record burst returned 200 OK");
    if (res2.bytes.length > 0) {
        const decoded = Proto.decode(res2.bytes, LogsRespSchema);
        const rejected = Number(decoded.partialSuccess?.rejectedLogRecords ?? 0n);
        a.eq(rejected, 0, `zero rejected log records in 50-record burst (err=${decoded.partialSuccess?.errorMessage || ""})`);
    }
});

await t.run();
