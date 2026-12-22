// The cases of the digest families; each function has its own file so a change to one reruns only that one.
import "./data_hash.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { sanScale } from "../lib/parametric.js";
import { unb64, detachedView, returnsOrThrowsError } from "../lib/worstcase.js";

const hex = (u) => u.toHex();
const vectors = () => load("hash/hash").cases.filter((c, i, all) => i % sanScale(1, 4) === 0 || i >= all.length - 2);

function utf8(t, fns) {
    t.test("a string argument is its UTF-8 bytes", (a) => {
        const te = new TextEncoder();
        for (const s of inputs("hash/utf8_strings", sanScale(300, 60), (rng) => rng.wideStr(rng.int(60)).toWellFormed())) {
            for (const f of fns) a.eq(String(f(s)), String(f(te.encode(s))), JSON.stringify(s));
        }
    });
}

export async function fixed(t, id, one, oneHex) {
    t.test("bytes and hex match the vectors", (a) => {
        for (const c of vectors()) {
            const raw = unb64(c.in);
            a.eq(oneHex(raw), c[id], "len " + raw.length);
            a.eq(hex(one(raw)), c[id], "bytes len " + raw.length);
        }
    });
    utf8(t, [oneHex]);
    await t.run();
}

export async function checksum(t, id, fn) {
    t.test("matches the vectors", (a) => {
        for (const c of vectors()) a.eq(fn(unb64(c.in)), c[id], "len " + unb64(c.in).length);
    });
    utf8(t, [fn]);
    await t.run();
}

export async function extendable(t, id, one, oneHex) {
    t.test("matches the vectors at every output length they hold", (a) => {
        for (const c of vectors()) {
            const raw = unb64(c.in);
            a.eq(oneHex(raw, c.xlen), c[id], "in " + raw.length + " out " + c.xlen);
            a.eq(hex(one(raw, c.xlen)), c[id], "bytes");
        }
    });
    utf8(t, [oneHex]);
    await t.run();
}

export async function blake2(t, id, lenKey, keyKey, one, oneHex) {
    t.test("every output length, unkeyed and keyed", (a) => {
        for (const c of vectors()) {
            const raw = unb64(c.in), len = c[lenKey], key = unb64(c[keyKey]);
            a.eq(oneHex(raw, len), c[id], "len " + len + " in " + raw.length);
            a.eq(hex(one(raw, len)), c[id]);
            a.eq(oneHex(raw, { key, length: len }), c[id + "keyed"], "key " + key.length + " in " + raw.length);
        }
    });
    utf8(t, [oneHex]);
    await t.run();
}

export async function detached(t, fns) {
    t.test("a detached view is refused or read as empty, never garbage", (a) => {
        for (const f of fns) {
            try { const r = f(detachedView()); a.eq(String(r), String(f(""))); }
            catch (e) { a.ok(e instanceof TypeError, String(e)); }
        }
    });
}

export function lengthHook(t, one) {
    t.test("resizing or transferring the input from an option hook is refused or harmless", (a) => {
        const data = new Uint8Array(new ArrayBuffer(4096, { maxByteLength: 8192 })).fill(7);
        returnsOrThrowsError(a, () => one(data, { get length() { data.buffer.resize(0); return 32; } }), "resize");
        const data2 = new Uint8Array(4096).fill(7);
        returnsOrThrowsError(a, () => one(data2, { get length() { data2.buffer.transfer(); return 32; } }), "transfer");
    });
}
