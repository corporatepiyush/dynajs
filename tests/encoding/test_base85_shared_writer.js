// covers: c:src/modules/encoding/encoding-base85.c c:src/core/dyn-codec.c
// Base85Encode sizes the string and then encodes; a writer racing a SharedArrayBuffer
// input must not make the second pass write past that size. Mutant: drop the cap
// check in dyn_codec_base85_run (heap overflow, red on ASan).
import { Base85Encode } from "dyna:encoding";
import { suite } from "../lib/kit.js";

const t = suite("base85-shared-writer");

t.test("racing writer", async (a) => {
    const words = new SharedArrayBuffer(1 << 14), flag = new SharedArrayBuffer(4), f = new Int32Array(flag);
    const w = new Worker("tests/core/ta_sort_writer_worker.js");
    w.postMessage({ words, flag });
    while (Atomics.load(f, 0) === 0) await new Promise((r) => setTimeout(r, 1));
    let calls = 0, bad = 0;
    const views = [new Uint8Array(words), new Uint8Array(words, 0, 8), new Uint8Array(words, 0, 7)];
    for (const end = Date.now() + 2000; Date.now() < end; calls++)
        for (const v of views) {
            const s = Base85Encode(v);
            if (s.length > Math.ceil(v.length / 4) * 5 || !/^[!-uz]*$/.test(s)) bad++;
        }
    Atomics.store(f, 0, 2);
    w.onmessage = null;
    a.ok(calls > 0, "calls finished");
    a.eq(bad, 0, "every result is bounded ascii85 text");
});

await t.run();
