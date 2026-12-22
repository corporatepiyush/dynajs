// Shared by the node generator and the engine replay: builds hostile values from a description and renders what happened.
// Plain ECMAScript only. Every object hook appends to one log, so the order of observable operations is part of the result.

const LIMIT = 400;

export function run(c) {
    const log = [];
    const note = (s) => { if (log.push(s) > LIMIT) throw new Error("budget"); };
    const key = (k) => (typeof k === "symbol" ? k.toString() : k);
    const traced = (target, name) => new Proxy(target, {
        get(t, k, r) { note(name + ".get " + key(k)); return Reflect.get(t, k, r); },
        set(t, k, v, r) { note(name + ".set " + key(k)); return Reflect.set(t, k, v, r); },
        has(t, k) { note(name + ".has " + key(k)); return Reflect.has(t, k); },
        deleteProperty(t, k) { note(name + ".delete " + key(k)); return Reflect.deleteProperty(t, k); },
        defineProperty(t, k, d) { note(name + ".define " + key(k)); return Reflect.defineProperty(t, k, d); },
        getOwnPropertyDescriptor(t, k) { note(name + ".gopd " + key(k)); return Reflect.getOwnPropertyDescriptor(t, k); },
        ownKeys(t) { note(name + ".keys"); return Reflect.ownKeys(t); },
        getPrototypeOf(t) { note(name + ".proto"); return Reflect.getPrototypeOf(t); },
    });
    let receiver;
    const buffers = [];
    function make(d) {
        if (d === null || typeof d !== "object") return d;
        const [kind, x, y, z] = d;
        switch (kind) {
            case "undef": return undefined;
            case "num": return Number(x);
            case "big": return BigInt(x);
            case "sym": return Symbol(x);
            case "arr": return x.map(make);
            case "holes": { const a = new Array(x); for (const [i, v] of y) a[i] = make(v); return a; }
            case "like": { const o = { length: make(x) }; for (const [i, v] of y) o[i] = make(v); return Number(x?.[0] === "num" ? x[1] : 0) > 1000 ? traced(o, "huge") : o; }
            case "obj": return Object.fromEntries(x.map(([k, v]) => [k, make(v)]));
            case "frozen": return Object.freeze(make(x));
            case "sealed": return Object.seal(make(x));
            case "noext": return Object.preventExtensions(make(x));
            case "getter": { const o = make(x); Object.defineProperty(o, y, { get() { note("getter " + y); return make(z); }, enumerable: true, configurable: true }); return o; }
            case "readonly": { const o = make(x); Object.defineProperty(o, y, { value: o[y], writable: false, configurable: false, enumerable: true }); return o; }
            case "proxy": return traced(make(x), "p");
            case "revoked": { const r = Proxy.revocable(make(x), {}); r.revoke(); return r.proxy; }
            case "coerce": return { valueOf() { note("valueOf " + x); return make(y); }, toString() { note("toString " + x); return String(make(y)); } };
            case "throws": return { valueOf() { note("throws " + x); throw new RangeError(x); }, toString() { note("throws " + x); throw new RangeError(x); } };
            case "primitive": return { [Symbol.toPrimitive](hint) { note("toPrimitive " + x + " " + hint); return make(y); } };
            // a callback: returns a chosen value, and on call number y does something to the receiver
            case "fn": { let n = 0; return (...args) => { note("call " + x + " " + args.slice(0, 2).map((v) => (typeof v === "object" ? "o" : String(v))).join(",")); if (++n === y) mutate(z); return FN[x](...args); }; }
            case "species": { const a = x.map(make); const S = make(y); a.constructor = { [Symbol.species]: S }; return a; }
            case "ctor": return function Ctor(n) { note("construct " + String(n)); return x === "frozen" ? Object.freeze([]) : x === "object" ? {} : x === "throw" ? (() => { throw new EvalError("ctor"); })() : new Array(0); };
            case "iter": return { [Symbol.iterator]() { note("iterator"); let i = 0; return { next() { note("next " + i); if (y === i) throw new EvalError("next"); return i < x.length ? { value: make(x[i++]), done: false } : { done: true }; }, return() { note("return"); return {}; } }; } };
            // typed array over a resizable buffer: kind, length, maximum
            case "ta": { const T = globalThis[x]; const ab = new ArrayBuffer(y.length * T.BYTES_PER_ELEMENT, { maxByteLength: 64 * T.BYTES_PER_ELEMENT }); const t = z === "tracking" ? new T(ab) : new T(ab, 0, y.length); t.set(y.map(make)); buffers.push(ab); return t; }
            case "buffer": { const ab = new ArrayBuffer(x, y === null ? undefined : { maxByteLength: y }); const u = new Uint8Array(ab); u.forEach((_, i) => (u[i] = i + 1)); buffers.push(ab); return ab; }
            case "view": { const fixed = z === "fixed"; const ab = new ArrayBuffer(x, { maxByteLength: 32 }); new Uint8Array(ab).forEach((_, i, u) => (u[i] = (i * 37 + 129) & 255)); buffers.push(ab); const off = Math.min(y, x); return fixed ? new DataView(ab, off, x - off) : new DataView(ab, off); }
            case "detached": { const ab = new ArrayBuffer(x); ab.transfer(); return ab; }
            case "map": return new Map(x.map(([k, v]) => [make(k), make(v)]));
            case "set": return new Set(x.map(make));
            case "setlike": return { get size() { note("size"); return make(x); }, has(v) { note("has " + String(v)); return y.includes(v); }, keys() { note("keys"); let i = 0; return { next() { note("next"); return i < y.length ? { value: y[i++], done: false } : { done: true }; } }; } };
            case "re": { const r = new RegExp(x, y); if (z !== undefined) r.lastIndex = make(z); return r; }
            case "date": return new Date(make(x));
            case "recv": return receiver;
        }
        throw new Error("unknown " + kind);
    }
    function mutate(how) {
        const [op, n] = how;
        if (op === "length") receiver.length = n;
        else if (op === "push") receiver.push(n, n);
        else if (op === "delete") delete receiver[n];
        else if (op === "set") receiver[n] = "mutated";
        else if (op === "resize") { try { buffers[0].resize(n * (receiver.BYTES_PER_ELEMENT ?? 1)); } catch (e) { note("resize " + e.constructor.name); } }
        else if (op === "transfer") buffers[0].transfer();
        else if (op === "add") receiver.add ? receiver.add(n) : receiver.set(n, n);
        else if (op === "remove") receiver.delete(n);
        else if (op === "clear") receiver.clear();
        else if (op === "freeze") Object.freeze(receiver);
    }
    const FN = {
        yes: () => true, no: () => false, odd: (v) => Number(v) % 2 === 1, same: (v) => v, pair: (v) => [v, v], nest: (v) => [[v]], index: (v, i) => i,
        sum: (a, b) => a + b, throwing: () => { throw new EvalError("callback"); }, compare: (a, b) => Number(a) - Number(b), liar: () => 1, nan: () => NaN, str: (v) => String(v), key: (v) => Number(v) % 3,
    };

    function show(v, depth, seen) {
        if (v === undefined) return "u";
        if (v === null) return "null";
        if (typeof v === "number") return Object.is(v, -0) ? "-0" : String(v);
        if (typeof v === "bigint") return v + "n";
        if (typeof v === "string") return JSON.stringify(v);
        if (typeof v === "boolean") return String(v);
        if (typeof v === "symbol") return v.toString();
        if (typeof v === "function") return "fn";
        for (const C of ["Object", "Array", "String", "Number", "Boolean", "Function", "BigInt", "Symbol", "RegExp", "Date", "Map", "Set"]) if (v === globalThis[C].prototype) return "%" + C + ".prototype%";
        if (seen.has(v)) return "cycle";
        if (depth > 3) return "deep";
        seen.add(v);
        const tag = Object.prototype.toString.call(v).slice(8, -1);
        let out;
        if (v instanceof Map) out = "Map{" + [...v].slice(0, 40).map(([k, x]) => show(k, depth + 1, seen) + ":" + show(x, depth + 1, seen)).join(",") + "}";
        else if (v instanceof Set) out = "Set{" + [...v].slice(0, 40).map((x) => show(x, depth + 1, seen)).join(",") + "}";
        else if (v instanceof DataView) out = "view " + v.byteLength + " " + Array.from(new Uint8Array(v.buffer)).join(" ");
        else if (v instanceof Date) out = "Date " + v.getTime();
        else if (v instanceof RegExp) out = "/" + v.source + "/" + v.flags + " @" + show(v.lastIndex, depth + 1, seen);
        else if (v instanceof ArrayBuffer) out = v.detached ? "buffer detached" : "buffer " + Array.from(new Uint8Array(v)).join(" ") + " max " + v.maxByteLength;
        else if (ArrayBuffer.isView(v) && !(v instanceof DataView)) out = tag + "[" + v.length + "]" + Array.from(v).slice(0, 70).map((x) => show(x, depth + 1, seen)).join(",");
        else {
            const keys = Reflect.ownKeys(v).slice(0, 40);
            const body = keys.map((k) => {
                const d = Reflect.getOwnPropertyDescriptor(v, k);
                const flags = (d.writable === false ? "r" : "") + (d.enumerable ? "" : "h") + (d.configurable ? "" : "c");
                return key(k) + (flags ? "!" + flags : "") + ":" + ("value" in d ? show(d.value, depth + 1, seen) : "accessor");
            });
            out = (Array.isArray(v) ? "Array" : tag) + "{" + body.join(",") + "}" + (Object.isExtensible(v) ? "" : " closed");
        }
        seen.delete(v);
        return out;
    }

    let result;
    try {
        const [owner, name] = c.m;
        const proto = owner.endsWith(".prototype");
        const base = owner.split(".").reduce((o, k) => (k === "TypedArray" ? Object.getPrototypeOf(Uint8Array) : o[k]), globalThis);
        const f = typeof name === "string" && name.startsWith("@@") ? base[Symbol[name.slice(2)]] : base[name];
        receiver = proto ? make(c.r) : base;
        const args = c.a.map(make);
        const before = log.length;
        const value = c.new ? Reflect.construct(base, args) : Reflect.apply(f, receiver, args);
        // the bit pattern a float setter writes for NaN is implementation-defined
        if (owner === "DataView.prototype" && name.startsWith("setFloat") && c.a[1]?.[0] === "num" && c.a[1][1] === "NaN") {
            const [at, , little] = args;
            if (Number.isNaN(receiver["g" + name.slice(1)](at, little))) receiver["s" + name.slice(1)](at, 0, little);
        }
        // the order of comparator calls is implementation-defined
        const calls = name === "sort" || name === "toSorted" ? [] : log.slice(before);
        log.length = 0;
        const rendered = show(value, 0, new Set());
        const after = proto ? show(receiver, 0, new Set()) : "";
        result = "ok " + rendered + (proto ? " | this " + after : "") + " | " + calls.join(";");
    } catch (e) {
        const name = e && e.constructor ? e.constructor.name : typeof e;
        const calls = c.m[1] === "sort" || c.m[1] === "toSorted" ? [] : log.slice();
        log.length = 0;
        let after = "";
        try { if (receiver !== undefined && c.m[0].endsWith(".prototype")) after = " | this " + show(receiver, 0, new Set()); } catch (x) { after = " | this ?"; }
        result = "throw " + (e && e.message === "budget" ? "budget" : name) + after + " | " + calls.join(";");
    }
    return result.length > 1500 ? result.slice(0, 700) + " ... " + result.length + " ... " + result.slice(-700) : result;
}
