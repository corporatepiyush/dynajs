// timeout: 600
// flags: --test-hooks
// covers: contract dyna:vec.VectorIndex.saveOffload dyna:vec.VectorIndex.loadOffload -- the pool forms of save and load
// ORACLE: the synchronous save and load. saveOffload writes the bytes save would write at its place in the call order; loadOffload answers like load.
// Hostile: argument errors reject (never throw), a getter's exception comes back unchanged, sync calls are refused while a save is queued, GC in flight.
import { suite } from "../lib/kit.js";
import { VectorIndex } from "dyna:vec";
import * as file from "dyna:file";

const t = suite("test_vec_offload");
const dir = String(file.makeTempDir("vecoff_"));
t.after(() => file.removeAll(dir));
const path = (n) => new file.Path(dir + "/" + n);
const bytes = (n) => file.readBytes(dir + "/" + n).join();
const rows = (n, dims, seed) => Float32Array.from({ length: n * dims }, (_, i) => ((i + seed) * 7919 % 997) / 997);
const ids = (from, n) => Uint32Array.from({ length: n }, (_, i) => from + i);
const answers = async (v) => { const r = await v.searchBatch(rows(5, v.dims, 3), 4); return [r.ids.join(), r.distances.join(), r.counts.join()].join("|"); };

for (const index of ["flat", "hnsw"])
    t.test(index + ": saveOffload is save at its place in the queue, loadOffload is load", async (a) => {
        const v = new VectorIndex({ dims: 64, index });
        const first = v.add(ids(0, 3000), rows(3000, 64, 1));
        const saving = v.saveOffload(path(index + ".off"), { fsync: false });
        const later = v.add(ids(5000, 100), rows(100, 64, 2));
        a.throws(() => v.has(1), TypeError, "has while queued");
        a.throws(() => v.remove(Uint32Array.of(1)), TypeError, "remove while queued");
        a.throws(() => v.save(path("x")), TypeError, "save while queued");
        a.throws(() => v.close(), TypeError, "close while queued");
        gc();
        await first;
        const info = await saving;
        await later;
        const ref = new VectorIndex({ dims: 64, index });
        await ref.add(ids(0, 3000), rows(3000, 64, 1));
        const want = ref.save(path(index + ".ref"), { fsync: false });
        a.eq(bytes(index + ".off"), bytes(index + ".ref"), "the same file: the later add is not in it");
        a.deep([String(info.path), info.bytes, info.written, info.incremental], [dir + "/" + index + ".off", want.bytes, want.written, false]);
        a.eq(v.size, 3100);
        for (const opts of [undefined, { mmap: true }, { verify: false }]) {
            const l = await VectorIndex.loadOffload(path(index + ".off"), opts);
            a.ok(l instanceof VectorIndex);
            a.deep([l.size, l.dims, l.index], [3000, 64, index]);
            a.eq(await answers(l), await answers(ref), "same answers " + JSON.stringify(opts));
            await l.add(ids(9000, 3), rows(3, 64, 5));
            a.eq(l.size, 3003, "the loaded index takes more rows");
            l.close();
        }
        const many = await Promise.all(Array.from({ length: 12 }, () => VectorIndex.loadOffload(path(index + ".off"))));
        gc();
        a.ok(many.every((m) => m.size === 3000), "twelve loads at once");
        for (const m of many) m.close();
        v.close();
        ref.close();
    }, { timeoutMs: 120000 });

t.test("every error rejects and the index stays usable", async (a) => {
    const SENT = new Error("sentinel");
    const v = new VectorIndex({ dims: 2 });
    await v.add(Uint32Array.of(1, 2), rows(2, 2, 1));
    const reject = async (call, want, what) => {
        let p;
        try { p = call(); } catch (e) { a.ok(false, what + " threw synchronously: " + e); return; }
        a.ok(p instanceof Promise, what + " returns a promise");
        try { await p; a.ok(false, what + " resolved"); } catch (e) {
            a.ok(typeof want === "function" ? e instanceof want : e === want, what + ": " + e.name + " " + e.message);
        }
    };
    await reject(() => v.saveOffload("plain string"), TypeError, "a string path");
    await reject(() => v.saveOffload(), TypeError, "no path");
    await reject(() => v.saveOffload(path("a"), { nope: 1 }), TypeError, "unknown option");
    await reject(() => v.saveOffload(path("a"), { fsync: 1 }), TypeError, "a non-boolean");
    await reject(() => v.saveOffload(path("a"), { get fsync() { throw SENT; } }), SENT, "a throwing getter");
    await reject(() => v.saveOffload(path("no/such/dir/a"), { fsync: false }), Error, "an unwritable path");
    await reject(() => VectorIndex.loadOffload("plain string"), TypeError, "load: a string path");
    await reject(() => VectorIndex.loadOffload(path("a"), { nope: 1 }), TypeError, "load: unknown option");
    await reject(() => VectorIndex.loadOffload(path("a"), { get mmap() { throw SENT; } }), SENT, "load: a throwing getter");
    await reject(() => VectorIndex.loadOffload(path("missing")), Error, "a missing file");
    file.writeFile(dir + "/junk", "not an index");
    let code = "";
    try { await VectorIndex.loadOffload(path("junk")); } catch (e) { code = e.code; }
    a.ok(String(code).startsWith("EPERSIST_"), "a damaged file has a code: " + code);
    a.eq((await v.search(rows(1, 2, 1), 1)).ids.length, 1, "still usable");
    const closing = new VectorIndex({ dims: 2 });
    await reject(() => closing.saveOffload(path("b"), { get fsync() { closing.close(); return false; } }), TypeError, "closed by its own option getter");
    v.close();
    await reject(() => v.saveOffload(path("c")), TypeError, "a closed index");
});

t.test("a path with a NUL byte is refused", async (a) => {
    let refused = false;
    try { await VectorIndex.loadOffload(new file.Path(dir + "/a\0b")); } catch (e) { refused = e instanceof TypeError || e instanceof Error; }
    a.ok(refused, "refused");
});

await t.run();
