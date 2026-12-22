// Builds this folder's reference data in memory; importing the module is what builds it.
import { put, Buffer } from "../lib/memory.js";
import { createHash } from "../lib/digests.js";
import { corpus, b64 } from "../lib/gen_corpus.mjs";

function base32(u, A) {
    let out = "", acc = 0, bits = 0;
    for (const c of u) {
        acc = ((acc << 8) | c) & 0xffff;
        bits += 8;
        while (bits >= 5) { bits -= 5; out += A[(acc >> bits) & 31]; }
    }
    if (bits) out += A[(acc << (5 - bits)) & 31];
    while (out.length % 8) out += "=";
    return out;
}

function ascii85(u) {
    let out = "";
    for (let i = 0; i < u.length; i += 4) {
        const n = Math.min(4, u.length - i);
        let v = 0;
        for (let j = 0; j < 4; j++) v = v * 256 + (j < n ? u[i + j] : 0);
        if (v === 0 && n === 4) { out += "z"; continue; }
        const d = [];
        for (let j = 0; j < 5; j++) { d.unshift(String.fromCharCode(33 + (v % 85))); v = Math.floor(v / 85); }
        out += d.slice(0, n + 1).join("");
    }
    return out;
}

export function baseX(u, A) {
    let z = 0;
    while (z < u.length && u[z] === 0) z++;
    let n = 0n;
    for (const c of u) n = n * 256n + BigInt(c);
    const d = [], B = BigInt(A.length);
    while (n > 0n) { d.push(A[Number(n % B)]); n /= B; }
    return A[0].repeat(z) + d.reverse().join("");
}

const sha = (u) => createHash("sha256").update(u).digest();
const B58 = "123456789ABCDEFGHJKLMNPQRSTUVWXYZabcdefghijkmnopqrstuvwxyz";
const ALPHABETS = ["01", "01234567", "0123456789abcdef", "0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ", B58,
    "ba", "!@#$%", Array.from({ length: 95 }, (_, i) => String.fromCharCode(32 + i)).join("")];

const inputs = corpus(0x5eed01, { dense: 200, max: 4096, perShape: 14 });
const cases = inputs.map((u, i) => {
    let alpha = i % ALPHABETS.length;
    if (u.length <= 700 && baseX(u, ALPHABETS[alpha]).length > 4096) alpha = 4;
    return {
        in: b64(u),
        hex: Buffer.from(u).toString("hex"),
        url: Buffer.from(u).toString("base64url"),
        b32: base32(u, "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567"),
        b32h: base32(u, "0123456789ABCDEFGHIJKLMNOPQRSTUV"),
        b85: ascii85(u),
        ...(u.length <= 700 ? { b58: baseX(u, B58), b58c: baseX(Buffer.concat([u, sha(sha(u)).subarray(0, 4)]), B58), alpha, x: baseX(u, ALPHABETS[alpha]) } : {}),
    };
});
put("encoding/codecs", ({ alphabets: ALPHABETS, cases }));
