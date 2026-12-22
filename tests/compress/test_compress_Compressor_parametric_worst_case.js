// covers: contract dyna:compress.Compressor -- Compressor and Dictionary bad options, damaged frames, use after close
import { inputs } from "../lib/inputs.js";
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { returnsOrThrowsError, nonByteSources, throwingCoercer, hostileProxy } from "../lib/worstcase.js";
import { Compressor, Dictionary } from "dyna:compress";

const t = suite("compress-objects-worst-case-Compressor");

t.test("bad options and phrase lists are refused", (a) => {
    for (const o of [{ algo: "nope" }, { algo: 1 }, { algo: "gzip", level: 1000 }, { algo: "gzip", level: -1000 }, { algo: "gzip", checksum: true }, { algo: "gzip", dict: "x" }]) {
        a.throws(() => new Compressor(o), undefined, JSON.stringify(o));
    }
    for (const p of [undefined, null, "a", [1], [""], [null], [{}], {}]) a.throws(() => new Dictionary(p), undefined, "phrases " + JSON.stringify(p));
    returnsOrThrowsError(a, () => new Compressor(hostileProxy(new Error("m"))), "proxy");
    returnsOrThrowsError(a, () => new Dictionary([throwingCoercer(new Error("m"))]), "coercer");
});

t.test("wrong input types, damaged and truncated frames", (a) => {
    const damage = inputs("compress/object_damage", sanScale(3000, 500), (rng) => [rng.u32(), rng.u32(), rng.bytes(rng.int(40))]);
    for (const obj of [new Compressor({ algo: "gzip" }), new Dictionary(["abc", "def"])]) {
        for (const bad of nonByteSources()) if (typeof bad !== "string") a.throws(() => obj.compress(bad), TypeError, "compress " + typeof bad);
        const good = obj.compress("abcdefabcdefabc".repeat(20));
        for (let n = 0; n < good.length; n++) returnsOrThrowsError(a, () => obj.decompress(good.subarray(0, n)), "cut " + n);
        for (const [at, bit, noise] of damage) {
            const bad = good.slice();
            bad[at % bad.length] ^= 1 << (bit % 8);
            returnsOrThrowsError(a, () => obj.decompress(bad, { maxOutputBytes: 1 << 16 }), "edit");
            returnsOrThrowsError(a, () => obj.decompress(noise, { maxOutputBytes: 1 << 16 }), "noise");
        }
        obj.close();
        a.throws(() => obj.compress("x"), undefined, "after close");
    }
});

await t.run();
