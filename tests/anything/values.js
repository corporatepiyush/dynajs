// Turns a saved recipe into a hostile value. All recipes of one call share a resizable buffer that hooks may pull away.

export class Hook extends Error {}

export function makeContext() {
    const ab = new ArrayBuffer(64, { maxByteLength: 1024 });
    new Uint8Array(ab).forEach((_, i, u) => (u[i] = i * 7 + 1));
    return { ab, args: [], busy: false, budget: 200 };
}

// a hook never re-enters itself and acts a bounded number of times, so it cannot be the cause of a hang
function disturb(ctx, how) {
    if (ctx.busy || ctx.budget-- <= 0) return;
    ctx.busy = true;
    try {
        if (how === 0) ctx.ab.resize(0);
        else if (how === 1) ctx.ab.resize(1024);
        else if (how === 2) ctx.ab.transfer();
        else if (how === 3) for (const v of ctx.args) { if (Array.isArray(v)) v.length = 0; }
        else if (how === 4) for (const v of ctx.args) { if (Array.isArray(v)) v.push(1, "x", null); }
        else if (how === 5) for (const v of ctx.args) { if (v instanceof Map || v instanceof Set) v.clear(); }
    } catch (e) {}
    ctx.busy = false;
}

export function build(d, ctx) {
    if (d === null || typeof d !== "object") return d;
    const [k, x, y] = d;
    const rec = (v) => build(v, ctx);
    switch (k) {
        case "undef": return undefined;
        case "num": return Number(x);
        case "big": return BigInt(x);
        case "sym": return Symbol(x);
        case "rep": return x.repeat(y);
        case "arr": return x.map(rec);
        case "obj": { const o = {}; for (const [key, v] of x) Object.defineProperty(o, key, { value: rec(v), enumerable: true, writable: true, configurable: true }); return o; }
        case "nullproto": return Object.assign(Object.create(null), rec(["obj", x]));
        case "frozen": return Object.freeze(rec(x));
        case "cycle": { const o = rec(x); if (o !== null && typeof o === "object" && Object.isExtensible(o)) { if (Array.isArray(o)) o.push(o); else o.self = o; } return o; }
        case "deep": { let v = rec(y); for (let i = 0; i < x; i++) v = i % 2 ? [v] : { a: v }; return v; }
        case "like": return { length: Number(x), 0: rec(y), 1: "b" };
        case "getter": { const o = {}; Object.defineProperty(o, x, { enumerable: true, get() { disturb(ctx, y); if (y === 6) throw new Hook("get"); return 1; } }); return o; }
        case "coerce": { const act = () => { disturb(ctx, x); if (x === 6) throw new Hook("coerce"); return rec(y); }; return { valueOf: act, toString: () => String(act()) }; }
        case "toprim": return { [Symbol.toPrimitive]: () => { disturb(ctx, x); return rec(y); } };
        case "proxy": return new Proxy(rec(y), { [x]() { throw new Hook("trap " + x); } });
        case "spy": return new Proxy(rec(y), { get(t, p, r) { disturb(ctx, x); return Reflect.get(t, p, r); } });
        case "revoked": { const r = Proxy.revocable(rec(x), {}); r.revoke(); return r.proxy; }
        case "fn": return function hostile() { disturb(ctx, x); if (x === 6) throw new Hook("call"); return rec(y); };
        case "iter": return { [Symbol.iterator]() { let i = 0; return { next: () => { disturb(ctx, y); if (i === x.length && y === 6) throw new Hook("next"); return i < x.length ? { value: rec(x[i++]), done: false } : { done: true }; } }; } };
        case "thenable": return { then(ok, no) { disturb(ctx, x); if (x % 2) no(new Hook("then")); else ok(rec(y)); } };
        case "u8": return Uint8Array.fromHex(x);
        case "ta": return new globalThis[x](y);
        case "tashared": return new globalThis[x](new SharedArrayBuffer(64));
        // views over the shared resizable buffer: length-tracking or fixed
        case "view": return x === "DataView" ? new DataView(ctx.ab) : y ? new globalThis[x](ctx.ab, 0, 2) : new globalThis[x](ctx.ab);
        case "buffer": return ctx.ab;
        case "detached": { const ab = new ArrayBuffer(8), t = new globalThis[x](ab); ab.transfer(); return t; }
        case "map": return new Map(x.map(([a, b]) => [rec(a), rec(b)]));
        case "set": return new Set(x.map(rec));
        case "date": return new Date(Number(x));
        case "re": { const r = new RegExp(x, y); r.lastIndex = 2 ** 40; return r; }
    }
    throw new Error("unknown recipe " + k);
}
