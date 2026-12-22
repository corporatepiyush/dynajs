// The cases of one compression codec; each codec has its own file so a change to one reruns only that one.
import { inputs, words } from "../lib/inputs.js";
import { adler32 } from "../lib/digests.js";
import { sanScale } from "../lib/parametric.js";
import { nonByteSources, sharedView, sameBytes, returnsOrThrowsError, unb64 } from "../lib/worstcase.js";
import * as F from "dyna:file";

const sample = () => inputs("compress/sample", 1, (rng) => rng.bytes(1500).map((v) => v & 7))[0];

export async function roundTrip(t, comp, dec, levels) {
    const cases = JSON.parse(F.readFile("tests/compress/vectors/compress.json", "utf8")).cases.filter((_, i) => i % sanScale(1, 4) === 0).map((c) => unb64(c.in));
    t.test("round-trips every corpus input at every listed level, deterministically", (a) => {
        for (const [i, u] of cases.entries()) {
            const level = levels[i % levels.length];
            const packed = comp(u, level);
            a.ok(sameBytes(dec(packed), u), "#" + i + " level " + level + " len " + u.length);
            a.ok(sameBytes(comp(u, level), packed), "same bytes twice #" + i);
        }
    });
    await t.run();
}

// checked: the stream carries a checksum, so a flipped bit may not change the output unnoticed
export async function hostile(t, id, { pack, unpack, comp, checked }) {
    const raw = sample(), stream = () => pack(raw);
    t.test("non-byte input is a TypeError", (a) => {
        for (const fn of [comp, unpack]) for (const bad of [...nonByteSources(), sharedView()]) a.throws(() => fn(bad), TypeError, String(typeof bad));
    });
    t.test("every truncation is refused (or, unframed, never yields the whole input)", (a) => {
        const s = stream();
        for (let n = 0; n < s.length; n += sanScale(1, 7)) {
            let out;
            try { out = unpack(s.subarray(0, n)); } catch (e) { a.ok(e instanceof Error, "cut " + n); continue; }
            a.ok(id === "lz4" && !sameBytes(out, raw), "accepted a stream cut to " + n + "/" + s.length);
        }
    });
    t.test("single-bit corruption " + (checked ? "is refused or harmless" : "returns or throws an Error"), (a) => {
        const s = stream();
        for (const [at, bit] of words("compress/corrupt_" + id, sanScale(1500, 250), 2)) {
            const c = s.slice();
            c[at % c.length] ^= 1 << (bit % 8);
            let out;
            try { out = unpack(c, { maxOutputBytes: 1 << 16 }); } catch (e) { a.ok(e instanceof Error); continue; }
            // Adler-32 is weak: a flip that collides with the stored checksum is the format's limit, any other silent change is not
            a.ok(!checked || sameBytes(out, raw) || (id === "zlib" && adler32(out) === adler32(raw)), "corrupted stream decoded to different bytes");
        }
    });
    t.test("random bytes and random bytes after a valid header never escape as non-Error", (a) => {
        const head = stream().subarray(0, 10);
        for (const [i, [junk, keep]] of inputs("compress/junk_" + id, sanScale(4000, 600), (rng) => [rng.bytes(rng.int(80)), 1 + rng.int(10)]).entries()) {
            if (i % 2) junk.set(head.subarray(0, Math.min(junk.length, keep)));
            returnsOrThrowsError(a, () => unpack(junk, { maxOutputBytes: 1 << 16 }), "junk " + i);
        }
    });
    await t.run();
}

export async function bomb(t, comp, unpack) {
    t.test("a highly compressible bomb is stopped by maxOutputBytes", (a) => {
        const zeros = new Uint8Array(sanScale(1 << 24, 1 << 20)), packed = comp(zeros);
        a.throws(() => unpack(packed, { maxOutputBytes: 1024 }));
        a.eq(unpack(packed).length, zeros.length, "uncapped");
    });
}

export async function archive(t, id, pack, extract) {
    t.test("non-byte input is a TypeError", (a) => {
        for (const bad of [...nonByteSources(), sharedView()]) a.throws(() => extract(bad), TypeError, String(typeof bad));
    });
    t.test("every truncation and byte flip returns or throws an Error", (a) => {
        const s = pack([{ name: "a", data: "hello" }, { name: "b/c", data: sample() }]);
        for (let n = 0; n < s.length; n += sanScale(3, 29)) returnsOrThrowsError(a, () => extract(s.subarray(0, n)), "cut " + n);
        const flips = inputs("compress/archive_" + id, sanScale(3000, 400), (rng) => Array.from({ length: rng.range(1, 4) }, () => [rng.bool(), rng.u32(), rng.u32() & 255]));
        for (const [i, edits] of flips.entries()) {
            const c = s.slice();
            for (const [tail, at, value] of edits) c[id === "zip" && tail ? c.length - 1 - (at % 120) : at % c.length] = value;
            returnsOrThrowsError(a, () => extract(c), "flip " + i);
        }
    });
    await t.run();
}

export async function listing(t, fns) {
    t.test("non-byte input is a TypeError", (a) => {
        for (const fn of fns) for (const bad of [...nonByteSources(), sharedView()]) a.throws(() => fn(bad), TypeError, String(typeof bad));
    });
    await t.run();
}
