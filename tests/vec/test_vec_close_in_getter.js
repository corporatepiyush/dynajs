// covers: dyna:vec.VectorIndex.save
// test_vec_close_in_getter.js -- save() reads its options after finding the index: a getter that closes the index or
// starts an add must make save throw, not serialize freed or changing memory. The add holds 4096 x 128 floats, above
// the size where it leaves the JS thread and stays pending.
import { VectorIndex } from "dyna:vec";
import { Path, makeTempDir, removeAll } from "dyna:file";
import { suite } from "../lib/kit.js";
import { trap, onGet } from "../lib/inhook.js";

const t = suite("test_vec_close_in_getter");
const dir = makeTempDir("vec-close-");
t.after(() => removeAll(dir));

const DIMS = 128, BIG = 4096;
async function index() {
    const ix = new VectorIndex({ dims: DIMS, metric: "l2" });
    await ix.add(new BigUint64Array([1n, 2n]), new Float32Array(2 * DIMS).fill(1));
    return ix;
}
const path = (n) => new Path(`${dir}/${n}`);

for (const key of ["fsync", "incremental"]) {
    t.test(`VectorIndex.save: close() from the ${key} getter`, async (a) => {
        const ix = await index();
        const k = trap(() => ix.close());
        a.throws(() => ix.save(path(key), onGet(k, key, false)), { name: "TypeError", message: /closed/ });
        a.eq(k.got, "done");
    });
}

t.test("VectorIndex.save: add() started from an option getter", async (a) => {
    const ix = await index();
    const ids = BigUint64Array.from({ length: BIG }, (_, i) => BigInt(i + 10));
    let pending;
    const k = trap(() => { pending = ix.add(ids, new Float32Array(BIG * DIMS)); });
    a.throws(() => ix.save(path("add"), onGet(k, "fsync", false)), { name: "TypeError", message: /has not settled/ });
    a.eq(k.got, "done");
    await pending;
    ix.save(path("after"), { fsync: false });
    a.eq(ix.size, BIG + 2);
    ix.close();
});

await t.run();
