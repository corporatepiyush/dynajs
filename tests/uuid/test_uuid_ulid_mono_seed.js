// covers: dyna:uuid.ULID
// The monotonic state starts unset: the first ULID(ms, {monotonic:true}) must draw fresh entropy even when ms equals the zero-initialized
// state (ms = 0); it used to take the same-millisecond branch and emit randomness 0000000000000001. Runs in its own process, so the
// monotonic state is fresh when the first section starts.
import { sections as __kitSections } from "../lib/kit.js";
import { ULID, ULIDTime } from "dyna:uuid";
const __kitS = __kitSections("test_uuid_ulid_mono_seed");

let n = 0;
function assert(cond, msg) { n++; if (!cond) throw new Error("assertion failed: " + msg); }

__kitS.section("first monotonic ULID at ms 0 draws entropy", () => {
    const first = ULID(0, { monotonic: true });
    assert(first.length === 26, "length 26");
    assert(ULIDTime(first) === 0, "timestamp 0");
    assert(first.slice(10) !== "0000000000000001", "randomness is not the zero state + 1: " + first);
    assert(!/^0{15}[0-9A-Z]$/.test(first.slice(10)), "randomness not near-zero: " + first);
    const second = ULID(0, { monotonic: true });
    assert(second > first, "same-ms successor ascends");
    assert(second.slice(0, 10) === first.slice(0, 10), "same timestamp");
});

__kitS.section("later millis reseed, earlier millis clamp", () => {
    const a = ULID(5, { monotonic: true });
    const b = ULID(3, { monotonic: true });
    assert(ULIDTime(a) === 5 && ULIDTime(b) === 5, "earlier ms clamps to the last");
    assert(b > a, "clamped successor ascends");
    const c = ULID(9, { monotonic: true });
    assert(c.slice(10) !== b.slice(10), "a new millisecond draws new randomness");
});

__kitS.section("hostile atMillis valueOf with monotonic", () => {
    let calls = 0;
    const v = ULID({ valueOf() { calls++; return 12; } }, { monotonic: true });
    assert(ULIDTime(v) >= 12 && calls >= 1, "valueOf honored");
    let threw = false;
    try { ULID({ valueOf() { throw new Error("boom"); } }, { monotonic: true }); } catch (e) { threw = e.message === "boom"; }
    assert(threw, "valueOf throw propagates");
    const after = ULID(12, { monotonic: true });
    assert(after > v, "state intact after a throwing valueOf");
});
__kitS.end();

print("test_uuid_ulid_mono_seed: all tests passed (" + n + " assertions)");
