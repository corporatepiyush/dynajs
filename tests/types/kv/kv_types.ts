import {
    KV,
    KVSnapshot,
    MIN_PARTITION_SIZE,
    MAX_PARTITION_SIZE,
    DEFAULT_PARTITION_SIZE,
    MIN_META_PARTITION_SIZE,
    MAX_META_PARTITION_SIZE,
    DEFAULT_META_PARTITION_SIZE,
    type KVOptions,
    type KVOpenOptions,
    type KVPersistOptions,
    type KVBatchOp,
    type KVScanOptions,
    type KVEntry,
    type KVStats,
} from "dyna:kv";
import { Path } from "dyna:file";

const _c1: number = MIN_PARTITION_SIZE + MAX_PARTITION_SIZE + DEFAULT_PARTITION_SIZE;
const _c2: number = MIN_META_PARTITION_SIZE + MAX_META_PARTITION_SIZE + DEFAULT_META_PARTITION_SIZE;
void _c1;
void _c2;

async function typecheck() {
    const mem = new KV();
    const disk = new KV({
        path: new Path("/tmp/kv-ts"),
        partitionSize: 65536,
        metaPartitionSize: 16384,
        maxResidentBytes: 1024 * 1024,
        preload: true,
        flushBytes: 65536,
        valueThreshold: 512,
        bloomBits: 10,
        l0Trigger: 4,
        l0Stop: 12,
        levelBytes: 1024 * 1024,
        levelMult: 10,
        tableBytes: 512 * 1024,
        background: true,
    });
    const opened = await KV.open({ path: new Path("/tmp/kv-ts"), readOnly: true });
    const opts: KVOptions = { partitionSize: 131072, metaPartitionSize: 32768 };
    const openOpts: KVOpenOptions = { path: "/tmp/kv-ts", readOnly: false };
    const persistOpts: KVPersistOptions = { full: true };
    const scanOpts: KVScanOptions = { prefix: "a", start: "a", end: "z", limit: 10, reverse: false };
    const batch: KVBatchOp[] = [
        { type: "put", key: "k1", value: "v1" },
        { type: "del", key: "k1" },
        { type: "delRange", start: "a", end: "b" },
    ];
    void opts;
    void openOpts;
    await mem.put("k", "v");
    await mem.del("k");
    await mem.delRange("a", "b");
    await mem.batch(batch);
    const val: Uint8Array | undefined = await mem.get("k");
    const has: boolean = await mem.has("k");
    const rows: KVEntry[] = await mem.scan(scanOpts);
    const ranged: KVEntry[] = await mem.range(scanOpts);
    const rk: Uint8Array = rows[0].key;
    const rv: Uint8Array = ranged[0].value;
    const snap: KVSnapshot = await mem.snapshot();
    const seq: number = snap.seq;
    const sClosed: boolean = snap.closed;
    await snap.get("k");
    await snap.has("k");
    await snap.scan(scanOpts);
    await snap.range(scanOpts);
    snap.dispose();
    snap[Symbol.dispose]();
    await snap[Symbol.asyncDispose]();
    snap.close();
    await disk.flush();
    await disk.compact();
    await disk.persist(persistOpts);
    await disk.verify();
    await disk.evictCold();
    const st: KVStats = await opened.stats();
    const _allStats: number =
        st.partitionSize + st.metaPartitionSize + st.maxResidentBytes + st.lastSeq +
        st.tables + st.tableEntries + st.tableBytes + st.vslabs + st.vslabBytes +
        st.vslabLiveBytes + st.rangeTombstones + st.diskBytes + st.mappedBytes +
        st.residentBytes + st.flushes + st.compactions + st.moves + st.stalls +
        st.flushWritten + st.compactWritten + st.vslabGcWritten + st.manifestBytes +
        st.memBytes + st.snapshots + st.persistCount + st.levelTables[0];
    const _allFlags: boolean = st.isDisk && st.readOnly && st.flushing && st.compacting && mem.closed && sClosed;
    void val;
    void has;
    void rk;
    void rv;
    void seq;
    void _allStats;
    void _allFlags;
    mem.dispose();
    mem[Symbol.dispose]();
    await mem[Symbol.asyncDispose]();
    await opened.close();
    await disk.close();
    await mem.close();

    // Pure-JSON compile-time negative contracts:
    // @ts-expect-error positional KV.open(dir) is disallowed
    await KV.open("/tmp/kv-ts");
    // @ts-expect-error positional new KV(dir) is disallowed
    new KV("/tmp/kv-ts");
    // @ts-expect-error KV.open({}) missing required path
    await KV.open({});
    // @ts-expect-error readOnly is disallowed on new KV()
    new KV({ path: "/tmp/kv-ts", readOnly: true });
    // @ts-expect-error legacy cacheBytes removed on new KV()
    new KV({ path: "/tmp/kv-ts", cacheBytes: 4096 });
    // @ts-expect-error legacy blockSize removed on KV.open()
    await KV.open({ path: "/tmp/kv-ts", blockSize: 4096 });
    // @ts-expect-error legacy manifestBytes removed on KV.open()
    await KV.open({ path: "/tmp/kv-ts", manifestBytes: 16384 });
    // @ts-expect-error legacy sync option on put() removed
    await mem.put("k", "v", { sync: true });
    // @ts-expect-error legacy sync option on del() removed
    await mem.del("k", { sync: true });
    // @ts-expect-error legacy sync option on batch() removed
    await mem.batch([], { sync: true });
    // @ts-expect-error KVSnapshot constructor is private
    new KVSnapshot();
    // @ts-expect-error snap.seq is readonly
    snap.seq = 1;
    // @ts-expect-error snap.closed is readonly
    snap.closed = true;
    // @ts-expect-error mem.closed is readonly
    mem.closed = true;
}
void typecheck;
