// covers: contract dyna:mmapds.* -- Wave 0 end-to-end verification against JS reference oracle
import { describeModule } from "dyna:test";
import * as rawMmapds from "dyna:mmapds";
import * as fs from "dyna:file";
import { initMmapdsMode, mdsTmpPath } from "./mode_helper.js";

const { mmapds, isDisk, cleanup } = await initMmapdsMode(rawMmapds, "wave0");
const m = describeModule("dyna:mmapds");
const tmpBase = mdsTmpPath("dyna_mmapds_w0");

m.test("constants and options validation", (t) => {
    t.eq(mmapds.MIN_PARTITION_SIZE, 65536);
    t.eq(mmapds.MAX_PARTITION_SIZE, 64 * 1024 * 1024);
    t.eq(mmapds.DEFAULT_PARTITION_SIZE, 65536);
    t.eq(mmapds.MIN_META_PARTITION_SIZE, 16384);
    t.eq(mmapds.MAX_META_PARTITION_SIZE, 16 * 1024 * 1024);
    t.eq(mmapds.DEFAULT_META_PARTITION_SIZE, 16384);
    t.eq(mmapds.SLAB_SIZE, 64 * 1024 * 1024);
    t.throws(() => new mmapds.BTree({ partitionSize: 32768 }));
    t.throws(() => new mmapds.BTree({ partitionSize: 80000 }));
    t.throws(() => new mmapds.BTree({ metaPartitionSize: 8192 }));
    t.throws(() => new mmapds.BTree({ readOnly: true }));
    t.throws(() => new mmapds.BTree({}, {}));
});

m.test("in-memory differential oracle vs Map reference", (t) => {
    const ref = new Map();
    const tree = new mmapds.BTree();
    for (let i = 0; i < 1500; i++) {
        const k = (i * 997) % 1500;
        const v = i % 5 === 0
            ? { idx: k, tag: "obj_" + k, arr: [1, 2, k] }
            : i % 5 === 1
                ? "short_" + k
                : i % 5 === 2
                    ? "a_much_longer_heap_allocated_string_payload_" + k
                    : i % 5 === 3
                        ? new Uint8Array([k & 255, (k >> 8) & 255, 42])
                        : k * 1.5;
        ref.set(k, v);
        tree.set(k, v);
    }
    t.eq(tree.size, ref.size);
    t.eq(tree.size, 1500);
    for (let i = 0; i < 1500; i++) {
        t.eq(tree.has(i), ref.has(i));
        const rv = ref.get(i);
        const mv = tree.get(i);
        if (rv instanceof Uint8Array) {
            t.ok(mv instanceof Uint8Array && mv.length === rv.length && mv[0] === rv[0]);
        } else if (typeof rv === "object" && rv !== null) {
            t.eq(mv.idx, rv.idx);
            t.eq(mv.tag, rv.tag);
            t.eq(mv.arr[2], rv.arr[2]);
        } else {
            t.eq(mv, rv);
        }
    }
    t.throws(() => tree.set(99999, () => 1));
    t.throws(() => tree.set(99999, Symbol("x")));
    const cyc = {};
    cyc.self = cyc;
    t.throws(() => tree.set(99999, cyc));

    const dt = new Date(1700000000000);
    tree.set(50000, dt);
    tree.set(50001, /abc\d+/gi);
    tree.set(50002, 123456789012345678901234567890n);
    t.ok(tree.get(50000) instanceof Date && tree.get(50000).getTime() === 1700000000000);
    const re = tree.get(50001);
    t.ok(re instanceof RegExp && re.source === "abc\\d+" && re.flags === "gi");
    t.eq(tree.get(50002), 123456789012345678901234567890n);
    tree.close();
    t.eq(tree.closed, true);
});

m.test("disk-backed meta.mds, partitions, persist, verify, and Promise.all scans", async (t) => {
    try {
        const p1 = new fs.Path(tmpBase + "/orders");
        const d = new mmapds.BTree({ path: p1, partitionSize: 65536 });
        for (let i = 0; i < 3000; i++) {
            const k = (i * 1009) % 3000;
            d.set(k, "order_" + k);
        }
        t.eq(d.size, 3000);
        t.eq(d.first()[0], 0);
        t.eq(d.last()[0], 2999);
        t.eq(d.rank(1500), 1500);
        t.eq(d.at(1234)[0], 1234);
        t.eq(d.at(1234)[1], "order_1234");

        await d.persist();
        await d.persist({ full: true });
        t.eq(await d.verify(), true);
        const st = d.mmapStats();
        t.eq(st.isDisk, isDisk);
        if (isDisk) {
            t.eq(st.dirtyParts, 0);
            t.eq(st.persistCount, 2);
            t.ok(st.liveParts > 1 && st.slabCount === 1);
        }

        const reader = isDisk ? (d.close(), mmapds.BTree.open({ path: p1, readOnly: true, preload: true })) : d;
        t.eq(reader.size, 3000);
        if (isDisk) t.throws(() => reader.set(1, "nope"));

        const [pA, pB, batch] = await Promise.all([
            reader.scan(0, 999, { limit: 500 }),
            reader.scan(1000, 1999, { limit: 500 }),
            reader.getMany([0, 42, 999, 2999, 99999]),
        ]);
        t.eq(pA.items.length, 500);
        t.eq(pA.done, false);
        t.eq(pA.nextCursor, 499);
        t.eq(pB.items.length, 500);
        t.eq(pB.done, false);
        t.eq(pB.nextCursor, 1499);
        t.eq(batch[0], "order_0");
        t.eq(batch[1], "order_42");
        t.eq(batch[3], "order_2999");
        t.eq(batch[4], undefined);

        let seen = 0;
        let cursor = undefined;
        for (;;) {
            const pg = await reader.scan(0, 2999, { after: cursor, limit: 257 });
            for (const [k, v] of pg.items) {
                t.eq(k, seen);
                t.eq(v, "order_" + seen);
                seen++;
            }
            if (pg.done) break;
            cursor = pg.nextCursor;
        }
        t.eq(seen, 3000);

        await reader.evictCold();
        t.eq(await reader.verify(), true);
        reader.close();
    } finally {
        try { fs.removeAll(new fs.Path(tmpBase)); } catch (_) {}
    }
});

try {
    await m.run();
} finally {
    cleanup();
}
