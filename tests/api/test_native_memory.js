// flags: --test-hooks
// covers: contract dyna:compress.* dyna:decimal.* dyna:sys.* -- setNativeMemoryLimit accounting across the native classes of several modules
import { sections as __kitSections } from "../lib/kit.js";

import { memoryUsage, setNativeMemoryLimit } from "dyna:sys";
import { Compressor } from "dyna:compress";
import { Decimal } from "dyna:decimal";
const __kitS = __kitSections("test_native_memory", { chain: true });

let n = 0;
function assert(cond, msg) {
    n++;
    if (!cond) throw new Error("assertion failed: " + msg);
}
function nativeSize() { return memoryUsage().nativeSize; }

try {
    let u, base, held, grown, small, settled, before, closed;
    __kitS.section("nativeSize is a number", () => {
        u = memoryUsage();
        assert(typeof u.nativeSize === "number", "nativeSize is a number");
        assert(typeof u.nativeLimit === "number", "nativeLimit is a number");
        assert(u.nativeSize >= 0, "nativeSize is non-negative");
        assert(u.nativeLimit === 0, "the cap defaults to OFF (uncapped)");
    });

    const N = 64;
    const DIGS = "123456789".repeat(2000);
    __kitS.section("Decimal allocations count on the native ledger", () => {
        setNativeMemoryLimit(2 ** 40);
        base = nativeSize();
        held = [];
        for (let i = 0; i < N; i++) held.push(new Decimal(DIGS));
        grown = nativeSize();
        assert(grown - base >= N * 4000,
            "nativeSize tracks " + N + " live Decimals (grew " + (grown - base) + " bytes)");
    });

    __kitS.section("live payloads unaffected by a lower cap", () => {
        setNativeMemoryLimit(1 << 20);
        assert(held[0].sign() === 1 && held[0].digits() === DIGS.length && held[0].isZero() === false, "live payloads unaffected by a lower cap");
    });

    let threw = null;
    __kitS.section("over-cap allocation throws", () => {
        setNativeMemoryLimit(nativeSize());
        try {
            const extra = [];
            for (let i = 0; i < 64; i++) extra.push(new Decimal(DIGS));
        } catch (e) { threw = e; }
        assert(threw !== null, "over-cap allocation throws");
        assert(threw instanceof Error, "the throw is an Error");
    });

    let fib = 1, acc = 1;
    __kitS.section("pure JS still runs while over the cap", () => {
        for (let i = 0; i < 50; i++) { const t = fib + acc; fib = acc; acc = t; }
        assert(acc > 0, "pure JS still runs while over the cap");
    });

    __kitS.section("allocation works again once uncapped", () => {
        setNativeMemoryLimit(0);
        small = new Decimal("12345");
        assert(small.toString() === "12345", "allocation works again once uncapped");
    });

    __kitS.section("reset to 0 reads back 0", () => {
        setNativeMemoryLimit(0);
        assert(memoryUsage().nativeLimit === 0, "reset to 0 reads back 0");
    });

    __kitS.section("nativeSize returns after GC", () => {
        held.length = 0;
        small = null;
        gc(); gc();
        settled = nativeSize();
        assert(settled <= base + (1 << 16),
            "nativeSize returns after GC (baseline " + base + ", now " + settled + ")");
    });

    const R = 20000;
    let boxed = 0;
    __kitS.section("resource boxes count on the ledger", () => {
        before = nativeSize();
        (function () {
            const rs = [];
            for (let i = 0; i < R; i++) rs.push(new Compressor());
            boxed = nativeSize();
            for (let i = 0; i < R; i++) rs[i].close();
        })();
        assert(boxed - before >= R * 24,
            "resource boxes count on the ledger (grew " + (boxed - before) + ", expected >= " + R * 24 + ")");
    });

    __kitS.section("close() releases the boxes: ledger returns", () => {
        gc(); gc();
        closed = nativeSize();
        assert(closed <= before + (1 << 14),
            "close() releases the boxes: ledger returns (before " + before + ", now " + closed + ")");
    });

    let threwNeg = false;
    __kitS.section("negative limit throws RangeError", () => {
        try { setNativeMemoryLimit(-1); } catch (e) { threwNeg = true; }
        assert(threwNeg, "negative limit throws RangeError");
        assert(memoryUsage().nativeLimit === 0, "failed set leaves the cap alone");
    });
} finally {
    if (!__kitS.listing) setNativeMemoryLimit(0);
}
__kitS.end();
if (!__kitS.listing) {
    print("test_native_memory: " + n + " assertions passed");
}
