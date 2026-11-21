// covers: contract dyna:crypto c:src/modules/crypto/crypto-aead.c -- sealInto/openInto with opts.tagOut / opts.tag produced by a getter
// The option value was released while its bytes were still in use: the tag was written into, or read from, freed memory.
// Mutants killed: the option value released before the cipher runs (victims overwritten, authentication failure).
import { suite } from "../lib/kit.js";
import { AESGCM, ChaCha20Poly1305 } from "dyna:crypto";

const t = suite("crypto-aead-tag-getter");
const N = 1 << 16;
const key = new Uint8Array(32).fill(1), nonce = new Uint8Array(12).fill(2);
const pt = new Uint8Array(64).fill(3);

const opts = (name, make, victims) => new Proxy({}, {
    ownKeys() { for (let i = 0; i < 4; i++) victims.push(new Uint8Array(N)); return [name]; },
    getOwnPropertyDescriptor() { return { configurable: true, enumerable: true, writable: true, value: 1 }; },
    get(_, k) { return k === name ? make() : undefined; },
});

for (const C of [AESGCM, ChaCha20Poly1305]) {
    t.test(C.name + ": a fresh tagOut never leaks the tag into later buffers", (a) => {
        let dirty = 0;
        for (let r = 0; r < 200; r++) {
            const victims = [];
            new C(key).sealInto(new Uint8Array(64), nonce, pt, undefined, opts("tagOut", () => new Uint8Array(N), victims));
            for (const v of victims) if (v.subarray(0, 16).some((x) => x !== 0)) dirty++;
        }
        a.eq(dirty, 0);
    });
    t.test(C.name + ": a fresh tag from a getter still authenticates", (a) => {
        const sealed = new Uint8Array(64), tag = new Uint8Array(16);
        new C(key).sealInto(sealed, nonce, pt, undefined, { tagOut: tag });
        let ok = 0;
        for (let r = 0; r < 200; r++) {
            const victims = [], out = new Uint8Array(64);
            const fresh = () => { const b = new Uint8Array(N); b.set(tag); return b.subarray(0, 16); };
            try { if (new C(key).openInto(out, nonce, sealed, undefined, opts("tag", fresh, victims)) === 64 && out.every((x) => x === 3)) ok++; } catch {}
            for (const v of victims) v.fill(0xee);
        }
        a.eq(ok, 200);
    });
}

await t.run();
