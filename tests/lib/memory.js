// Reference data built in memory by a test's data module: put() holds it, load() hands each reader its own copy.
const held = new Map();

export function put(name, value) {
    held.set(name, JSON.stringify(value));
}

export function load(name) {
    const text = held.get(name);
    if (text === undefined) throw new Error("no data module built " + name);
    return JSON.parse(text);
}

const utf8 = new TextEncoder();
const units = (s) => { const out = new Uint8Array(s.length * 2); for (let i = 0; i < s.length; i++) { out[2 * i] = s.charCodeAt(i) & 255; out[2 * i + 1] = s.charCodeAt(i) >> 8; } return out; };

/** The part of Node's Buffer the data modules use. */
export class Buffer extends Uint8Array {
    static of8(u) { return new Buffer(u.buffer, u.byteOffset, u.byteLength); }
    static from(x, how, length) {
        if (typeof x === "string") {
            if (how === "hex") return Buffer.of8(Uint8Array.fromHex(x));
            if (how === "base64") return Buffer.of8(Uint8Array.fromBase64(x));
            if (how === "latin1") return Buffer.of8(Uint8Array.from(x, (c) => c.charCodeAt(0) & 255));
            return Buffer.of8(how === "utf16le" || how === "ucs2" ? units(x) : utf8.encode(x));
        }
        if (x instanceof ArrayBuffer) return new Buffer(x, how ?? 0, length);
        const u = new Buffer(x.length);
        u.set(x);
        return u;
    }
    static alloc(n, fill = 0) { return new Buffer(n).fill(fill); }
    static byteLength(s) { return utf8.encode(s).length; }
    static concat(list) {
        const out = new Buffer(list.reduce((n, x) => n + x.length, 0));
        let at = 0;
        for (const x of list) { out.set(x, at); at += x.length; }
        return out;
    }
    static compare(a, b) {
        for (let i = 0; i < a.length && i < b.length; i++) if (a[i] !== b[i]) return a[i] < b[i] ? -1 : 1;
        return Math.sign(a.length - b.length);
    }
    equals(b) { return Buffer.compare(this, b) === 0; }
    static isBuffer(x) { return x instanceof Buffer; }
    #view() { return new DataView(this.buffer, this.byteOffset, this.byteLength); }
    writeFloatLE(v, at = 0) { this.#view().setFloat32(at, v, true); return at + 4; }
    writeDoubleLE(v, at = 0) { this.#view().setFloat64(at, v, true); return at + 8; }
    writeDoubleBE(v, at = 0) { this.#view().setFloat64(at, v); return at + 8; }
    writeBigUInt64LE(v, at = 0) { this.#view().setBigUint64(at, v, true); return at + 8; }
    writeUIntBE(v, at, n) { for (let i = n - 1, x = v; i >= 0; i--, x = Math.floor(x / 256)) this[at + i] = x % 256; return at + n; }
    swap16() { for (let i = 0; i + 1 < this.length; i += 2) { const t = this[i]; this[i] = this[i + 1]; this[i + 1] = t; } return this; }
    toString(how, start = 0, end = this.length) {
        if (start !== 0 || end !== this.length) return Buffer.of8(this.subarray(start, end)).toString(how);
        if (how === "hex") return this.toHex();
        if (how === "base64") return this.toBase64();
        if (how === "base64url") return this.toBase64({ alphabet: "base64url", omitPadding: true });
        if (how === "latin1") return String.fromCharCode(...this);
        return new TextDecoder().decode(this);
    }
}
