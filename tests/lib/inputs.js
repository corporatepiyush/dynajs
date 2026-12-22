// Seeded inputs built in memory by the test that uses them; nothing is read from or written to disk.
import { makeRng } from "./parametric.js";

function hash(s) {
    let h = 0x811c9dc5;
    for (let i = 0; i < s.length; i++) h = Math.imul(h ^ s.charCodeAt(i), 0x01000193) >>> 0;
    return h;
}

/** `count` cases of "<module>/<name>"; build(rng, i) makes case i. The same name always gives the same cases. */
export function inputs(name, count, build) {
    const rng = makeRng(hash(name));
    return Array.from({ length: count }, (_, i) => build(rng, i));
}

/** count lists of `each` random 32-bit words, for choices that depend on a length only the run knows. */
export function words(name, count, each) {
    return inputs(name, count, (rng) => Array.from({ length: each }, () => rng.u32()));
}

/** The same stream of cases as inputs(), `size` at a time, so only one batch is alive. */
export function* batches(name, total, size, build) {
    const rng = makeRng(hash(name));
    for (let at = 0; at < total; at += size) yield Array.from({ length: Math.min(size, total - at) }, (_, i) => build(rng, at + i));
}
