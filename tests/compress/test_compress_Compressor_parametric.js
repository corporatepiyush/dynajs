// covers: contract dyna:compress.Compressor -- Compressor and Dictionary objects round-trip generated payloads
import "../bytes/data_bytes.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes, unb64 } from "../lib/worstcase.js";
import { Compressor, Dictionary } from "dyna:compress";

const t = suite("compress-objects-parametric-Compressor");
const D = load("bytes/bytes");
const PAYLOADS = D.search.filter((_, i) => i % sanScale(2, 8) === 0).map((v) => unb64(v.h)).concat(new Uint8Array(0), new Uint8Array(100000).fill(7));

for (const algo of ["gzip", "deflate", "zlib", "zstd", "br", "brotli", "snappy", "lz4", "lz4frame"]) {
    let probe;
    try { probe = new Compressor({ algo }); } catch { continue; }
    probe.close();
    t.test("Compressor " + algo, (a) => {
        const c = new Compressor({ algo });
        a.eq(c.algo, algo);
        for (const [i, p] of PAYLOADS.entries()) a.ok(sameBytes(c.decompress(c.compress(p)), p), "payload " + i + " length " + p.length);
        a.eq(c.decompress(c.compress("héllo 😀"), { asString: true }), "héllo 😀");
        const big = c.compress(new Uint8Array(100000));
        a.throws(() => c.decompress(big, { maxOutputBytes: 99999 }), RangeError, "cap");
        a.eq(c.decompress(big, { maxOutputBytes: 100000 }).length, 100000);
        c.close(); c.close();
        a.eq(c.closed, true);
        a.throws(() => c.compress("x")); a.throws(() => c.decompress(big));
    });
}

await t.run();
