// timeout: 300
// covers: dyna:structures.BitSet
// BitSet records are chunked at every size up to 2^30 bits: a sparse set with a bit at 2^30-1 writes a ~16 KB record
// (no raw 8-bytes-per-word form); raw records of earlier writers (up to 2^24 words) and short chunked ones still load.
// Past 2^22 words a chunked record must end in a set word, so all-empty bomb records stay refused; the 8-bytes-per-word
// charge runs before any allocation, which grows exactly to the declared word count.
import { sections as __kitSections } from "../lib/kit.js";
import { BitSet } from "dyna:structures";
import { CRC32C } from "dyna:hash";
const __kitS = __kitSections("test_structures_bit_set_huge_record", { chain: true });

let n = 0, fails = 0;
const J = (x) => JSON.stringify(x);
function eq(a, b, m) { n++; if (J(a) !== J(b)) { fails++; print("FAIL " + m + ": got " + J(a) + ", want " + J(b)); } }
function throws(fn, ctor, m) {
    n++;
    try { fn(); } catch (e) { if (!(e instanceof ctor)) { fails++; print("FAIL " + m + ": threw " + e.name + ": " + e.message); } return e; }
    fails++; print("FAIL " + m + ": did not throw");
}
function u32(v) { return [v & 0xff, (v >>> 8) & 0xff, (v >>> 16) & 0xff, (v >>> 24) & 0xff]; }
function frame(payload) {
    const len = payload.length, out = new Uint8Array(20 + len + 4);
    out.set([0x44, 0x59, 0x4e, 0x53, 1, 0, 1, 0, 0, 0, 0, 0, ...u32(len), 0, 0, 0, 0], 0);
    out.set(payload, 20);
    out.set(u32(CRC32C(out.subarray(0, 20 + len)) >>> 0), 20 + len);
    return out;
}
function chunked(words, chunks) {
    const head = [...u32(0xFFFFFFFF), ...u32(words), ...u32(Math.ceil(words / 1024))];
    const body = chunks.flat(), out = new Uint8Array(head.length + body.length);
    out.set(head, 0); out.set(body, head.length);
    return out;
}
const empties = (k) => Array.from({ length: k }, () => [0]);

__kitS.section("sparse sets past 2^22 words write small chunked records and round trip", () => {
    for (const bits of [[2 ** 30 - 1], [0, 2 ** 30 - 1], [2 ** 28, 2 ** 29 + 7], [(2 ** 22) * 64, (2 ** 22) * 64 + 1]]) {
        const b = BitSet.from(bits), rec = b.serialize(), back = BitSet.deserialize(rec);
        eq([rec.length < 20000, new DataView(rec.buffer, rec.byteOffset + 20).getUint32(0, true), back.toArray(), back.equals(b)], [true, 0xFFFFFFFF, bits, true], "bits " + bits + " (" + rec.length + " B)");
        eq(back.bytes, 16 + 8 * (Math.floor(bits[bits.length - 1] / 64) + 1), "bits " + bits + ": exactly the declared words allocated");
    }
    const dense = new BitSet();
    for (let i = 0; i < 4096; i++) dense.set(2 ** 28 + i * 97);
    eq(BitSet.deserialize(dense.serialize()).equals(dense), true, "a scattered set past 2^22 words round trips");
});

__kitS.section("raw records of earlier writers still load", () => {
    const words = 2 ** 22 + 2, raw = new Uint8Array(4 + 8 * words);
    raw.set(u32(words), 0);
    raw[4] = 0b101; raw[4 + 8 * (words - 1) + 7] = 0x80; raw[4 + 8 * 1000] = 1;
    const b = BitSet.deserialize(frame(raw));
    eq([b.count, b.toArray()], [4, [0, 2, 64000, words * 64 - 1]], "a raw 2^22+2-word record (earlier writers' form)");
    eq(BitSet.deserialize(b.serialize()).equals(b), true, "and re-serializes chunked");
    const old = BitSet.deserialize(frame(chunked(2048, [[1, 1, 0, 5, 0], [0]])));
    eq(old.toArray(), [5], "a short chunked record with a trailing empty chunk (capacity-sized writer) loads");
});

__kitS.section("bomb records past 2^22 words stay refused", () => {
    for (const w of [2 ** 22 + 1, 2 ** 22 + 1024, 2 ** 23, 2 ** 24])
        throws(() => BitSet.deserialize(frame(chunked(w, empties(Math.ceil(w / 1024))))), Error, w + " words of empty chunks");
    const firstOnly = chunked(2 ** 24, [[1, 1, 0, 0, 0], ...empties(16383)]);
    throws(() => BitSet.deserialize(frame(firstOnly)), Error, "2^24 words with only the first chunk set (last word zero)");
    const lastZero = chunked(2 ** 22 + 2, [...empties(4096), [1, 1, 0, 0, 0]]);
    throws(() => BitSet.deserialize(frame(lastZero)), Error, "past 2^22 words a last chunk whose last word is zero");
    throws(() => BitSet.deserialize(frame(chunked(2 ** 24 + 1, empties(16385)))), Error, "past 2^24 words");
    const ok = chunked(2 ** 22 + 2, [...empties(4096), [1, 1, 0, 127, 0]]);
    eq(BitSet.deserialize(frame(ok)).toArray(), [(2 ** 22 + 1) * 64 + 63], "the same record with its last word set loads");
    const lazy = BitSet.deserialize(frame(chunked(2 ** 22, empties(4096))));
    eq([lazy.count, lazy.bytes], [0, 16], "up to 2^22 words trailing empties still load lazily (earlier writers)");
});

__kitS.end();
if (fails === 0) print("test_structures_bit_set_huge_record: all " + n + " checks passed");
else throw new Error("test_structures_bit_set_huge_record: " + fails + " of " + n + " failed");
