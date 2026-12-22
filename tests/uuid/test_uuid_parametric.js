// covers: contract dyna:uuid.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import * as U from "dyna:uuid";

const t = suite("uuid-parametric");
const tr = createTracker("uuid");

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

t.test("constants, v3/v5 RFC 4122 vectors, v4, v7 monotonic, v8, parse/validate/version/variant/bytes/fromBytes/compare", (a) => {
    a.eq(U.NIL, "00000000-0000-0000-0000-000000000000");
    a.eq(U.MAX, "ffffffff-ffff-ffff-ffff-ffffffffffff");
    a.eq(U.NAMESPACE_DNS, "6ba7b810-9dad-11d1-80b4-00c04fd430c8");
    a.eq(U.NAMESPACE_URL, "6ba7b811-9dad-11d1-80b4-00c04fd430c8");
    a.eq(U.NAMESPACE_OID, "6ba7b812-9dad-11d1-80b4-00c04fd430c8");
    a.eq(U.NAMESPACE_X500, "6ba7b814-9dad-11d1-80b4-00c04fd430c8");
    tr.hitN("edge", 6, "constants");

    a.eq(U.v3(U.NAMESPACE_DNS, "www.widgets.com"), "3d813cbb-47fb-32ba-91df-831e1593ac29");
    a.eq(U.v5(U.NAMESPACE_DNS, "www.example.com"), "2ed6657d-e927-568b-95e1-2665a8aea6a2");
    a.eq(U.version(U.v3(U.NAMESPACE_DNS, "a")), 3);
    a.eq(U.version(U.v5(U.NAMESPACE_DNS, "a")), 5);
    a.eq(U.variant(U.v5(U.NAMESPACE_DNS, "a")), "RFC4122");
    a.eq(U.variant(U.NIL), "NCS");
    a.eq(U.variant(U.MAX), "Future");
    tr.hitN("vector", 7, "v3/v5/variant");

    const rng = makeRng(1601);
    const iters = sanScale(120, 45);
    const seen4 = new Set();
    let prev7 = null;

    for (let i = 0; i < iters; i++) {
        const s4 = U.v4();
        a.eq(U.validate(s4), true);
        a.eq(U.version(s4), 4);
        a.eq(U.variant(s4), "RFC4122");
        a.eq(U.parse(s4.toUpperCase()), s4);
        const b4 = U.bytes(s4);
        a.eq(b4.length, 16);
        a.eq(U.fromBytes(b4), s4);
        a.ok(!seen4.has(s4));
        seen4.add(s4);

        const b4raw = U.v4({ as: "bytes" });
        a.eq(b4raw.length, 16);
        a.eq(U.version(U.fromBytes(b4raw)), 4);

        const s7 = U.v7();
        a.eq(U.version(s7), 7);
        a.eq(U.variant(s7), "RFC4122");
        if (prev7 !== null) a.eq(U.compare(prev7, s7), -1, "v7 strictly ascending");
        prev7 = s7;

        const b7raw = U.v7({ as: "bytes" });
        a.eq(b7raw.length, 16);
        a.eq(U.version(U.fromBytes(b7raw)), 7);

        const fill = rng.bytes(16);
        const s8 = U.v8({ fill });
        a.eq(U.version(s8), 8);
        a.eq(U.variant(s8), "RFC4122");
        const b8 = U.bytes(s8);
        a.eq(b8[0], fill[0]);
        a.eq(b8[15], fill[15]);
        tr.hitN("random", 4, "v4/v7/v8");
    }

    a.eq(U.compare(U.NIL, U.MAX), -1);
    a.eq(U.compare(U.MAX, U.NIL), 1);
    a.eq(U.compare(U.NIL, U.NIL), 0);

    for (const bad of [...BAD_INPUTS, "not-a-uuid", "12345678-1234-1234-1234-12345678901g"]) {
        a.eq(U.validate(bad), false);
        tr.hit("error", "validate");
    }
    a.throws(() => U.v4({ bogus: 1 }), TypeError);
    a.throws(() => U.v7({ bogus: 1 }), TypeError);
    a.throws(() => U.v8({ fill: new Uint8Array(15) }), RangeError);
    a.throws(() => U.fromBytes(new Uint8Array(15)), RangeError);
    a.throws(() => U.version("bad"), Error);
    a.throws(() => U.parse("bad"), Error);
    tr.hitN("error", 6, "uuid.errors");
});

t.test("nanoID, nanoIDAlphabet, ulid, ulidTime", (a) => {
    const iters = sanScale(80, 30);
    for (let i = 0; i < iters; i++) {
        const sz = (i % 64) + 1;
        const id = U.nanoID(sz);
        a.eq(id.length, sz);
        a.match(id, /^[A-Za-z0-9_-]+$/);

        const custom = U.nanoIDAlphabet("abc123", sz);
        a.eq(custom.length, sz);
        a.match(custom, /^[abc123]+$/);
        tr.hitN("random", 2, "nanoID");
    }
    a.eq(U.nanoID().length, 21);
    a.throws(() => U.nanoID(0), RangeError);
    a.throws(() => U.nanoID(4097), RangeError);
    a.throws(() => U.nanoIDAlphabet("a", 10), RangeError);

    let prevUlid = null;
    const fixedTs = 1700000000123;
    for (let i = 0; i < iters; i++) {
        const u = U.ulid(fixedTs, { monotonic: true });
        a.eq(u.length, 26);
        a.eq(U.ulidTime(u), fixedTs);
        if (prevUlid !== null) a.ok(u > prevUlid, "monotonic ulid strictly ascending");
        prevUlid = u;

        const uPlain = U.ulid(BigInt(fixedTs + i));
        a.eq(U.ulidTime(uPlain), fixedTs + i);
        tr.hitN("random", 2, "ulid");
    }
    a.throws(() => U.ulidTime("bad"), Error);
    tr.hitN("error", 4, "nanoID/ulid.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
