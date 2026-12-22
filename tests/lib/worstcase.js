// Shared hostile inputs for the *_parametric_worst_case.js suites.

/** Values that are never a byte view or a string. */
export function nonByteSources() {
    return [undefined, null, true, false, 0, 1, -1, NaN, Infinity, 1n, Symbol("x"), {}, [], [1, 2, 3], () => {},
        { length: 4, 0: 1 }, new Date(0), /x/, new Map(), Promise.resolve(1), new Uint16Array(4), new Int16Array(4),
        new Uint32Array(4), new Float32Array(4), new Float64Array(4), new BigInt64Array(2)];
}

/** Values that are never a string (a String object is left out: whether it coerces is not specified). */
export function nonStrings() {
    return [undefined, null, true, 0, 1.5, NaN, 1n, Symbol("x"), {}, [], () => {}, new Uint8Array(2)];
}

/** An object whose every coercion hook throws `marker`. */
export function throwingCoercer(marker) {
    const boom = () => { throw marker; };
    return { valueOf: boom, toString: boom, [Symbol.toPrimitive]: boom };
}

/** A Proxy that throws `marker` from every trap. */
export function hostileProxy(marker, target = {}) {
    const boom = () => { throw marker; };
    return new Proxy(target, { get: boom, has: boom, ownKeys: boom, getOwnPropertyDescriptor: boom, getPrototypeOf: boom });
}

export function detachedView(n = 8) {
    const u = new Uint8Array(n);
    u.buffer.transfer();
    return u;
}

export function sharedView(n = 8) {
    return new Uint8Array(new SharedArrayBuffer(n));
}

/** A view of `bytes` placed inside a larger buffer with 0xA5 guards on both sides. */
export function guarded(n, pad = 24) {
    const whole = new Uint8Array(n + pad * 2).fill(0xa5);
    return {
        view: whole.subarray(pad, pad + n),
        intact(used = n) {
            for (let i = 0; i < pad; i++) if (whole[i] !== 0xa5) return false;
            for (let i = pad + used; i < whole.length; i++) if (whole[i] !== 0xa5) return false;
            return true;
        },
    };
}

export function unb64(s) {
    return Uint8Array.fromBase64(s);
}

export function sameBytes(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

/** Every value the call may produce is a return or an Error; anything else thrown is a failure. */
export function returnsOrThrowsError(a, fn, msg) {
    try { fn(); } catch (e) { a.ok(e instanceof Error, msg + ": threw a non-Error " + String(e)); return; }
    a.ok(true);
}
