/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:kv
/** dyna:kv — embedded LSM key-value store: WAL, SSTables, Bloom filters, block cache, leveled compaction and MVCC snapshots.
 *  All disk and compaction I/O runs off the JS thread; option bags are strict and keys/values are arbitrary bytes. */
declare module "dyna:kv" {
    /** Options for KV.open(); an unknown key throws TypeError. */
    interface KVOpenOptions {
        /** Memtable flush threshold in bytes (1..1 GiB, default 8 MiB). */
        flushBytes?: number;
        /** Block cache size in bytes (0..1 GiB, default 0). */
        cacheBytes?: number;
        /** SSTable data block size in bytes (1..16 MiB, default 4096). */
        blockSize?: number;
        /** Bloom filter bits per key (0..32, default 10; 0 disables Bloom filters). */
        bloomBits?: number;
        /** L0 table count triggering compaction (1..1000000, default 4). */
        l0Trigger?: number;
        /** L0 table count stalling writes (1..1000000, >= l0Trigger, default 3 * l0Trigger). */
        l0Stop?: number;
        /** Target bytes for level 1 (default 4 * flushBytes). */
        levelBytes?: number;
        /** Size multiplier between deeper levels (2..100, default 10). */
        levelMult?: number;
        /** Target output SSTable size for compaction (default flushBytes). */
        tableBytes?: number;
        /** Manifest rewrite threshold in bytes (1..1 GiB, default 64 KiB). */
        manifestBytes?: number;
        /** Run flushes and compactions on a store-owned background thread (default false). */
        background?: boolean;
    }
    /** Write durability options; an unknown key throws TypeError. */
    interface KVWriteOptions {
        /** Fsync the WAL before resolving (default false). */
        sync?: boolean;
    }
    /** One operation in KV.batch(); keys are 0..65535 bytes, values 0..64 MiB. */
    type KVBatchOp =
        | { type: "put"; key: ByteSource | string; value: ByteSource | string }
        | { type: "del"; key: ByteSource | string };
    /** Range scan options; an unknown key throws TypeError. */
    interface KVScanOptions {
        /** Match only keys starting with these bytes. */
        prefix?: ByteSource | string;
        /** Inclusive lower bound (combined with prefix when both are given). */
        start?: ByteSource | string;
        /** Exclusive upper bound (combined with prefix when both are given). */
        end?: ByteSource | string;
        /** Maximum entries returned (0..1048576, default 65536). */
        limit?: number;
        /** Return matching entries in reverse byte order (default false). */
        reverse?: boolean;
    }
    /** One key-value pair returned by scan() or range(). */
    interface KVEntry {
        key: Uint8Array;
        value: Uint8Array;
    }
    /** Store statistics returned by KV.stats(). */
    interface KVStats {
        lastSeq: number;
        tables: number;
        tableEntries: number;
        tableBytes: number;
        flushes: number;
        compactions: number;
        moves: number;
        stalls: number;
        flushWritten: number;
        compactWritten: number;
        manifestBytes: number;
        memBytes: number;
        snapshots: number;
        flushing: boolean;
        compacting: boolean;
        levelTables: number[];
        cache: {
            hits: number;
            misses: number;
            evictions: number;
            bytes: number;
            blocks: number;
        };
    }
    /** An MVCC point-in-time read view pinned at a sequence number; release with close() or `using` so compaction can reclaim old versions. */
    class KVSnapshot implements DynResource {
        private constructor();
        /** The pinned sequence number of this snapshot. */
        readonly seq: number;
        /** Reads the value for key at this snapshot, or undefined when absent. */
        get(key: ByteSource | string): Promise<Uint8Array | undefined>;
        /** Returns whether key exists at this snapshot. */
        has(key: ByteSource | string): Promise<boolean>;
        /** Scans keys in byte order (or reverse) at this snapshot. */
        scan(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Alias for scan(). */
        range(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Releases the snapshot pin; a second call does nothing. */
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
    /** An embedded LSM key-value store; open with KV.open(dir, opts?). Methods reject with TypeError after close(). */
    class KV implements AsyncDynResource {
        private constructor();
        /** Opens or creates a store in an existing directory; throws/rejects on bad options, lock contention or corruption. */
        static open(dir: string | import("dyna:file").Path, opts?: KVOpenOptions): Promise<KV>;
        /** Reads the latest value for key, or undefined when absent. */
        get(key: ByteSource | string): Promise<Uint8Array | undefined>;
        /** Returns whether key exists. */
        has(key: ByteSource | string): Promise<boolean>;
        /** Writes key and value atomically. */
        put(key: ByteSource | string, value: ByteSource | string, opts?: KVWriteOptions): Promise<void>;
        /** Deletes key atomically. */
        del(key: ByteSource | string, opts?: KVWriteOptions): Promise<void>;
        /** Applies all operations in one atomic WAL batch (up to 128 MiB encoded). */
        batch(ops: KVBatchOp[], opts?: KVWriteOptions): Promise<void>;
        /** Scans live keys in byte order (or reverse). */
        scan(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Alias for scan(). */
        range(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Pins a consistent MVCC snapshot at the current sequence number. */
        snapshot(): Promise<KVSnapshot>;
        /** Flushes the active memtable to disk. */
        flush(): Promise<void>;
        /** Flushes and compacts every level within its configured limit. */
        compact(): Promise<void>;
        /** Returns current store, level and cache statistics. */
        stats(): Promise<KVStats>;
        /** Flushes, syncs and closes the store, invalidating open snapshots; a second call does nothing. */
        close(): Promise<void>;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
