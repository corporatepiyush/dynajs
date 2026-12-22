// covers: contract dyna:compress.Dictionary -- Compressor and Dictionary objects round-trip generated payloads
import "../bytes/data_bytes.js";
import { load } from "../lib/memory.js";
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { sameBytes, unb64 } from "../lib/worstcase.js";
import { Compressor, Dictionary } from "dyna:compress";

const t = suite("compress-objects-parametric-Dictionary");
const D = load("bytes/bytes");
const PAYLOADS = D.search.filter((_, i) => i % sanScale(2, 8) === 0).map((v) => unb64(v.h)).concat(new Uint8Array(0), new Uint8Array(100000).fill(7));

t.test("Dictionary over random phrase lists; ids follow the list", (a) => {
    const list = inputs("compress/dictionary_text", sanScale(300, 60), (rng) => {
        const W = ["the", "quick", "{\"id\":", ",\"name\":", "é中", "aaaa", "b", " ", "\n", "}"];
        const phrases = Array.from({ length: 1 + rng.int(20) }, () => rng.pick(W) + rng.pick(W));
        let text = "";
        for (let k = rng.int(60); k > 0; k--) text += rng.int(4) ? rng.pick(phrases) : rng.pick(W);
        return { phrases, text };
    });
    for (const { phrases, text } of list) {
        const d = new Dictionary(phrases), same = new Dictionary([...phrases]);
        a.eq(d.id, same.id);
        a.eq(d.size, phrases.length);
        const bytes = new TextEncoder().encode(text), packed = d.compress(bytes);
        a.ok(sameBytes(same.decompress(packed), bytes), "round-trip " + JSON.stringify(phrases));
        if (bytes.length > 1) a.throws(() => d.decompress(packed, { maxOutputBytes: bytes.length - 1 }), RangeError);
        d.close(); same.close();
    }
});

await t.run();
