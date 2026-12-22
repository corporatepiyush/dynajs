/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:otel
/** dyna:otel — OpenTelemetry traces, metrics, and logs with W3C Trace Context propagation
 *  and OTLP/Protobuf v1 binary encoding. */
declare module "dyna:otel" {
    /** Supported OpenTelemetry attribute value types. */
    type AttributeValue = string | boolean | number | bigint;

    /** Map of OpenTelemetry attribute keys to typed values. */
    type AttributeMap = Record<string, AttributeValue>;

    /** Parsed W3C Trace Context traceparent fields. */
    interface TraceContext {
        version: number;
        traceId: string;
        spanId: string;
        traceFlags: number;
        sampled: boolean;
    }

    /** Input fields for formatTraceparent(). */
    interface TraceContextInput {
        version?: number;
        traceId: string;
        spanId: string;
        traceFlags?: number;
        sampled?: boolean;
    }

    /** Frozen OpenTelemetry SpanKind enum (0..5). */
    const SpanKind: Readonly<{
        UNSPECIFIED: 0;
        INTERNAL: 1;
        SERVER: 2;
        CLIENT: 3;
        PRODUCER: 4;
        CONSUMER: 5;
    }>;

    /** Frozen OpenTelemetry SpanStatus code enum (0..2). */
    const SpanStatus: Readonly<{
        UNSET: 0;
        OK: 1;
        ERROR: 2;
    }>;

    /** Frozen OpenTelemetry LogRecord severity number enum. */
    const Severity: Readonly<{
        UNSPECIFIED: 0;
        TRACE: 1;
        DEBUG: 5;
        INFO: 9;
        WARN: 13;
        ERROR: 17;
        FATAL: 21;
    }>;

    /** Event snapshot returned inside Span.toJSON(). */
    interface SpanEventJSON {
        name: string;
        timeUnixNano: bigint;
        attributes: Record<string, AttributeValue>;
    }

    /** Plain-object snapshot returned by Span.toJSON(). */
    interface SpanJSON {
        traceId: string;
        spanId: string;
        parentSpanId: string | null;
        name: string;
        kind: number;
        traceFlags: number;
        sampled: boolean;
        ended: boolean;
        statusCode: number;
        statusMessage: string;
        startTimeUnixNano: bigint;
        endTimeUnixNano: bigint;
        attributes: Record<string, AttributeValue>;
        events: SpanEventJSON[];
    }

    /** Options for new Tracer(opts). */
    interface TracerOptions {
        serviceName?: string;
        serviceVersion?: string;
        scopeName?: string;
        scopeVersion?: string;
        resource?: AttributeMap;
        /** TraceIdRatio sampling probability in [0, 1] (default 1). */
        sampleRatio?: number;
        /** Maximum spans buffered before dropping new recordings (default 4096). */
        maxSpans?: number;
    }

    /** Options for Tracer.startSpan(name, opts). */
    interface StartSpanOptions {
        parent?: Span | TraceContextInput | string | null;
        kind?: number;
        attributes?: AttributeMap;
        startTimeUnixNano?: number | bigint;
    }

    /** Options for new Meter(opts). */
    interface MeterOptions {
        serviceName?: string;
        serviceVersion?: string;
        scopeName?: string;
        scopeVersion?: string;
        resource?: AttributeMap;
        /** Maximum metrics registered on this meter (default 1024). */
        maxMetrics?: number;
    }

    /** Options for Meter.counter() and Meter.gauge(). */
    interface InstrumentOptions {
        description?: string;
        unit?: string;
    }

    /** Options for Meter.histogram(). */
    interface HistogramOptions {
        /** Sorted explicit upper bucket boundaries (default OTel latency buckets). */
        bounds?: number[] | Float64Array;
        description?: string;
        unit?: string;
    }

    /** Monotonic counter instrument created by Meter.counter(). */
    interface OTelCounter {
        add(value: number, attrs?: AttributeMap): void;
    }

    /** Gauge instrument created by Meter.gauge(). */
    interface OTelGauge {
        record(value: number, attrs?: AttributeMap): void;
    }

    /** Explicit-bucket histogram instrument created by Meter.histogram(). */
    interface OTelHistogram {
        record(value: number, attrs?: AttributeMap): void;
    }

    /** Options for new OTelLogger(opts). */
    interface OTelLoggerOptions {
        serviceName?: string;
        serviceVersion?: string;
        scopeName?: string;
        scopeVersion?: string;
        resource?: AttributeMap;
        /** Maximum log records buffered before dropping new recordings (default 4096). */
        maxLogs?: number;
    }

    /** Options for OTelLogger.emit(severity, body, opts). */
    interface LogEmitOptions {
        severityText?: string;
        span?: Span | null;
        traceId?: string;
        spanId?: string;
        traceFlags?: number;
        attributes?: AttributeMap;
        timeUnixNano?: number | bigint;
    }

    /** An OpenTelemetry trace span created by Tracer.startSpan(). */
    class Span {
        readonly traceId: string;
        readonly spanId: string;
        readonly parentSpanId: string | null;
        readonly name: string;
        readonly kind: number;
        readonly traceFlags: number;
        readonly sampled: boolean;
        readonly ended: boolean;
        readonly statusCode: number;
        readonly statusMessage: string;
        /** Sets or overwrites a single attribute on the span; returns this. */
        setAttribute(key: string, value: AttributeValue): this;
        /** Sets multiple attributes from a plain object; returns this. */
        setAttributes(map: AttributeMap): this;
        /** Appends a timestamped event with optional attributes; returns this. */
        addEvent(name: string, attrs?: AttributeMap, timeUnixNano?: number | bigint): this;
        /** Sets the span status code (SpanStatus) and optional description; returns this. */
        setStatus(code: number, message?: string): this;
        /** Records an "exception" event from an Error or value; returns this. */
        recordException(err: unknown): this;
        /** Marks the span ended with an optional end timestamp in nanoseconds. */
        end(endTimeUnixNano?: number | bigint): void;
        /** Formats this span's W3C traceparent header value. */
        traceparent(): string;
        /** Returns a plain-object snapshot with null-prototype attribute maps. */
        toJSON(): SpanJSON;
    }

    /** OpenTelemetry tracer that creates spans and encodes OTLP/Protobuf v1 payloads. */
    class Tracer {
        constructor(opts?: TracerOptions);
        /** Starts a new span, optionally parented to a Span, TraceContext, or traceparent header. */
        startSpan(name: string, opts?: StartSpanOptions): Span;
        /** Returns all buffered spans. */
        spans(): Span[];
        readonly spanCount: number;
        /** Encodes buffered spans as an OTLP ExportTraceServiceRequest protobuf Uint8Array. */
        encodeOTLP(): Uint8Array;
        /** Drops all buffered spans. */
        clear(): void;
    }

    /** OpenTelemetry meter for counters, gauges, and explicit-bucket histograms. */
    class Meter {
        constructor(opts?: MeterOptions);
        /** Registers a monotonic sum counter instrument. */
        counter(name: string, opts?: InstrumentOptions): OTelCounter;
        /** Registers a last-value gauge instrument. */
        gauge(name: string, opts?: InstrumentOptions): OTelGauge;
        /** Registers an explicit-bucket histogram instrument. */
        histogram(name: string, opts?: HistogramOptions): OTelHistogram;
        readonly metricCount: number;
        /** Encodes registered metrics as an OTLP ExportMetricsServiceRequest protobuf Uint8Array. */
        encodeOTLP(): Uint8Array;
        /** Clears all registered metrics from the meter. */
        reset(): void;
    }

    /** OpenTelemetry structured logger with trace correlation and OTLP/Protobuf v1 encoding. */
    class OTelLogger {
        constructor(opts?: OTelLoggerOptions);
        /** Records a log entry with severity (0..24), string body, and optional trace context. */
        emit(severity: number, body: string, opts?: LogEmitOptions): void;
        readonly logCount: number;
        /** Encodes buffered logs as an OTLP ExportLogsServiceRequest protobuf Uint8Array. */
        encodeOTLP(): Uint8Array;
        /** Drops all buffered log records. */
        clear(): void;
    }

    /** Parses a W3C traceparent header, returning null if malformed. */
    function parseTraceparent(header: string): TraceContext | null;
    /** Formats a canonical 55-character lowercase W3C traceparent header. */
    function formatTraceparent(ctx: TraceContextInput): string;
    /** Parses a W3C tracestate header into validated [key, value] tuples. */
    function parseTracestate(header: string): [string, string][];
    /** Formats validated [key, value] tuples into a W3C tracestate header. */
    function formatTracestate(entries: [string, string][]): string;
    /** Generates a cryptographically random non-zero 32-char lowercase hex trace ID. */
    function generateTraceId(): string;
    /** Generates a cryptographically random non-zero 16-char lowercase hex span ID. */
    function generateSpanId(): string;
    /** Evaluates deterministic OTel TraceIdRatio sampling for a 32-char hex traceId. */
    function shouldSample(traceId: string, ratio: number): boolean;
    /** Returns the explicit histogram bucket index for value against sorted bounds. */
    function histogramBucket(value: number, bounds: number[] | Float64Array): number;
}
