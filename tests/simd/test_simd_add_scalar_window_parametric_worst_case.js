// covers: dyna:simd.addScalar
import { suite } from "../lib/kit.js";
import * as S from "dyna:simd";

const t = suite("simd-add-scalar-window-worst-case");
t.test("a window never writes outside itself", (a) => {
    const N = 33;
    for (const w of [[0, 1], [1, 3], [3, 17], [15, 16], [16, 17], [N - 1, 1]]) {
        const [off, len] = w, x = Float32Array.from({ length: N }, (_, i) => (i % 7) - 3), before = x.slice();
        S.addScalar(x, 1, ...w);
        for (let i = 0; i < N; i++) if ((i < off || i >= off + len) && !Object.is(x[i], before[i])) a.ok(false, "wrote " + i + " outside " + off + "+" + len);
        a.ok(true);
    }
});

await t.run();
