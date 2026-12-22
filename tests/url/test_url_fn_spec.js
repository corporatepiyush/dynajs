// covers: contract dyna:url.* -- function-level spec for dyna:url exports, URL, and URLSearchParams
import {
    URL,
    URLSearchParams,
    domainToASCII,
    domainToUnicode,
    punycodeEncode,
    punycodeDecode,
    formEncode,
    formDecode,
    encodeURIComponentStrict,
} from "dyna:url";
import { describeModule, gen, match, verify } from "dyna:test";

const m = describeModule("dyna:url");

// ============================================================================
// Class URL
// ============================================================================
m.cls("URL", (c) => {
    c.fn("constructor", (t) => {
        t.it("parses absolute and relative URLs, handles USVString lone surrogates, and enforces 65536-byte limit", (a) => {
            const u = new URL("https://user:pass@Example.COM:8443/a/b/../c?x=1#frag");
            a.expect(u.protocol).toBe("https:");
            a.expect(u.username).toBe("user");
            a.expect(u.password).toBe("pass");
            a.expect(u.hostname).toBe("example.com");
            a.expect(u.port).toBe("8443");
            a.expect(u.host).toBe("example.com:8443");
            a.expect(u.pathname).toBe("/a/c");
            a.expect(u.search).toBe("?x=1");
            a.expect(u.hash).toBe("#frag");
            a.expect(u.origin).toBe("https://example.com:8443");

            const rel = new URL("../d?k=v", "https://example.com/x/y/z");
            a.expect(rel.href).toBe("https://example.com/x/d?k=v");

            // Lone surrogate becomes U+FFFD -> %EF%BF%BD
            const sur = new URL("https://example.com/\uD800");
            a.expect(sur.pathname).toBe("/%EF%BF%BD");

            // Missing input throws TypeError, > 65536 bytes throws RangeError
            a.expect(() => new URL()).toThrow(TypeError);
            a.expect(() => new URL("not a url")).toThrow(TypeError);
            a.expect(() => new URL("https://example.com/" + "a".repeat(65536))).toThrow(RangeError);
        });

        t.it("handles hostile arguments cleanly", (a) => {
            verify.hostileArgs(a, (x) => new URL(x));
        });
    });

    c.fn("parse", (t) => {
        t.it("returns URL on valid input, null on invalid, and throws TypeError if argument missing", (a) => {
            const u = URL.parse("/path", "https://example.com");
            a.expect(u).toBeInstanceOf(URL);
            a.expect(u.href).toBe("https://example.com/path");
            a.expect(URL.parse("not a url")).toBeNull();
            a.expect(URL.parse("/rel", "bad-base")).toBeNull();
            a.expect(() => URL.parse()).toThrow(TypeError);
        });
    });

    c.fn("canParse", (t) => {
        t.it("acts as boolean predicate for parse()", (a) => {
            a.expect(URL.canParse("https://example.com")).toBe(true);
            a.expect(URL.canParse("/a", "https://example.com")).toBe(true);
            a.expect(URL.canParse("http://[invalid")).toBe(false);
            a.expect(() => URL.canParse()).toThrow(TypeError);
        });
    });

    c.fn("join", (t) => {
        t.it("resolves relative path against base and throws TypeError on unparseable", (a) => {
            a.expect(URL.join("https://example.com/a/b", "../c")).toBe("https://example.com/c");
            a.expect(() => URL.join("not-a-url", "/x")).toThrow(TypeError);
        });
    });

    c.fn("href", (t) => {
        t.it("returns full serialized URL", (a) => {
            const u = new URL("https://example.com:443/a");
            a.expect(u.href).toBe("https://example.com/a");
        });
    });

    c.fn("protocol", (t) => {
        t.it("switches special schemes, drops default port, and ignores invalid switches", (a) => {
            const u = new URL("http://example.com:443/p");
            u.protocol = "https:";
            a.expect(u.protocol).toBe("https:");
            a.expect(u.port).toBe("");
            // Special <-> non-special switch is a no-op
            u.protocol = "custom:";
            a.expect(u.protocol).toBe("https:");
            // Invalid scheme char is a no-op
            u.protocol = "ht!tp:";
            a.expect(u.protocol).toBe("https:");
        });
    });

    c.fn("username", (t) => {
        t.it("percent-encodes userinfo, clears on empty, no-ops on file URL", (a) => {
            const u = new URL("https://example.com/");
            u.username = "a b@c\x00";
            a.expect(u.username).toBe("a%20b%40c%00");
            u.username = "";
            a.expect(u.username).toBe("");

            const f = new URL("file:///tmp/x");
            f.username = "root";
            a.expect(f.username).toBe("");
        });
    });

    c.fn("password", (t) => {
        t.it("percent-encodes password and clears on empty", (a) => {
            const u = new URL("https://user@example.com/");
            u.password = "p:w/d?";
            a.expect(u.password).toBe("p%3Aw%2Fd%3F");
            u.password = "";
            a.expect(u.password).toBe("");
        });
    });

    c.fn("host", (t) => {
        t.it("updates host and port together and ignores forbidden host code points or empty", (a) => {
            const u = new URL("https://example.com/p");
            u.host = "sub.example.org:8080";
            a.expect(u.host).toBe("sub.example.org:8080");
            a.expect(u.hostname).toBe("sub.example.org");
            a.expect(u.port).toBe("8080");
            u.host = "";
            a.expect(u.host).toBe("sub.example.org:8080");
            u.host = "bad\x00host";
            a.expect(u.host).toBe("sub.example.org:8080");
        });
    });

    c.fn("hostname", (t) => {
        t.it("lowercases and IDNA-encodes hostname without touching port", (a) => {
            const u = new URL("https://example.com:8443/p");
            u.hostname = "MÜNCHEN.DE";
            a.expect(u.hostname).toBe("xn--mnchen-3ya.de");
            a.expect(u.port).toBe("8443");
            u.hostname = "bad host";
            a.expect(u.hostname).toBe("xn--mnchen-3ya.de");
        });
    });

    c.fn("port", (t) => {
        t.it("parses leading ASCII digits, rejects >65535, clears on empty or default port", (a) => {
            const u = new URL("https://example.com/p");
            u.port = "90x";
            a.expect(u.port).toBe("90");
            u.port = "70000";
            a.expect(u.port).toBe("90");
            u.port = "abc";
            a.expect(u.port).toBe("90");
            u.port = "443";
            a.expect(u.port).toBe("");
            u.port = "8080";
            u.port = "";
            a.expect(u.port).toBe("");
        });
    });

    c.fn("pathname", (t) => {
        t.it("resolves dot segments and percent-encodes C0 controls", (a) => {
            const u = new URL("https://example.com/a/b");
            u.pathname = "/x/y/../z\x00";
            a.expect(u.pathname).toBe("/x/z%00");
        });
    });

    c.fn("search", (t) => {
        t.it("updates query string, syncs searchParams, and clears on empty", (a) => {
            const u = new URL("https://example.com/p");
            u.search = "?a=1&b=2";
            a.expect(u.search).toBe("?a=1&b=2");
            a.expect(u.searchParams.get("a")).toBe("1");
            u.search = "";
            a.expect(u.search).toBe("");
            a.expect(u.searchParams.size).toBe(0);
        });
    });

    c.fn("hash", (t) => {
        t.it("sets fragment with optional leading # and clears on empty", (a) => {
            const u = new URL("https://example.com/p");
            u.hash = "sec1";
            a.expect(u.hash).toBe("#sec1");
            u.hash = "#sec2";
            a.expect(u.hash).toBe("#sec2");
            u.hash = "";
            a.expect(u.hash).toBe("");
        });
    });

    c.fn("origin", (t) => {
        t.it("returns scheme://host[:port] for special schemes and 'null' for opaque origins", (a) => {
            a.expect(new URL("https://example.com:8443/x").origin).toBe("https://example.com:8443");
            a.expect(new URL("http://example.com:80/x").origin).toBe("http://example.com");
            a.expect(new URL("file:///tmp/a").origin).toBe("null");
            a.expect(new URL("data:text/plain,hi").origin).toBe("null");
        });
    });

    c.fn("searchParams", (t) => {
        t.it("writes through mutations to parent URL and supports assignment", (a) => {
            const u = new URL("https://example.com/p?a=1");
            u.searchParams.append("b", "2");
            a.expect(u.search).toBe("?a=1&b=2");
            u.searchParams.delete("a");
            a.expect(u.search).toBe("?b=2");
            u.searchParams = new URLSearchParams({ k: "v" });
            a.expect(u.search).toBe("?k=v");
        });
    });

    c.fn("toJSON", (t) => {
        t.it("returns full href", (a) => {
            const u = new URL("https://example.com/a?b=1");
            a.expect(u.toJSON()).toBe(u.href);
            a.expect(JSON.stringify({ u })).toBe('{"u":"https://example.com/a?b=1"}');
        });
    });

    c.fn("toString", (t) => {
        t.it("returns full href", (a) => {
            const u = new URL("https://example.com/a#h");
            a.expect(u.toString()).toBe(u.href);
        });
    });
});

// ============================================================================
// Class URLSearchParams
// ============================================================================
m.cls("URLSearchParams", (c) => {
    c.fn("constructor", (t) => {
        t.it("accepts string, URLSearchParams, pairs array, and Record; replaces invalid UTF-8 with U+FFFD", (a) => {
            a.expect(new URLSearchParams().size).toBe(0);
            a.expect(new URLSearchParams("?a=1&b=2+3").get("b")).toBe("2 3");
            a.expect(new URLSearchParams([["x", "1"], ["x", "2"]]).getAll("x")).toEqual(["1", "2"]);
            a.expect(new URLSearchParams({ k: "v" }).get("k")).toBe("v");

            const orig = new URLSearchParams("a=1&b=2");
            const copy = new URLSearchParams(orig);
            copy.set("a", "9");
            a.expect(orig.get("a")).toBe("1");

            // Invalid UTF-8 percent-encoded bytes -> U+FFFD
            a.expect(new URLSearchParams("k=%FF").get("k")).toBe("\uFFFD");
            a.expect(new URLSearchParams("k=\uD800").get("k")).toBe("\uFFFD");
        });

        t.it("handles hostile arguments cleanly", (a) => {
            verify.hostileArgs(a, (x) => new URLSearchParams(x));
        });
    });

    c.fn("size", (t) => {
        t.it("tracks exact pair count including duplicate keys", (a) => {
            const p = new URLSearchParams("a=1&a=2&b=3");
            a.expect(p.size).toBe(3);
            p.delete("a");
            a.expect(p.size).toBe(1);
        });
    });

    c.fn("append", (t) => {
        t.it("appends without removing existing values for the same key", (a) => {
            const p = new URLSearchParams();
            p.append("k", "1");
            p.append("k", "2");
            a.expect(p.getAll("k")).toEqual(["1", "2"]);
        });
    });

    c.fn("delete", (t) => {
        t.it("supports both 1-arg (all matching key) and 2-arg (matching key+value) deletion", (a) => {
            const p = new URLSearchParams("a=1&a=2&a=1&b=3");
            p.delete("a", "1");
            a.expect(p.entriesArray()).toEqual([["a", "2"], ["b", "3"]]);
            p.delete("a");
            a.expect(p.entriesArray()).toEqual([["b", "3"]]);
        });
    });

    c.fn("get", (t) => {
        t.it("returns first value or null when absent", (a) => {
            const p = new URLSearchParams("a=first&a=second");
            a.expect(p.get("a")).toBe("first");
            a.expect(p.get("missing")).toBeNull();
        });
    });

    c.fn("getAll", (t) => {
        t.it("returns all values for key in insertion order", (a) => {
            const p = new URLSearchParams("a=1&b=2&a=3");
            a.expect(p.getAll("a")).toEqual(["1", "3"]);
            a.expect(p.getAll("none")).toEqual([]);
        });
    });

    c.fn("has", (t) => {
        t.it("supports both 1-arg and 2-arg (name + value) checks", (a) => {
            const p = new URLSearchParams("a=1&a=2");
            a.expect(p.has("a")).toBe(true);
            a.expect(p.has("b")).toBe(false);
            a.expect(p.has("a", "2")).toBe(true);
            a.expect(p.has("a", "3")).toBe(false);
        });
    });

    c.fn("set", (t) => {
        t.it("replaces first occurrence and removes subsequent duplicates", (a) => {
            const p = new URLSearchParams("a=1&b=2&a=3");
            p.set("a", "9");
            a.expect(p.entriesArray()).toEqual([["a", "9"], ["b", "2"]]);
            p.set("c", "4");
            a.expect(p.entriesArray()).toEqual([["a", "9"], ["b", "2"], ["c", "4"]]);
        });
    });

    c.fn("sort", (t) => {
        t.it("sorts stably in place by key order", (a) => {
            const p = new URLSearchParams("b=1&a=2&b=0&a=1");
            p.sort();
            a.expect(p.entriesArray()).toEqual([
                ["a", "2"],
                ["a", "1"],
                ["b", "1"],
                ["b", "0"],
            ]);
        });
    });

    c.fn("toString", (t) => {
        t.it("serializes pairs in application/x-www-form-urlencoded format", (a) => {
            const p = new URLSearchParams([["a b", "1+2"], ["c", "é"]]);
            a.expect(p.toString()).toBe("a+b=1%2B2&c=%C3%A9");
        });
    });

    c.fn("forEach", (t) => {
        t.it("invokes callback(value, key, params) for each pair", (a) => {
            const p = new URLSearchParams("x=10&y=20");
            const seen = [];
            p.forEach((v, k, self) => {
                a.expect(self).toBe(p);
                seen.push([k, v]);
            });
            a.expect(seen).toEqual([["x", "10"], ["y", "20"]]);
        });
    });

    c.fn("Symbol.iterator", (t) => {
        t.it("iterates [key, value] pairs via for..of", (a) => {
            const p = new URLSearchParams("a=1&b=2");
            a.expect([...p]).toEqual([["a", "1"], ["b", "2"]]);
        });
    });

    c.fn("entries", (t) => {
        t.it("returns live iterator over [name, value] pairs", (a) => {
            const p = new URLSearchParams("a=1&b=2");
            const it = p.entries();
            a.expect(it.next().value).toEqual(["a", "1"]);
            p.append("c", "3");
            a.expect(it.next().value).toEqual(["b", "2"]);
            a.expect(it.next().value).toEqual(["c", "3"]);
            a.expect(it.next().done).toBe(true);
        });
    });

    c.fn("keys", (t) => {
        t.it("iterates parameter names", (a) => {
            const p = new URLSearchParams("a=1&b=2&a=3");
            a.expect([...p.keys()]).toEqual(["a", "b", "a"]);
        });
    });

    c.fn("values", (t) => {
        t.it("iterates parameter values", (a) => {
            const p = new URLSearchParams("a=1&b=2&a=3");
            a.expect([...p.values()]).toEqual(["1", "2", "3"]);
        });
    });

    c.fn("entriesArray", (t) => {
        t.it("returns array of [name, value] pairs", (a) => {
            const p = new URLSearchParams("k1=v1&k2=v2");
            a.expect(p.entriesArray()).toEqual([["k1", "v1"], ["k2", "v2"]]);
        });
    });

    c.fn("keysArray", (t) => {
        t.it("returns array of names", (a) => {
            const p = new URLSearchParams("k1=v1&k2=v2&k1=v3");
            a.expect(p.keysArray()).toEqual(["k1", "k2", "k1"]);
        });
    });

    c.fn("valuesArray", (t) => {
        t.it("returns array of values", (a) => {
            const p = new URLSearchParams("k1=v1&k2=v2&k1=v3");
            a.expect(p.valuesArray()).toEqual(["v1", "v2", "v3"]);
        });
    });

    c.fn("stateMachine", (t) => {
        t.it("matches array-of-pairs reference model across random mutations and queries", (a) => {
            const keys = ["a", "b", "c", "d", "k_1", "z"];
            const vals = ["", "0", "1", "hi world", "a+b", "café"];
            verify.stateMachine(a, {
                create: () => new URLSearchParams(),
                model: () => [],
                trials: 20,
                steps: 40,
                seed: 401,
                commands: [
                    {
                        name: "append",
                        run(sut, model, rng) {
                            const k = rng.pick(keys);
                            const v = rng.pick(vals);
                            sut.append(k, v);
                            model.push([k, v]);
                        },
                    },
                    {
                        name: "set",
                        run(sut, model, rng) {
                            const k = rng.pick(keys);
                            const v = rng.pick(vals);
                            sut.set(k, v);
                            let replaced = false;
                            for (let i = 0; i < model.length; ) {
                                if (model[i][0] === k) {
                                    if (!replaced) {
                                        model[i][1] = v;
                                        replaced = true;
                                        i++;
                                    } else {
                                        model.splice(i, 1);
                                    }
                                } else {
                                    i++;
                                }
                            }
                            if (!replaced) model.push([k, v]);
                        },
                    },
                    {
                        name: "delete-key",
                        run(sut, model, rng) {
                            const k = rng.pick(keys);
                            sut.delete(k);
                            for (let i = model.length - 1; i >= 0; i--) {
                                if (model[i][0] === k) model.splice(i, 1);
                            }
                        },
                    },
                    {
                        name: "delete-kv",
                        run(sut, model, rng) {
                            const k = rng.pick(keys);
                            const v = rng.pick(vals);
                            sut.delete(k, v);
                            for (let i = model.length - 1; i >= 0; i--) {
                                if (model[i][0] === k && model[i][1] === v) model.splice(i, 1);
                            }
                        },
                    },
                    {
                        name: "sort",
                        run(sut, model) {
                            sut.sort();
                            model.sort((x, y) => (x[0] < y[0] ? -1 : x[0] > y[0] ? 1 : 0));
                        },
                    },
                    {
                        name: "query",
                        run(sut, model, rng, asrt) {
                            const k = rng.pick(keys);
                            const v = rng.pick(vals);
                            const first = model.find((p) => p[0] === k);
                            asrt.eq(sut.get(k), first ? first[1] : null);
                            asrt.deep(sut.getAll(k), model.filter((p) => p[0] === k).map((p) => p[1]));
                            asrt.eq(sut.has(k), Boolean(first));
                            asrt.eq(sut.has(k, v), model.some((p) => p[0] === k && p[1] === v));
                        },
                    },
                ],
                invariant(sut, model, asrt) {
                    asrt.eq(sut.size, model.length);
                    asrt.deep(sut.entriesArray(), model);
                    asrt.deep(sut.keysArray(), model.map((p) => p[0]));
                    asrt.deep(sut.valuesArray(), model.map((p) => p[1]));
                    // Roundtrip through toString()
                    const reparsed = new URLSearchParams(sut.toString());
                    asrt.deep(reparsed.entriesArray(), model);
                },
            });
        });
    });
});

// ============================================================================
// IDNA & Punycode
// ============================================================================
m.fn("domainToASCII", (t) => {
    t.it("converts IDN domains, honors transitional & strict options, and rejects bad options", (a) => {
        a.expect(domainToASCII("example.com")).toBe("example.com");
        a.expect(domainToASCII("münchen.de")).toBe("xn--mnchen-3ya.de");
        a.expect(domainToASCII("faß.de")).toBe("xn--fa-hia.de");
        a.expect(domainToASCII("faß.de", { transitional: true })).toBe("fass.de");
        a.expect(() => domainToASCII("bad\uD800.com", { strict: true })).toThrow(TypeError);
        a.expect(() => domainToASCII("example.com", { strict: "yes" })).toThrow(TypeError);
        a.expect(() => domainToASCII("example.com", { unknownOpt: true })).toThrow(TypeError);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => domainToASCII(x));
    });
});

m.fn("domainToUnicode", (t) => {
    t.param("IDNA roundtrip domains", [
        { uni: "münchen.de", ascii: "xn--mnchen-3ya.de" },
        { uni: "bücher.example", ascii: "xn--bcher-kva.example" },
        { uni: "日本語.jp", ascii: "xn--wgv71a119e.jp" },
        { uni: "example.com", ascii: "example.com" },
    ], (a, row) => {
        a.expect(domainToASCII(row.uni)).toBe(row.ascii);
        a.expect(domainToUnicode(row.ascii)).toBe(row.uni);
        a.expect(domainToASCII(domainToUnicode(row.ascii))).toBe(row.ascii);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => domainToUnicode(x));
    });
});

m.fn("punycodeEncode", (t) => {
    t.param("RFC 3492 vectors", [
        { input: "mañana", want: "maana-pta" },
        { input: "München", want: "Mnchen-3ya" },
        { input: "bcher", want: "bcher-" },
        { input: "", want: "" },
    ], (a, row) => {
        a.expect(punycodeEncode(row.input)).toBe(row.want);
    });

    t.property("roundtrips with punycodeDecode for valid UTF-8 strings", { seed: 402, trials: 100 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            const encoded = punycodeEncode(s);
            a.eq(punycodeDecode(encoded), s);
        }
    );

    t.it("refuses inputs over 1024 code points and hostile args", (a) => {
        a.expect(() => punycodeEncode("a".repeat(1025))).toThrow();
        verify.hostileArgs(a, (x) => punycodeEncode(x));
    });
});

m.fn("punycodeDecode", (t) => {
    t.it("decodes RFC 3492 and enforces 1024 UTF-8 octet DoS cap", (a) => {
        a.expect(punycodeDecode("maana-pta")).toBe("mañana");
        a.expect(punycodeDecode("Mnchen-3ya")).toBe("München");
        a.expect(() => punycodeDecode("a".repeat(1025) + "-")).toThrow(RangeError);
        a.expect(() => punycodeDecode("invalid-\xff")).toThrow();
    });
});

// ============================================================================
// formEncode, formDecode, encodeURIComponentStrict
// ============================================================================
m.fn("formEncode", (t) => {
    t.it("encodes own enumerable keys, skips undefined, encodes space as + and ~ as %7E", (a) => {
        const s = formEncode({ a: "hello world", b: undefined, c: "~*-._", d: 42 });
        a.expect(s).toBe("a=hello+world&c=%7E*-._&d=42");
    });

    t.property("roundtrips with formDecode over arbitrary UTF-8 key/value pairs", { seed: 403, trials: 80 },
        [gen.record({
            k1: gen.utf8({ min: 0, max: 20 }),
            k2: gen.utf8({ min: 0, max: 20 }),
            k3: gen.ascii({ min: 0, max: 20 }),
        })],
        (a, obj) => {
            const encoded = formEncode(obj);
            const decoded = formDecode(encoded);
            a.deep(decoded, obj);
        }
    );

    t.it("handles hostile arguments cleanly", (a) => {
        verify.hostileArgs(a, (x) => formEncode(x));
    });
});

m.fn("formDecode", (t) => {
    t.it("decodes + as space, keeps last value per key, and replaces invalid UTF-8 with U+FFFD", (a) => {
        const out = formDecode("a=1&a=2&msg=hello+world&bad=%FF&sur=\uD800");
        a.expect(out).toMatchObject({
            a: "2",
            msg: "hello world",
            bad: "\uFFFD",
            sur: "\uFFFD",
        });
        a.expect(formDecode("")).toEqual({});
    });

    t.it("handles hostile arguments cleanly", (a) => {
        verify.hostileArgs(a, (x) => formDecode(x));
    });
});

m.fn("encodeURIComponentStrict", (t) => {
    t.it("encodes RFC 3986 extras (!'()~) and roundtrips with decodeURIComponent", (a) => {
        verify.prototypeIntegrity(a, () => {
            a.expect(encodeURIComponentStrict("!'()~")).toBe("%21%27%28%29%7E");
            a.expect(encodeURIComponentStrict("abc-_.123")).toBe("abc-_.123");
            a.expect(encodeURIComponentStrict("a b/c")).toEqual(match.stringContaining("%20"));
        });
    });

    t.property("roundtrips with decodeURIComponent", { seed: 404, trials: 80 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            const enc = encodeURIComponentStrict(s);
            a.eq(decodeURIComponent(enc), s);
        }
    );
});

m.run();
