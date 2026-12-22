// node tests/compress/gen_compress_vectors.mjs -- writes vectors/compress.json: streams produced by node:zlib for the engine to decode.
import { writeFileSync } from "node:fs";
import * as z from "node:zlib";
import { rng, b64 } from "../lib/gen_corpus.mjs";

const r = rng(0xc0de);
const WORDS = ["the ", "and ", "compress", "ion ", "0000", "\n", "{\"k\":", "}", "é", "中文", "ab", " "];
function input(i) {
    const n = i < 60 ? i : i % 139 === 0 ? 65536 + r.int(5) - 2 : i % 47 === 0 ? 8192 + r.int(9000) : r.int(1200);
    const u = new Uint8Array(n);
    switch (i % 6) {
        case 0: for (let k = 0; k < n; k++) u[k] = r() & 255; break;
        case 1: u.fill(r() & 255); break;
        case 2: { let s = ""; while (s.length < n) s += WORDS[r.int(WORDS.length)]; u.set(new TextEncoder().encode(s).subarray(0, n)); break; }
        case 3: { const p = 1 + r.int(300); for (let k = 0; k < n; k++) u[k] = k < p ? r() & 255 : u[k - p]; break; }
        case 4: for (let k = 0; k < n; k++) u[k] = r.int(3); break;
        default: for (let k = 0; k < n; k++) u[k] = r.int(10) ? 97 + r.int(4) : r() & 255;
    }
    return u;
}
const cases = [];
for (let i = 0; i < 420; i++) {
    const u = input(i), level = i % 10;
    const strategy = [z.constants.Z_DEFAULT_STRATEGY, z.constants.Z_FILTERED, z.constants.Z_HUFFMAN_ONLY, z.constants.Z_RLE, z.constants.Z_FIXED][r.int(5)];
    cases.push({
        in: b64(u),
        gzip: b64(z.gzipSync(u, { level, strategy })),
        raw: b64(z.deflateRawSync(u, { level, strategy, memLevel: 1 + r.int(9), windowBits: 9 + r.int(7) })),
        zlib: b64(z.deflateSync(u, { level })),
        brotli: b64(z.brotliCompressSync(u, { params: { [z.constants.BROTLI_PARAM_QUALITY]: i % 12 } })),
        zstd: b64(z.zstdCompressSync(u, { params: { [z.constants.ZSTD_c_compressionLevel]: 1 + (i % 19), [z.constants.ZSTD_c_checksumFlag]: i % 2 } })),
    });
}
writeFileSync(new URL("./vectors/compress.json", import.meta.url), JSON.stringify({ cases }));
console.log(cases.length, "cases");
