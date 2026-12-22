// The cases of one byte<->text codec; each codec has its own file so a change to one reruns only that one.
import "./data_codecs.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, nonByteSources, nonStrings, detachedView, sharedView, guarded, sameBytes, returnsOrThrowsError } from "../lib/worstcase.js";

const td = new TextDecoder();

// encCap and decCap are the documented capacities of the *Into forms
export async function codecBest(t, { name, key, enc, dec, encInto, decInto, encCap, decCap }) {
    const step = sanScale(1, 4);
    const mine = load("encoding/codecs").cases.filter((c, i) => i % step === 0 && c[key] !== undefined);
    t.test(name + ": encode and decode match the vectors", (a) => {
        for (const c of mine) {
            const raw = unb64(c.in), want = c[key];
            a.eq(enc(raw), want, "encode len " + raw.length);
            a.ok(sameBytes(dec(want), raw), "decode len " + raw.length);
        }
    });
    t.test(name + ": *Into writes exactly the vector and nothing past the required capacity", (a) => {
        for (const c of mine) {
            const raw = unb64(c.in), want = c[key];
            const out = guarded(encCap(raw.length));
            const n = encInto(raw, out.view);
            a.eq(n, want.length, "encodeInto count len " + raw.length);
            a.eq(td.decode(out.view.subarray(0, n)), want);
            a.ok(out.intact(), "encodeInto wrote outside its view, len " + raw.length);
            const back = guarded(Math.ceil(decCap(want)));
            const m = decInto(want, back.view);
            a.eq(m, raw.length, "decodeInto count len " + raw.length);
            a.ok(sameBytes(back.view.subarray(0, m), raw));
            a.ok(back.intact(), "decodeInto wrote outside its view, len " + raw.length);
        }
    });
    t.test(name + ": every input container and offset gives the same text", (a) => {
        for (const c of mine.filter((_, i) => i % 7 === 0)) {
            const raw = unb64(c.in), want = c[key];
            for (let off = 0; off < 9; off++) {
                const buf = new Uint8Array(raw.length + off + 3).fill(0xee);
                buf.set(raw, off);
                a.eq(enc(buf.subarray(off, off + raw.length)), want);
                a.eq(enc(new DataView(buf.buffer, off, raw.length)), want);
                a.eq(enc(new Int8Array(buf.buffer, off, raw.length)), want);
                a.eq(enc(new Uint8ClampedArray(buf.buffer, off, raw.length)), want);
            }
            a.eq(enc(raw.slice().buffer), want);
        }
    });
    t.test(name + ": a string argument is its UTF-8 bytes, lone surrogates as U+FFFD", (a) => {
        const te = new TextEncoder();
        for (const s of inputs("encoding/utf8_strings", sanScale(600, 100), (rng) => rng.wideStr(rng.int(40)).toWellFormed())) a.eq(enc(s), enc(te.encode(s)), JSON.stringify(s));
        for (const s of ["\uD800", "\uDC00", "a\uD83Db", "\uDE00\uD83D", "x\uDFFF"]) a.eq(enc(s), enc(te.encode(s)), JSON.stringify(s));
    });
    await t.run();
}

export async function codecWorst(t, { name, enc, dec, encInto, decInto, needEnc, needDec, bad: outside, linear, zeros }) {
    t.test("non-byte input to the encoder and *Into is a TypeError", (a) => {
        for (const bad of [...nonByteSources(), sharedView(), detachedView()]) {
            if (ArrayBuffer.isView(bad) && bad.length === 0) continue;
            a.throws(() => enc(bad), TypeError, "encode " + String(typeof bad));
            a.throws(() => encInto(bad, new Uint8Array(64)), TypeError, "encodeInto");
        }
        for (const bad of [null, 5, "out", {}, [], sharedView()]) {
            a.throws(() => encInto("abc", bad), TypeError, "encodeInto out");
            a.throws(() => decInto(enc("abc"), bad), TypeError, "decodeInto out");
        }
    });
    t.test("a non-string to the decoder is a TypeError", (a) => {
        for (const bad of nonStrings()) a.throws(() => dec(bad), TypeError, "decode " + typeof bad);
    });
    t.test("one byte short of the required capacity throws RangeError and writes nothing", (a) => {
        for (const raw of inputs("encoding/short_capacity", sanScale(70, 24), (rng, i) => rng.bytes(i + 1).map((v) => v | 1))) {
            const len = raw.length, text = enc(raw);
            const out = guarded(needEnc(len) - 1);
            a.throws(() => encInto(raw, out.view), RangeError, "encode short len " + len);
            a.ok(out.view.every((v) => v === 0xa5) && out.intact(), "encode short wrote, len " + len);
            const back = guarded(needDec(text) - 1);
            a.throws(() => decInto(text, back.view), RangeError, "decode short len " + len);
            a.ok(back.intact(), "decode short overran, len " + len);
        }
    });
    if (outside) {
        t.test("a character outside the alphabet is a SyntaxError at every position", (a) => {
            const [raw] = inputs("encoding/bad_character_base", 1, (rng) => rng.bytes(60));
            const good = enc(raw);
            for (let i = 0; i < good.length; i += sanScale(1, 6)) for (const c of outside) a.throws(() => dec(good.slice(0, i) + c + good.slice(i + 1)), SyntaxError, "pos " + i + " " + JSON.stringify(c));
        });
    }
    if (zeros) {
        t.test("leading zero bytes survive at every count", (a) => {
            for (let z = 0; z <= 80; z++) for (const tail of [[], [1], [255, 0]]) {
                const raw = new Uint8Array([...new Array(z).fill(0), ...tail]);
                a.ok(sameBytes(dec(enc(raw)), raw), "z=" + z);
            }
        });
    }
    t.test("random text into the decoder returns bytes or throws an Error", (a) => {
        const list = inputs("encoding/decoder_soup", sanScale(6000, 800), (rng) => {
            const pools = ["0123456789abcdefABCDEF", "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567=", "ABCxyz019+/=-_ \n\t", "!\"#$%&'()*+,-./0uz~ \r\n", "a=\0é😀"];
            const pool = pools[rng.int(pools.length)];
            let s = "";
            for (let k = rng.int(48); k > 0; k--) s += pool[rng.int(pool.length)];
            return s;
        });
        for (const s of list) returnsOrThrowsError(a, () => dec(s), JSON.stringify(s));
    });
    if (linear) {
        t.test("a megabyte round-trips", (a) => {
            const [raw] = inputs("encoding/megabyte", 1, (rng) => rng.bytes((1 << 20) + 3));
            a.ok(sameBytes(dec(enc(raw)), raw), name);
        });
    }
    await t.run();
}
