// covers: contract dyna:bytes.* -- function-level spec for dyna:bytes exports, Bytes, and Text
import {
    Bytes,
    Text,
    compare,
    equal,
    indexOf,
    lastIndexOf,
    contains,
    count,
    concat,
    copy,
    isValidUtf8,
    isValidUtf16,
    countUtf8,
    countUtf16,
    latin1ToUtf8,
    utf8ToLatin1,
    utf8ToUtf16,
    utf16ToUtf8,
    decode,
    encode,
    encodingExists,
    encodings,
} from "dyna:bytes";
import { describeModule, gen, match, verify } from "dyna:test";

const m = describeModule("dyna:bytes");

// --- Pure JS reference oracles ---
function refCompare(a, b) {
    const n = Math.min(a.length, b.length);
    for (let i = 0; i < n; i++) {
        if (a[i] !== b[i]) return a[i] < b[i] ? -1 : 1;
    }
    if (a.length === b.length) return 0;
    return a.length < b.length ? -1 : 1;
}

function refIndexOf(buf, needle, fromIndex = 0) {
    let start = fromIndex < 0 ? 0 : (fromIndex > buf.length ? buf.length : fromIndex);
    if (typeof needle === "number") {
        if (needle < 0 || needle > 255 || !Number.isInteger(needle)) return -1;
        for (let i = start; i < buf.length; i++) {
            if (buf[i] === needle) return i;
        }
        return -1;
    }
    if (needle.length === 0) return start;
    if (start > buf.length - needle.length) return -1;
    for (let i = start; i <= buf.length - needle.length; i++) {
        let ok = true;
        for (let j = 0; j < needle.length; j++) {
            if (buf[i + j] !== needle[j]) { ok = false; break; }
        }
        if (ok) return i;
    }
    return -1;
}

function refLastIndexOf(buf, needle, fromIndex) {
    const n = buf.length;
    if (typeof needle === "number") {
        let start = fromIndex === undefined ? n - 1 : fromIndex;
        if (start < 0) return -1;
        if (start >= n) start = n - 1;
        for (let i = start; i >= 0; i--) {
            if (buf[i] === needle) return i;
        }
        return -1;
    }
    if (needle.length === 0) {
        if (fromIndex === undefined) return n;
        if (fromIndex < 0) return 0;
        return Math.min(fromIndex, n);
    }
    if (needle.length > n) return -1;
    let start = fromIndex === undefined ? n - needle.length : Math.min(fromIndex, n - needle.length);
    if (start < 0) return -1;
    for (let i = start; i >= 0; i--) {
        let ok = true;
        for (let j = 0; j < needle.length; j++) {
            if (buf[i + j] !== needle[j]) { ok = false; break; }
        }
        if (ok) return i;
    }
    return -1;
}

function refCount(buf, needle, fromIndex = 0) {
    let pos = fromIndex < 0 ? 0 : (fromIndex > buf.length ? buf.length : fromIndex);
    if (typeof needle === "number") {
        let c = 0;
        for (let i = pos; i < buf.length; i++) {
            if (buf[i] === needle) c++;
        }
        return c;
    }
    if (needle.length === 0) {
        return buf.length - pos + 1;
    }
    let c = 0;
    while (pos <= buf.length - needle.length) {
        let ok = true;
        for (let j = 0; j < needle.length; j++) {
            if (buf[pos + j] !== needle[j]) { ok = false; break; }
        }
        if (ok) {
            c++;
            pos += needle.length;
        } else {
            pos++;
        }
    }
    return c;
}

const u8 = (arr) => new Uint8Array(arr);

// ============================================================================
// Class Bytes
// ============================================================================
m.cls("Bytes", (c) => {
    c.fn("constructor", (t) => {
        t.it("copies from string, Uint8Array, and Bytes without aliasing", (a) => {
            const src = u8([65, 66, 67]);
            const b = new Bytes(src);
            a.expect(b.length).toBe(3);
            a.expect(b.toString()).toBe("ABC");
            // Mutating src must not affect Bytes
            src[0] = 0xff;
            a.expect(b.array[0]).toBe(65);
            a.expect(b.isAscii).toBe(true);

            const fromStr = new Bytes("héllo🚀");
            a.expect(fromStr.isAscii).toBe(false);
            a.expect(fromStr.isValidUtf8).toBe(true);
            a.expect(fromStr.toString()).toBe("héllo🚀");

            const fromBytes = new Bytes(fromStr);
            a.expect(fromBytes.equals(fromStr)).toBe(true);
        });

        t.it("rejects hostile arguments cleanly", (a) => {
            verify.hostileArgs(a, (x) => new Bytes(x));
        });
    });

    c.fn("alloc", (t) => {
        t.it("zero-fills exact integer sizes across boundaries", (a) => {
            verify.boundaries(a, [0, 1, 2, 15, 16, 64, 4096], (n) => {
                const z = Bytes.alloc(n);
                a.expect(z.length).toBe(n);
                if (n > 0) {
                    a.expect(z.array[0]).toBe(0);
                    a.expect(z.array[n - 1]).toBe(0);
                }
            });
        });

        t.it("rejects non-integer, NaN, negative, Infinity, and > 2^31-1 sizes", (a) => {
            a.expect(() => Bytes.alloc(3.7)).toThrow(RangeError);
            a.expect(() => Bytes.alloc(NaN)).toThrow(RangeError);
            a.expect(() => Bytes.alloc(-1)).toThrow(RangeError);
            a.expect(() => Bytes.alloc(-Infinity)).toThrow(RangeError);
            a.expect(() => Bytes.alloc(Infinity)).toThrow(RangeError);
            a.expect(() => Bytes.alloc(0x80000000)).toThrow(RangeError);
        });

        t.it("handles hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => Bytes.alloc(x));
        });
    });

    c.fn("isBytes", (t) => {
        t.it("identifies Bytes instances and slices only", (a) => {
            const b = new Bytes("abc");
            a.expect(Bytes.isBytes(b)).toBe(true);
            a.expect(Bytes.isBytes(b.slice(1))).toBe(true);
            a.expect(Bytes.isBytes(u8([1, 2]))).toBe(false);
            a.expect(Bytes.isBytes("abc")).toBe(false);
            a.expect(Bytes.isBytes(null)).toBe(false);
            a.expect(Bytes.isBytes(undefined)).toBe(false);
            a.expect(Bytes.isBytes({})).toBe(false);
        });
    });

    c.fn("concat", (t) => {
        t.it("supports array form, variadic form, and mixed arguments", (a) => {
            const a1 = u8([1, 2]);
            const a2 = new Bytes(u8([3, 4]));
            const a3 = u8([5]);
            a.expect(Bytes.concat([a1, a2, a3]).array).toEqual(u8([1, 2, 3, 4, 5]));
            a.expect(Bytes.concat(a1, a2, a3).array).toEqual(u8([1, 2, 3, 4, 5]));
            a.expect(Bytes.concat([a1, a2], a3).array).toEqual(u8([1, 2, 3, 4, 5]));
            a.expect(Bytes.concat([]).length).toBe(0);
            a.expect(() => Bytes.concat()).toThrow(TypeError);
        });

        t.it("rejects hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => Bytes.concat(x));
            verify.hostileArgs(a, (x) => Bytes.concat([x]));
        });
    });

    c.fn("length", (t) => {
        t.it("reports exact byte length for ASCII, UTF-8, and slices", (a) => {
            a.expect(new Bytes("").length).toBe(0);
            a.expect(new Bytes("abc").length).toBe(3);
            a.expect(new Bytes("🚀").length).toBe(4);
            a.expect(new Bytes("abcdef").slice(1, 4).length).toBe(3);
        });
    });

    c.fn("isAscii", (t) => {
        t.it("caches and recomputes after array access mutation", (a) => {
            const b = new Bytes("hello");
            a.expect(b.isAscii).toBe(true);
            const arr = b.array;
            arr[0] = 0x80;
            a.expect(b.isAscii).toBe(false);
            arr[0] = 0x41;
            a.expect(b.isAscii).toBe(true);
        });
    });

    c.fn("isValidUtf8", (t) => {
        t.it("caches and recomputes after array access mutation", (a) => {
            const b = new Bytes("café");
            a.expect(b.isValidUtf8).toBe(true);
            const arr = b.array;
            arr[0] = 0xff;
            a.expect(b.isValidUtf8).toBe(false);
            arr[0] = 0x63;
            a.expect(b.isValidUtf8).toBe(true);
        });
    });

    c.fn("array", (t) => {
        t.it("returns live Uint8Array bounded to the handle or slice", (a) => {
            const b = new Bytes(u8([10, 20, 30, 40, 50]));
            const sl = b.slice(1, 4);
            a.expect(sl.array).toBeInstanceOf(Uint8Array);
            a.expect(sl.array).toEqual(u8([20, 30, 40]));
            sl.array[1] = 99;
            a.expect(b.array[2]).toBe(99);
        });
    });

    c.fn("slice", (t) => {
        t.param("slice bounds", [
            { start: undefined, end: undefined, want: [10, 20, 30, 40] },
            { start: 1, end: 3, want: [20, 30] },
            { start: -2, end: undefined, want: [30, 40] },
            { start: 1, end: -1, want: [20, 30] },
            { start: 3, end: 1, want: [] },
            { start: -100, end: 100, want: [10, 20, 30, 40] },
        ], (a, row) => {
            const b = new Bytes(u8([10, 20, 30, 40]));
            const s = b.slice(row.start, row.end);
            a.expect(Bytes.isBytes(s)).toBe(true);
            a.expect(s.array).toEqual(u8(row.want));
        });
    });

    c.fn("compare", (t) => {
        t.it("matches JS reference lexicographic oracle", (a) => {
            verify.differential(a, {
                impl: ([x, y]) => new Bytes(x).compare(y),
                oracle: ([x, y]) => refCompare(x, y),
                gen: gen.array(gen.bytes({ min: 0, max: 32 }), { min: 2, max: 2 }),
                trials: 80,
                seed: 101,
            });
        });

        t.it("rejects hostile arguments", (a) => {
            const b = new Bytes("abc");
            verify.hostileArgs(a, (x) => b.compare(x));
        });
    });

    c.fn("equals", (t) => {
        t.it("checks exact byte equality", (a) => {
            const b = new Bytes("hello");
            a.expect(b.equals(new Bytes("hello"))).toBe(true);
            a.expect(b.equals(u8([104, 101, 108, 108, 111]))).toBe(true);
            a.expect(b.equals(new Bytes("hell"))).toBe(false);
            a.expect(b.equals(new Bytes("hellx"))).toBe(false);
        });
    });

    c.fn("indexOf", (t) => {
        t.it("matches JS oracle for byte and view needles", (a) => {
            const b = new Bytes("abracadabra");
            a.expect(b.indexOf(0x61)).toBe(0);
            a.expect(b.indexOf(0x61, 1)).toBe(3);
            a.expect(b.indexOf(0x61, -5)).toBe(0);
            a.expect(b.indexOf(new Bytes("abra"))).toBe(0);
            a.expect(b.indexOf(new Bytes("abra"), 1)).toBe(7);
            a.expect(b.indexOf(new Bytes("xyz"))).toBe(-1);
            a.expect(b.indexOf(u8([]), 4)).toBe(4);
            a.expect(() => b.indexOf(0x61, 1.5)).toThrow(RangeError);
            a.expect(() => b.indexOf(0x61, NaN)).toThrow(RangeError);
        });
    });

    c.fn("lastIndexOf", (t) => {
        t.it("finds last position backward and handles empty needle", (a) => {
            const b = new Bytes("abracadabra");
            a.expect(b.lastIndexOf(0x61)).toBe(10);
            a.expect(b.lastIndexOf(0x61, 9)).toBe(7);
            a.expect(b.lastIndexOf(new Bytes("abra"))).toBe(7);
            a.expect(b.lastIndexOf(new Bytes("abra"), 6)).toBe(0);
            a.expect(b.lastIndexOf(u8([]))).toBe(11);
            a.expect(b.lastIndexOf(u8([]), 5)).toBe(5);
            a.expect(b.lastIndexOf(new Bytes("xyz"))).toBe(-1);
        });
    });

    c.fn("includes", (t) => {
        t.it("returns true iff needle occurs", (a) => {
            const b = new Bytes("hello world");
            a.expect(b.includes(0x77)).toBe(true);
            a.expect(b.includes(0x7a)).toBe(false);
            a.expect(b.includes(new Bytes("world"))).toBe(true);
            a.expect(b.includes(new Bytes("mars"))).toBe(false);
            a.expect(b.includes(u8([]))).toBe(true);
        });
    });

    c.fn("count", (t) => {
        t.it("counts non-overlapping occurrences and empty needle", (a) => {
            const b = new Bytes("aaaa");
            a.expect(b.count(new Bytes("aa"))).toBe(2);
            a.expect(b.count(new Bytes("aa"), 1)).toBe(1);
            a.expect(b.count(0x61)).toBe(4);
            a.expect(b.count(u8([]))).toBe(5);
            a.expect(b.count(u8([]), 2)).toBe(3);
        });
    });

    c.fn("indexOfAny", (t) => {
        t.it("finds first matching byte from char set", (a) => {
            const b = new Bytes("hello, world!");
            a.expect(b.indexOfAny(",!")).toBe(5);
            a.expect(b.indexOfAny(",!", 6)).toBe(12);
            a.expect(b.indexOfAny("xyz")).toBe(-1);
            a.expect(b.indexOfAny("")).toBe(-1);
            a.expect(b.indexOfAny(u8([0x77, 0x6f]))).toBe(4);
        });
    });

    c.fn("startsWith", (t) => {
        t.it("checks exact prefix at optional fromIndex", (a) => {
            const b = new Bytes("hello world");
            a.expect(b.startsWith(0x68)).toBe(true);
            a.expect(b.startsWith(0x77, 6)).toBe(true);
            a.expect(b.startsWith(new Bytes("hello"))).toBe(true);
            a.expect(b.startsWith(new Bytes("world"), 6)).toBe(true);
            a.expect(b.startsWith(new Bytes("world"), 5)).toBe(false);
            a.expect(b.startsWith(u8([]), 11)).toBe(true);
        });
    });

    c.fn("endsWith", (t) => {
        t.it("checks exact suffix ending at optional end", (a) => {
            const b = new Bytes("hello world");
            a.expect(b.endsWith(0x64)).toBe(true);
            a.expect(b.endsWith(0x6f, 5)).toBe(true);
            a.expect(b.endsWith(new Bytes("world"))).toBe(true);
            a.expect(b.endsWith(new Bytes("hello"), 5)).toBe(true);
            a.expect(b.endsWith(new Bytes("hello"), 4)).toBe(false);
            a.expect(b.endsWith(u8([]), 0)).toBe(true);
        });
    });

    c.fn("toString", (t) => {
        t.it("decodes UTF-8 bytes back to string", (a) => {
            a.expect(new Bytes("hello 🌍").toString()).toBe("hello 🌍");
            a.expect(new Bytes("").toString()).toBe("");
        });
    });
});

// ============================================================================
// Class Text
// ============================================================================
m.cls("Text", (c) => {
    c.fn("constructor", (t) => {
        t.it("wraps strings and caches isWide", (a) => {
            const narrow = new Text("café\x00\xff");
            a.expect(narrow.value).toBe("café\x00\xff");
            a.expect(narrow.isWide).toBe(false);

            const wide = new Text("hello €");
            a.expect(wide.isWide).toBe(true);
        });

        t.it("handles hostile arguments", (a) => {
            verify.hostileArgs(a, (x) => new Text(x));
        });
    });

    c.fn("isWide", (t) => {
        t.it("distinguishes <= U+00FF from > U+00FF", (a) => {
            a.expect(new Text("").isWide).toBe(false);
            a.expect(new Text("\u00ff").isWide).toBe(false);
            a.expect(new Text("\u0100").isWide).toBe(true);
            a.expect(new Text("😀").isWide).toBe(true);
        });
    });

    c.fn("value", (t) => {
        t.it("returns the wrapped string", (a) => {
            a.expect(new Text("dyna").value).toBe("dyna");
        });
    });

    c.fn("isValidUtf8", (t) => {
        t.it("getter is true for valid strings and false for lone surrogates", (a) => {
            a.expect(new Text("hello 🚀").isValidUtf8).toBe(true);
            a.expect(new Text("\uD800").isValidUtf8).toBe(false);
            a.expect(new Text("\uDC00").isValidUtf8).toBe(false);
            a.expect(new Text("a\uD83Db").isValidUtf8).toBe(false);
        });
    });

    c.fn("isValidUtf16", (t) => {
        t.it("method is true for valid strings and false for lone surrogates", (a) => {
            a.expect(new Text("hello 🚀").isValidUtf16()).toBe(true);
            a.expect(new Text("\uD800").isValidUtf16()).toBe(false);
            a.expect(new Text("\uDC00").isValidUtf16()).toBe(false);
            a.expect(new Text("\uDC00\uD800").isValidUtf16()).toBe(false);
        });
    });

    c.fn("countUtf8", (t) => {
        t.it("counts Unicode code points", (a) => {
            a.expect(new Text("").countUtf8()).toBe(0);
            a.expect(new Text("abc").countUtf8()).toBe(3);
            a.expect(new Text("café").countUtf8()).toBe(4);
            a.expect(new Text("🚀🎉").countUtf8()).toBe(2);
        });
    });

    c.fn("countUtf16", (t) => {
        t.it("counts code points with surrogate pairs counted once", (a) => {
            a.expect(new Text("").countUtf16()).toBe(0);
            a.expect(new Text("a🚀b").countUtf16()).toBe(3);
        });
    });

    c.fn("latin1ToUtf8", (t) => {
        t.it("re-encodes Latin-1 bytes to UTF-8", (a) => {
            const tObj = new Text("café");
            const out = tObj.latin1ToUtf8();
            a.expect(out).toBeInstanceOf(Uint8Array);
            a.expect(out.length).toBeGreaterThanOrEqual(4);
        });
    });

    c.fn("utf8ToLatin1", (t) => {
        t.it("converts Latin-1 range UTF-8 and throws RangeError above 0xFF", (a) => {
            const out = new Text("café").utf8ToLatin1();
            a.expect(out).toEqual(u8([0x63, 0x61, 0x66, 0xe9]));
            a.expect(() => new Text("€").utf8ToLatin1()).toThrow(RangeError);
        });
    });

    c.fn("utf8ToUtf16", (t) => {
        t.it("encodes UTF-8 string to UTF-16LE bytes and roundtrips", (a) => {
            const s = "hello café 🚀";
            const u16 = new Text(s).utf8ToUtf16();
            a.expect(u16).toBeInstanceOf(Uint8Array);
            a.expect(u16.length).toBe(s.length * 2);
            const back = utf16ToUtf8(u16);
            a.expect(new Bytes(back).toString()).toBe(s);
        });
    });

    c.fn("utf16ToUtf8", (t) => {
        t.it("converts valid UTF-16 string code units to UTF-8 and throws on lone surrogate", (a) => {
            const out = new Text("A🚀").utf16ToUtf8();
            a.expect(out).toBeInstanceOf(Uint8Array);
            a.expect(new Bytes(out).toString()).toBe("A🚀");
            a.expect(() => new Text("\uD800").utf16ToUtf8()).toThrow(RangeError);
        });
    });

    c.fn("toBytes", (t) => {
        t.it("returns a Bytes handle with matching UTF-8 bytes", (a) => {
            const b = new Text("dyna 🚀").toBytes();
            a.expect(Bytes.isBytes(b)).toBe(true);
            a.expect(b.toString()).toBe("dyna 🚀");
        });
    });

    c.fn("toJSON", (t) => {
        t.it("serializes as plain string", (a) => {
            a.expect(new Text("abc").toJSON()).toBe("abc");
            a.expect(JSON.stringify({ x: new Text("abc") })).toBe('{"x":"abc"}');
        });
    });

    c.fn("toString", (t) => {
        t.it("returns wrapped string", (a) => {
            a.expect(new Text("hello").toString()).toBe("hello");
        });
    });
});

// ============================================================================
// Free Functions
// ============================================================================
m.fn("compare", (t) => {
    t.it("matches JS reference lexicographic oracle", (a) => {
        verify.differential(a, {
            impl: ([x, y]) => compare(x, y),
            oracle: ([x, y]) => refCompare(x, y),
            gen: gen.array(gen.bytes({ min: 0, max: 64 }), { min: 2, max: 2 }),
            trials: 100,
            seed: 201,
        });
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => compare(x, u8([1])));
        verify.hostileArgs(a, (x) => compare(u8([1]), x));
    });
});

m.fn("equal", (t) => {
    t.it("matches JS reference oracle", (a) => {
        verify.differential(a, {
            impl: ([x, y]) => equal(x, y),
            oracle: ([x, y]) => refCompare(x, y) === 0,
            gen: gen.array(gen.bytes({ min: 0, max: 32 }), { min: 2, max: 2 }),
            trials: 80,
            seed: 202,
        });
        const buf = u8([1, 2, 3, 4]);
        a.expect(equal(buf, buf.slice())).toBe(true);
        a.expect(equal(u8([]), u8([]))).toBe(true);
    });
});

m.fn("indexOf", (t) => {
    t.it("matches JS reference oracle over random buffers, needles, and offsets", (a) => {
        const pairGen = gen.record({
            buf: gen.bytes({ min: 0, max: 48 }),
            needle: gen.bytes({ min: 0, max: 6 }),
            from: gen.int(-4, 52),
        });
        verify.differential(a, {
            impl: ({ buf, needle, from }) => indexOf(buf, needle, from),
            oracle: ({ buf, needle, from }) => refIndexOf(buf, needle, from),
            gen: pairGen,
            trials: 120,
            seed: 203,
        });
    });

    t.it("matches JS reference oracle for single-byte needles", (a) => {
        const byteGen = gen.record({
            buf: gen.bytes({ min: 0, max: 64 }),
            b: gen.int(0, 255),
            from: gen.int(-3, 66),
        });
        verify.differential(a, {
            impl: ({ buf, b, from }) => indexOf(buf, b, from),
            oracle: ({ buf, b, from }) => refIndexOf(buf, b, from),
            gen: byteGen,
            trials: 100,
            seed: 204,
        });
    });

    t.it("rejects non-integer fromIndex and hostile args", (a) => {
        a.expect(() => indexOf(u8([1, 2, 3]), 2, 0.5)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => indexOf(x, 0));
    });
});

m.fn("lastIndexOf", (t) => {
    t.it("matches JS reference oracle over random buffers and needles", (a) => {
        const pairGen = gen.record({
            buf: gen.bytes({ min: 0, max: 48 }),
            needle: gen.bytes({ min: 0, max: 6 }),
            from: gen.int(-4, 52),
        });
        verify.differential(a, {
            impl: ({ buf, needle, from }) => lastIndexOf(buf, needle, from),
            oracle: ({ buf, needle, from }) => refLastIndexOf(buf, needle, from),
            gen: pairGen,
            trials: 120,
            seed: 205,
        });
    });

    t.it("matches JS reference oracle for single-byte needles", (a) => {
        const byteGen = gen.record({
            buf: gen.bytes({ min: 0, max: 64 }),
            b: gen.int(0, 255),
            from: gen.int(-3, 66),
        });
        verify.differential(a, {
            impl: ({ buf, b, from }) => lastIndexOf(buf, b, from),
            oracle: ({ buf, b, from }) => refLastIndexOf(buf, b, from),
            gen: byteGen,
            trials: 100,
            seed: 206,
        });
    });
});

m.fn("contains", (t) => {
    t.it("agrees with indexOf !== -1", (a) => {
        const pairGen = gen.record({
            buf: gen.bytes({ min: 0, max: 40 }),
            needle: gen.bytes({ min: 0, max: 5 }),
        });
        verify.differential(a, {
            impl: ({ buf, needle }) => contains(buf, needle),
            oracle: ({ buf, needle }) => refIndexOf(buf, needle, 0) !== -1,
            gen: pairGen,
            trials: 80,
            seed: 207,
        });
    });
});

m.fn("count", (t) => {
    t.it("matches JS reference non-overlapping count oracle", (a) => {
        const pairGen = gen.record({
            buf: gen.bytes({ min: 0, max: 48 }),
            needle: gen.bytes({ min: 0, max: 4 }),
            from: gen.int(-3, 50),
        });
        verify.differential(a, {
            impl: ({ buf, needle, from }) => count(buf, needle, from),
            oracle: ({ buf, needle, from }) => refCount(buf, needle, from),
            gen: pairGen,
            trials: 120,
            seed: 208,
        });
    });
});

m.fn("concat", (t) => {
    t.property("preserves total length and byte order", { seed: 209, trials: 60 },
        [gen.array(gen.bytes({ min: 0, max: 20 }), { min: 0, max: 8 })],
        (a, parts) => {
            const out = concat(parts);
            a.expect(out).toBeInstanceOf(Uint8Array);
            let total = 0;
            for (const p of parts) total += p.length;
            a.eq(out.length, total);
            let off = 0;
            for (const p of parts) {
                for (let i = 0; i < p.length; i++) {
                    a.eq(out[off + i], p[i]);
                }
                off += p.length;
            }
        }
    );

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => concat(x));
    });
});

m.fn("copy", (t) => {
    t.it("copies across distinct buffers and handles overlapping regions safely", (a) => {
        const dst = u8([0, 0, 0, 0, 0, 0]);
        const src = u8([10, 20, 30, 40]);
        a.expect(copy(dst, src, 1, 1, 2)).toBe(2);
        a.expect(dst).toEqual(u8([0, 20, 30, 0, 0, 0]));

        // Overlapping forward shift: [1,2,3,4,5,6] -> copy(buf, buf, 2, 0, 4) -> [1,2,1,2,3,4]
        const fwd = u8([1, 2, 3, 4, 5, 6]);
        a.expect(copy(fwd, fwd, 2, 0, 4)).toBe(4);
        a.expect(fwd).toEqual(u8([1, 2, 1, 2, 3, 4]));

        // Overlapping backward shift: [1,2,3,4,5,6] -> copy(buf, buf, 0, 2, 4) -> [3,4,5,6,5,6]
        const bwd = u8([1, 2, 3, 4, 5, 6]);
        a.expect(copy(bwd, bwd, 0, 2, 4)).toBe(4);
        a.expect(bwd).toEqual(u8([3, 4, 5, 6, 5, 6]));
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => copy(x, u8([1])));
        verify.hostileArgs(a, (x) => copy(u8([1]), x));
    });
});

m.fn("isValidUtf8", (t) => {
    t.param("valid and invalid UTF-8 sequences", [
        { data: u8([]), want: true },
        { data: u8([0x00, 0x7f]), want: true },
        { data: u8([0xc2, 0x80]), want: true }, // U+0080
        { data: u8([0xc1, 0xbf]), want: false }, // overlong 2-byte
        { data: u8([0xe0, 0xa0, 0x80]), want: true }, // U+0800
        { data: u8([0xe0, 0x9f, 0xbf]), want: false }, // overlong 3-byte
        { data: u8([0xed, 0xa0, 0x80]), want: false }, // UTF-16 surrogate U+D800
        { data: u8([0xf0, 0x90, 0x80, 0x80]), want: true }, // U+10000
        { data: u8([0xf4, 0x8f, 0xbf, 0xbf]), want: true }, // U+10FFFF
        { data: u8([0xf4, 0x90, 0x80, 0x80]), want: false }, // U+110000
        { data: u8([0xe2, 0x82]), want: false }, // truncated
        { data: "hello 🚀", want: true },
        { data: "\uD800", want: false },
    ], (a, row) => {
        a.expect(isValidUtf8(row.data)).toBe(row.want);
    });
});

m.fn("isValidUtf16", (t) => {
    t.param("valid and invalid UTF-16LE byte sequences", [
        { data: u8([]), want: true },
        { data: u8([0x41, 0x00]), want: true }, // 'A'
        { data: u8([0x41]), want: false }, // odd length
        { data: u8([0x3d, 0xd8, 0x80, 0xde]), want: true }, // U+1F680 🚀
        { data: u8([0x00, 0xd8]), want: false }, // lone high surrogate
        { data: u8([0x00, 0xdc]), want: false }, // lone low surrogate
        { data: u8([0x00, 0xdc, 0x00, 0xd8]), want: false }, // reversed surrogates
    ], (a, row) => {
        a.expect(isValidUtf16(row.data)).toBe(row.want);
    });
});

m.fn("countUtf8", (t) => {
    t.property("matches Unicode code point count for UTF-8 strings", { seed: 210, trials: 80 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            const expected = [...s].length;
            a.eq(countUtf8(s), expected);
            a.eq(countUtf8(encode(s, "utf-8")), expected);
        }
    );
});

m.fn("countUtf16", (t) => {
    t.property("matches Unicode code point count for UTF-16LE bytes", { seed: 211, trials: 80 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            const u16 = utf8ToUtf16(s);
            a.eq(countUtf16(u16), [...s].length);
        }
    );
});

m.fn("latin1ToUtf8", (t) => {
    t.property("roundtrips with utf8ToLatin1 for all byte values 0..255", { seed: 212, trials: 100 },
        [gen.bytes({ min: 0, max: 96 })],
        (a, raw) => {
            const u8buf = latin1ToUtf8(raw);
            a.ok(isValidUtf8(u8buf));
            const back = utf8ToLatin1(u8buf);
            a.deep(back, raw);
        }
    );
});

m.fn("utf8ToLatin1", (t) => {
    t.it("throws RangeError on invalid UTF-8 or code points > 0xFF", (a) => {
        a.expect(() => utf8ToLatin1("€")).toThrow(RangeError);
        a.expect(() => utf8ToLatin1("🚀")).toThrow(RangeError);
        a.expect(() => utf8ToLatin1(u8([0xff]))).toThrow(RangeError);
        a.expect(() => utf8ToLatin1(u8([0xc2]))).toThrow(RangeError);
    });
});

m.fn("utf8ToUtf16", (t) => {
    t.property("roundtrips with utf16ToUtf8 over arbitrary valid UTF-8 strings", { seed: 213, trials: 100 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            const utf8Bytes = encode(s, "utf-8");
            const u16 = utf8ToUtf16(utf8Bytes);
            a.ok(isValidUtf16(u16));
            const back = utf16ToUtf8(u16);
            a.deep(back, utf8Bytes);
        }
    );

    t.it("throws RangeError on malformed UTF-8", (a) => {
        a.expect(() => utf8ToUtf16(u8([0xff]))).toThrow(RangeError);
        a.expect(() => utf8ToUtf16(u8([0xed, 0xa0, 0x80]))).toThrow(RangeError);
    });
});

m.fn("utf16ToUtf8", (t) => {
    t.it("throws on odd length or ill-formed surrogate", (a) => {
        a.expect(() => utf16ToUtf8(u8([0x41]))).toThrow(RangeError);
        a.expect(() => utf16ToUtf8(u8([0x00, 0xd8]))).toThrow(RangeError);
        a.expect(() => utf16ToUtf8(u8([0x00, 0xdc]))).toThrow(RangeError);
    });
});

m.fn("decode", (t) => {
    t.it("decodes utf-8 and legacy charsets and rejects unknown labels", (a) => {
        a.expect(decode(u8([0x63, 0x61, 0x66, 0xe9]), "latin1")).toBe("café");
        a.expect(decode(u8([0x80]), "windows-1252")).toBe("€");
        a.expect(decode(u8([0x68, 0x69]), "utf-8")).toBe("hi");
        a.expect(() => decode(u8([0x41]), "no-such-charset-xyz")).toThrow(RangeError);
    });

    t.it("rejects hostile arguments", (a) => {
        verify.hostileArgs(a, (x) => decode(x, "utf-8"));
    });
});

m.fn("encode", (t) => {
    t.it("encodes utf-8 (lone surrogate -> U+FFFD) and legacy charsets (unexpressible -> ?)", (a) => {
        a.expect(encode("café", "latin1")).toEqual(u8([0x63, 0x61, 0x66, 0xe9]));
        a.expect(encode("a€b", "latin1")).toEqual(u8([0x61, 0x3f, 0x62]));
        a.expect(encode("\uD800", "utf-8")).toEqual(u8([0xef, 0xbf, 0xbd]));
        a.expect(() => encode("hi", "no-such-charset-xyz")).toThrow(RangeError);
    });

    t.property("utf-8 encode/decode roundtrips valid UTF-8 strings", { seed: 214, trials: 80 },
        [gen.utf8({ min: 0, max: 64 })],
        (a, s) => {
            a.eq(decode(encode(s, "utf-8"), "utf-8"), s);
        }
    );
});

m.fn("encodingExists", (t) => {
    t.it("checks known labels case-insensitively and rejects unknown", (a) => {
        a.expect(encodingExists("utf-8")).toBe(true);
        a.expect(encodingExists("UTF-8")).toBe(true);
        a.expect(encodingExists("utf8")).toBe(true);
        a.expect(encodingExists("latin1")).toBe(true);
        a.expect(encodingExists("not-a-real-encoding")).toBe(false);
    });
});

m.fn("encodings", (t) => {
    t.it("returns non-empty list starting with utf-8 and preserves prototype integrity", (a) => {
        verify.prototypeIntegrity(a, () => {
            const list = encodings();
            a.expect(Array.isArray(list)).toBe(true);
            a.expect(list.length).toBeGreaterThan(0);
            a.expect(list[0]).toBe("utf-8");
            a.expect(list).toContain("utf-8");
            for (const label of list) {
                a.expect(encodingExists(label)).toBe(true);
            }
            a.expect({ first: list[0], count: list.length }).toEqual({
                first: match.stringContaining("utf"),
                count: match.predicate((n) => n >= 1, "at least one encoding"),
            });
        });
    });
});

m.run();
