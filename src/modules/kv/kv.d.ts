/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:kv
/** dyna:kv — partitioned mmap LSM key-value store with Split-Block Bloom, value separation, range tombstones and MVCC snapshots.
 *  For disk crash durability enable filesystem-level WAL/journaling/CoW (APFS, ZFS, Btrfs, ext4/XFS) and call persist({ full: true }). */
declare module "dyna:kv" {
    /** Minimum data partition size in bytes (65536 = 64 KiB). */
    const MIN_PARTITION_SIZE: number;
    /** Maximum data partition size in bytes (67108864 = 64 MiB). */
    const MAX_PARTITION_SIZE: number;
    /** Default data partition size in bytes (65536 = 64 KiB). */
    const DEFAULT_PARTITION_SIZE: number;
    /** Minimum meta-index partition size in bytes (16384 = 16 KiB). */
    const MIN_META_PARTITION_SIZE: number;
    /** Maximum meta-index partition size in bytes (16777216 = 16 MiB). */
    const MAX_META_PARTITION_SIZE: number;
    /** Default meta-index partition size in bytes (16384 = 16 KiB). */
    const DEFAULT_META_PARTITION_SIZE: number;
    /** Strict JSON options for new KV(opts?); unknown keys throw TypeError, omitting path uses memory mode. */
    interface KVOptions {
        /** Directory path for disk-backed mode; omitted creates an in-memory store. */
        path?: string | import("dyna:file").Path;
        /** SSTable data partition size (power of 2 in 64 KiB..64 MiB, default 64 KiB; adopted on reopen, mismatch throws RangeError). */
        partitionSize?: number;
        /** Meta-index and manifest partition size (power of 2 in 16 KiB..16 MiB, default 16 KiB; adopted on reopen, mismatch throws RangeError). */
        metaPartitionSize?: number;
        /** Resident page budget hint in bytes (64 KiB..MAX_SAFE_INTEGER, default 256 MiB). */
        maxResidentBytes?: number;
        /** Hint OS to preload mapped SSTables and value slabs on open (default false). */
        preload?: boolean;
        /** Memtable flush threshold in bytes (1..1 GiB, default 8 MiB). */
        flushBytes?: number;
        /** Value separation threshold in bytes (0..64 MiB, default 512; values > threshold separate, 0 disables). */
        valueThreshold?: number;
        /** Split-Block Bloom bits per key (0..32, default 10; 0 disables Bloom filters). */
        bloomBits?: number;
        /** L0 table count triggering compaction (1..1000000, default 4). */
        l0Trigger?: number;
        /** L0 table count stalling writes (1..1000000, >= l0Trigger, default 3 * l0Trigger). */
        l0Stop?: number;
        /** Target bytes for level 1 (1..MAX_SAFE_INTEGER, default 4 * flushBytes). */
        levelBytes?: number;
        /** Size multiplier between deeper levels (2..100, default 10). */
        levelMult?: number;
        /** Target output SSTable size for compaction (1..MAX_SAFE_INTEGER, default flushBytes). */
        tableBytes?: number;
        /** Run flushes and compactions on dedicated background threads (default true on disk). */
        background?: boolean;
    }
    /** Strict JSON options for KV.open(opts); unknown keys throw TypeError, path is required and readOnly is permitted. */
    interface KVOpenOptions extends KVOptions {
        /** Directory path of the disk-backed store (required). */
        path: string | import("dyna:file").Path;
        /** Open read-only with a shared file lock; rejects mutating methods with TypeError. */
        readOnly?: boolean;
    }
    /** Strict JSON options for KV.persist(opts?); unknown keys throw TypeError. */
    interface KVPersistOptions {
        /** Request full hardware flush (F_FULLFSYNC / fsync) instead of barrier sync (default false). */
        full?: boolean;
    }
    /** One operation in KV.batch(); keys are 0..65535 bytes, values 0..64 MiB. */
    type KVBatchOp =
        | { type: "put"; key: ByteSource | string; value: ByteSource | string }
        | { type: "del"; key: ByteSource | string }
        | { type: "delRange"; start: ByteSource | string; end: ByteSource | string };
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
        isDisk: boolean;
        readOnly: boolean;
        partitionSize: number;
        metaPartitionSize: number;
        maxResidentBytes: number;
        lastSeq: number;
        tables: number;
        tableEntries: number;
        tableBytes: number;
        vslabs: number;
        vslabBytes: number;
        vslabLiveBytes: number;
        rangeTombstones: number;
        diskBytes: number;
        mappedBytes: number;
        /** Resident page bytes across mapped SSTables and value slabs. */
        residentBytes: number;
        flushes: number;
        compactions: number;
        /** Zero-copy single-table level promotions. */
        moves: number;
        /** Write stalls waiting on flush or L0 compaction backpressure. */
        stalls: number;
        flushWritten: number;
        compactWritten: number;
        /** Bytes rewritten into fresh value slabs during value-slab GC. */
        vslabGcWritten: number;
        /** Size of the meta.kv partitioned dual-slot manifest file in bytes. */
        manifestBytes: number;
        memBytes: number;
        snapshots: number;
        persistCount: number;
        flushing: boolean;
        compacting: boolean;
        levelTables: number[];
    }
    /** An MVCC point-in-time read view pinned at a sequence number; release with close() or `using` so compaction can reclaim old versions. */
    class KVSnapshot implements DynResource {
        private constructor();
        /** The pinned sequence number of this snapshot. */
        readonly seq: number;
        /** Reads the value for key (0..65535 bytes) at this snapshot, or undefined when absent. */
        get(key: ByteSource | string): Promise<Uint8Array | undefined>;
        /** Returns whether key (0..65535 bytes) exists at this snapshot. */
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
    /** Partitioned mmap LSM key-value store; instantiate with new KV(opts?) or KV.open({ path, ... }). */
    class KV implements AsyncDynResource {
        /** Creates an in-memory store (path omitted) or opens/creates a disk-backed store when path is provided. */
        constructor(opts?: KVOptions);
        /** Opens or creates a disk-backed store asynchronously; accepts readOnly: true for existing stores. */
        static open(opts: KVOpenOptions): Promise<KV>;
        /** Reads the latest value for key (0..65535 bytes), or undefined when absent. */
        get(key: ByteSource | string): Promise<Uint8Array | undefined>;
        /** Returns whether key (0..65535 bytes) exists. */
        has(key: ByteSource | string): Promise<boolean>;
        /** Writes key (0..65535 bytes) and value (0..64 MiB) atomically. */
        put(key: ByteSource | string, value: ByteSource | string): Promise<void>;
        /** Deletes key (0..65535 bytes) atomically. */
        del(key: ByteSource | string): Promise<void>;
        /** Deletes all keys in half-open [start, end) (0..65535 bytes each); start >= end is a no-op. */
        delRange(start: ByteSource | string, end: ByteSource | string): Promise<void>;
        /** Applies all operations in one atomic batch (up to 128 MiB encoded). */
        batch(ops: KVBatchOp[]): Promise<void>;
        /** Scans live keys in byte order (or reverse). */
        scan(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Alias for scan(). */
        range(opts?: KVScanOptions): Promise<KVEntry[]>;
        /** Pins a consistent MVCC snapshot at the current sequence number. */
        snapshot(): Promise<KVSnapshot>;
        /** Flushes the active memtable to disk (no-op in memory mode). */
        flush(): Promise<void>;
        /** Flushes and compacts all levels and fragmented value slabs to reclaim dead space. */
        compact(): Promise<void>;
        /** Flushes pending data and commits meta.kv with ordered barriers (pass { full: true } for hardware flush; no-op in memory mode). */
        persist(opts?: KVPersistOptions): Promise<void>;
        /** Verifies CRC32C checksums and structural integrity of meta.kv, all SSTables and all value slabs (no-op in memory mode). */
        verify(): Promise<void>;
        /** Advises the OS to evict cold mmap pages of SSTables and value slabs from RAM (no-op in memory mode). */
        evictCold(): Promise<void>;
        /** Returns current store, level, value-slab and mmap statistics. */
        stats(): Promise<KVStats>;
        /** Flushes pending memtable data, marks open snapshots closed and closes the store; idempotent. */
        close(): Promise<void>;
        /** Synchronously flushes pending memtable data, marks open snapshots closed and closes the store. */
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
