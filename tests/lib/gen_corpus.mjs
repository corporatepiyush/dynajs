// Seeded input corpus shared by the vector generators (run by node, never by the engine under test).
export function rng(seed) {
    let s = (seed >>> 0) || 1;
    const next = () => { s ^= s << 13; s >>>= 0; s ^= s >>> 17; s ^= s << 5; s >>>= 0; return s; };
    next.int = (n) => next() % n;
    return next;
}

export const SHAPES = {
    random: (r) => r() & 255,
    zeros: () => 0,
    ones: () => 255,
    leadingZeros: (r, i, n) => (i < n >> 1 ? 0 : r() & 255),
    trailingZeros: (r, i, n) => (i >= n >> 1 ? 0 : r() & 255),
    ascii: (r) => 32 + r.int(95),
    highBit: (r) => 128 | (r() & 127),
    ramp: (r, i) => i & 255,
    sparse: (r) => (r.int(16) === 0 ? r() & 255 : 0),
    period: (r, i) => [0xde, 0xad, 0xbe, 0xef, 0][i % 5],
};

function fill(r, shape, n) {
    const u = new Uint8Array(n);
    for (let i = 0; i < n; i++) u[i] = SHAPES[shape](r, i, n);
    return u;
}

/** Every length 0..dense, every power-of-two boundary up to max, plus each shape at a random length. */
export function corpus(seed, { dense = 200, max = 4096, perShape = 25, big = [] } = {}) {
    const r = rng(seed), out = [], names = Object.keys(SHAPES);
    for (let n = 0; n <= dense; n++) out.push(fill(r, "random", n));
    for (let p = 256; p <= max; p *= 2) for (const d of [-2, -1, 0, 1, 2]) out.push(fill(r, "random", p + d));
    for (const shape of names) {
        for (let n = 0; n <= 9; n++) out.push(fill(r, shape, n));
        for (let k = 0; k < perShape; k++) out.push(fill(r, shape, r.int(600)));
    }
    for (const n of big) out.push(fill(r, "random", n));
    return out;
}

export const b64 = (u) => new Uint8Array(u).toBase64();
