// covers: dyna:simd.normL1
import { suite } from "../lib/kit.js";
import * as S from "dyna:simd";

const t = suite("simd-norm-l1-window-worst-case");
const N = 33;
const f32 = () => Float32Array.from({ length: N }, (_, i) => (i % 7) - 3);
const call = (w) => S.normL1(f32(), ...w);
const ref = (v) => v.reduce((s, x) => s + Math.abs(x), 0);

t.test("every window of a 33 element array matches the scalar loop", (a) => {
    for (let off = 0; off <= N; off++) {
        for (let len = 1; off + len <= N; len++) {
            const want = ref(Array.from(f32().subarray(off, off + len)));
            for (const w of [[off, len], [{ offset: off, length: len }], [{ offset: off, limit: len }]]) {
                const got = call(w);
                if (!(Math.abs(got - want) <= 1e-4 * (1 + Math.abs(want)))) a.ok(false, off + "+" + len + ": " + got + " != " + want);
            }
        }
    }
    a.ok(true);
});

t.test("no window, an empty bag and a bag of nothing all mean the whole array", (a) => {
    for (const w of [[], [{}], [{ offset: undefined }], [{ length: null }], [{ offset: undefined, length: undefined, limit: null }]]) a.eq(call(w), call([]), JSON.stringify(w));
    a.ok(Math.abs(call([]) - ref(Array.from(f32()))) <= 1e-4);
});

t.test("a half window, two lengths, an unknown key and a window outside the array are refused", (a) => {
    a.throws(() => call([{ offset: 1 }]), TypeError, "offset alone");
    a.throws(() => call([{ length: 1, limit: 1 }]), TypeError, "length and limit");
    a.throws(() => call([{ offset: 0, length: 1, stride: 1 }]), TypeError, "unknown key");
    for (const w of [[N + 1, 0], [0, N + 1], [N, 1], [1, N], [-1, 1], [0, -1], [2 ** 32, 1], [0, 2 ** 32 + 1], [2 ** 53, 2 ** 53], [1e300, 1]]) a.throws(() => call(w), undefined, w.join());
});

await t.run();
