// lib/inhook.js -- hooks that run user code in the middle of a native method: close attempts, option getters, setters on prototypes.
export const BUSY = /while one of its methods is running/;

export function trap(fn) {
    const t = { n: 0, got: "not called" };
    t.run = () => {
        if (t.n++) return;
        try { fn(); t.got = "done"; } catch (e) { t.got = String(e.message); }
    };
    return t;
}

export const onGet = (t, key, value, base = {}) => Object.defineProperty({ ...base }, key, { enumerable: true, get() { t.run(); return value; } });

export function withSetter(proto, key, hook, body) {
    Object.defineProperty(proto, key, { configurable: true, set() { hook(); } });
    try { return body(); } finally { delete proto[key]; }
}

export async function withRegExp(hook, body) {
    const real = globalThis.RegExp;
    globalThis.RegExp = function () { hook(); return {}; };
    try { return await body(); } finally { globalThis.RegExp = real; }
}

export const refused = (a, t) => a.ok(BUSY.test(t.got), "close inside the hook is refused: " + t.got);
