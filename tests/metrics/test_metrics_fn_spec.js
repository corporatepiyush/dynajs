// covers: contract dyna:metrics.* -- function-level spec for Metrics counter, gauge, histogram, and Prometheus scrape
import { describeModule, verify } from "dyna:test";
import { Metrics } from "dyna:metrics";

const m = describeModule("dyna:metrics");

function parsePrometheusLines(text) {
    const out = new Map();
    for (const raw of text.split("\n")) {
        const line = raw.trim();
        if (!line || line.startsWith("#")) continue;
        const sp = line.lastIndexOf(" ");
        if (sp <= 0) continue;
        out.set(line.slice(0, sp), Number(line.slice(sp + 1)));
    }
    return out;
}

m.cls("Metrics", (c) => {
    c.beforeEach(() => {
        Metrics.reset();
    });

    c.afterAll(() => {
        Metrics.reset();
    });

    c.fn("counter", (t) => {
        t.it("increments counters by default 1 and explicit positive amounts with labels", (a) => {
            Metrics.counter("http_requests_total");
            Metrics.counter("http_requests_total", 4);
            Metrics.counter("http_requests_total", 2, { method: "GET", status: "200" });
            Metrics.counter("http_requests_total", 3, { method: "GET", status: "200" });
            Metrics.counter("http_requests_total", 0, { method: "POST" });

            const text = Metrics.scrape();
            a.expect(text).toContain("# TYPE http_requests_total counter");
            const vals = parsePrometheusLines(text);
            a.expect(vals.get("http_requests_total")).toBe(5);
            a.expect(vals.get("http_requests_total{method=\"GET\",status=\"200\"}")).toBe(5);
            a.expect(vals.get("http_requests_total{method=\"POST\"}")).toBe(0);
        });

        t.it("escapes quotes, backslashes, and newlines in label values", (a) => {
            Metrics.counter("esc_total", 1, { msg: "a\"b\\c\nd" });
            const text = Metrics.scrape();
            a.expect(text).toContain("esc_total{msg=\"a\\\"b\\\\c\\nd\"} 1");
        });

        t.it("rejects negative, NaN, Infinity increments, invalid names, and hostile args", (a) => {
            a.throws(() => Metrics.counter("bad_neg", -1), RangeError);
            a.throws(() => Metrics.counter("bad_nan", NaN), RangeError);
            a.throws(() => Metrics.counter("bad_inf", Infinity), RangeError);
            a.throws(() => Metrics.counter("bad\0name", 1));
            a.throws(() => Metrics.counter("", 1));

            verify.hostileArgs(a, (x) => Metrics.counter(x, 1));
            verify.prototypeIntegrity(a, () => {
                Metrics.counter("proto_cnt", 1, { k: "v" });
            });
        });
    });

    c.fn("gauge", (t) => {
        t.it("sets positive, zero, and negative floating-point gauge values and overwrites prior state", (a) => {
            Metrics.gauge("cpu_temp", 42.5, { core: "0" });
            a.expect(parsePrometheusLines(Metrics.scrape()).get("cpu_temp{core=\"0\"}")).toBe(42.5);

            Metrics.gauge("cpu_temp", -10.25, { core: "0" });
            a.expect(parsePrometheusLines(Metrics.scrape()).get("cpu_temp{core=\"0\"}")).toBe(-10.25);

            Metrics.gauge("cpu_temp", 0, { core: "0" });
            const text = Metrics.scrape();
            a.expect(text).toContain("# TYPE cpu_temp gauge");
            a.expect(parsePrometheusLines(text).get("cpu_temp{core=\"0\"}")).toBe(0);
        });

        t.it("renders NaN, +Inf, and -Inf in Prometheus format and rejects bad names and hostile args", (a) => {
            Metrics.gauge("g_nan", NaN);
            Metrics.gauge("g_pinf", Infinity);
            Metrics.gauge("g_ninf", -Infinity);
            const text = Metrics.scrape();
            a.expect(text).toContain("g_nan NaN");
            a.expect(text).toContain("g_pinf +Inf");
            a.expect(text).toContain("g_ninf -Inf");

            a.throws(() => Metrics.gauge("bad\0g", 1));
            a.throws(() => Metrics.gauge("", 1));

            verify.hostileArgs(a, (x) => Metrics.gauge(x, 1));
            verify.prototypeIntegrity(a, () => {
                Metrics.gauge("proto_gauge", 3.14);
            });
        });
    });

    c.fn("histogram", (t) => {
        t.it("records observations into default buckets (5ms..1s) preserving cumulative monotonicity", (a) => {
            const samples = [0.001, 0.005, 0.02, 0.08, 0.4, 0.9, 2.5];
            for (const s of samples) {
                Metrics.histogram("req_duration_seconds", s, { ep: "/api" });
            }
            const text = Metrics.scrape();
            a.expect(text).toContain("# TYPE req_duration_seconds histogram");
            const vals = parsePrometheusLines(text);

            const edges = ["0.005", "0.01", "0.05", "0.1", "0.5", "1", "+Inf"];
            const counts = edges.map((e) => vals.get(`req_duration_seconds_bucket{ep="/api",le="${e}"}`));
            a.expect(counts).toBeMonotonic("asc");
            a.expect(counts).toEqual([2, 2, 3, 4, 5, 6, 7]);
            a.expect(vals.get("req_duration_seconds_count{ep=\"/api\"}")).toBe(samples.length);
            const expectedSum = samples.reduce((acc, v) => acc + v, 0);
            a.expect(vals.get("req_duration_seconds_sum{ep=\"/api\"}")).toBeCloseTo(expectedSum, 1e-9);
        });

        t.it("supports custom 1..6 strictly increasing buckets fixed at first use", (a) => {
            Metrics.histogram("payload_bytes", 50, undefined, { buckets: [10, 100, 1000] });
            Metrics.histogram("payload_bytes", 5, undefined, { buckets: [10, 100, 1000] });
            Metrics.histogram("payload_bytes", 5000);

            const vals = parsePrometheusLines(Metrics.scrape());
            a.expect(vals.get("payload_bytes_bucket{le=\"10\"}")).toBe(1);
            a.expect(vals.get("payload_bytes_bucket{le=\"100\"}")).toBe(2);
            a.expect(vals.get("payload_bytes_bucket{le=\"1000\"}")).toBe(2);
            a.expect(vals.get("payload_bytes_bucket{le=\"+Inf\"}")).toBe(3);
            a.expect(vals.get("payload_bytes_count")).toBe(3);
            a.expect(vals.get("payload_bytes_sum")).toBe(5055);
        });

        t.it("rejects invalid bucket specs, non-finite values, strict option bag violations, and hostile args", (a) => {
            a.throws(() => Metrics.histogram("h_nan", NaN));
            a.throws(() => Metrics.histogram("h_inf", Infinity));
            a.throws(() => Metrics.histogram("h_empty", 1, undefined, { buckets: [] }));
            a.throws(() => Metrics.histogram("h_many", 1, undefined, { buckets: [1, 2, 3, 4, 5, 6, 7] }));
            a.throws(() => Metrics.histogram("h_unsorted", 1, undefined, { buckets: [10, 5] }));
            a.throws(() => Metrics.histogram("h_dup", 1, undefined, { buckets: [5, 5] }));
            a.throws(() => Metrics.histogram("h_bag", 1, undefined, { buckets: [1], bogus: true }), TypeError);
            a.throws(() => Metrics.histogram("bad\0h", 1));

            verify.hostileArgs(a, (x) => Metrics.histogram(x, 1));
            verify.prototypeIntegrity(a, () => {
                Metrics.histogram("proto_hist", 0.25);
            });
        });
    });

    c.fn("scrape", (t) => {
        t.it("enforces the 256-series registry cap with RangeError and recovers after reset", (a) => {
            for (let i = 0; i < 256; i++) {
                Metrics.counter("cap_metric", 1, { id: String(i) });
            }
            a.throws(() => Metrics.counter("cap_metric", 1, { id: "256" }), RangeError);
            a.throws(() => Metrics.gauge("cap_overflow", 1), RangeError);

            const scraped = Metrics.scrape();
            a.expect(scraped).toContain("cap_metric{id=\"0\"} 1");
            a.expect(scraped).toContain("cap_metric{id=\"255\"} 1");

            Metrics.reset();
            a.expect(Metrics.scrape()).toBe("");
            Metrics.counter("cap_after_reset", 1);
            a.expect(Metrics.scrape()).toContain("cap_after_reset 1");
        });

        t.it("matches a reference model under randomized state-machine operations", (a) => {
            const customEdges = [1, 5, 20];
            verify.stateMachine(a, {
                create: () => {
                    Metrics.reset();
                    return Metrics;
                },
                model: () => ({
                    counters: new Map(),
                    gauges: new Map(),
                    hist: [],
                }),
                trials: 8,
                steps: 30,
                seed: 202604,
                commands: [
                    {
                        name: "counter",
                        run(sut, model, rng) {
                            const key = rng.pick(["c_a", "c_b"]);
                            const inc = rng.int(0, 10);
                            sut.counter(key, inc);
                            model.counters.set(key, (model.counters.get(key) || 0) + inc);
                        },
                    },
                    {
                        name: "gauge",
                        run(sut, model, rng) {
                            const key = rng.pick(["g_a", "g_b"]);
                            const val = rng.int(-50, 50);
                            sut.gauge(key, val);
                            model.gauges.set(key, val);
                        },
                    },
                    {
                        name: "histogram",
                        run(sut, model, rng) {
                            const val = rng.int(0, 30);
                            sut.histogram("h_obs", val, undefined, { buckets: customEdges });
                            model.hist.push(val);
                        },
                    },
                    {
                        name: "reset",
                        run(sut, model) {
                            sut.reset();
                            model.counters.clear();
                            model.gauges.clear();
                            model.hist.length = 0;
                        },
                    },
                ],
                invariant(sut, model, assert) {
                    const vals = parsePrometheusLines(sut.scrape());
                    for (const [k, v] of model.counters) {
                        assert.eq(vals.get(k), v, "counter " + k);
                    }
                    for (const [k, v] of model.gauges) {
                        assert.eq(vals.get(k), v, "gauge " + k);
                    }
                    if (model.hist.length > 0) {
                        let prev = 0;
                        for (const edge of customEdges) {
                            const got = vals.get(`h_obs_bucket{le="${edge}"}`);
                            const want = model.hist.filter((x) => x <= edge).length;
                            assert.eq(got, want, "bucket le=" + edge);
                            assert.gte(got, prev, "bucket monotonicity");
                            prev = got;
                        }
                        assert.eq(vals.get("h_obs_bucket{le=\"+Inf\"}"), model.hist.length, "+Inf count");
                        assert.eq(vals.get("h_obs_count"), model.hist.length, "_count");
                        const sum = model.hist.reduce((acc, x) => acc + x, 0);
                        assert.near(vals.get("h_obs_sum"), sum, 1e-9, "_sum");
                    }
                },
            });

            verify.prototypeIntegrity(a, () => {
                Metrics.scrape();
            });
        });
    });

    c.fn("reset", (t) => {
        t.it("empties all counters, gauges, and histograms idempotently", (a) => {
            Metrics.counter("r_c", 3);
            Metrics.gauge("r_g", 7);
            Metrics.histogram("r_h", 0.1);
            a.expect(Metrics.scrape().length).toBeGreaterThan(0);

            Metrics.reset();
            a.expect(Metrics.scrape()).toBe("");
            Metrics.reset();
            a.expect(Metrics.scrape()).toBe("");

            verify.prototypeIntegrity(a, () => {
                Metrics.reset();
            });
        });
    });
});

m.run();
