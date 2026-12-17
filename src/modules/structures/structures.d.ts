/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:structures
/** dyna:structures — heaps, LRU, tries, B-trees, sorted maps, segment trees, bitsets, sketches, range sets, roaring bitmaps, k-d trees, BM25 indexes.
 *  Each persists via serialize()/deserialize(); bytes are untrusted (lengths validated before allocating; at most 512 MiB + 64x the record's payload per record).
 *  FILES  x.save(path, opts?) writes one file and Class.load(path, opts?) reads it back; both are synchronous. The format is dyna persist v1: a superblock, two header slots A/B (each with its own crc32c; load uses the intact one with the higher generation), and sections with one crc32c each. Large sections are 16 KiB aligned. BloomFilter, CountMinSketch and HyperLogLog store their counter arrays raw, written straight from memory with writev. Every other class stores its serialize() record as one section. The writer's buffers are reused per thread.
 *  save is atomic: it writes a temp file in the same directory, fsyncs it, renames it over `path`, then fsyncs the directory. A crash leaves the old file or the new one; a stray "<path>.tmp.<pid>.<n>" may remain.
 *  With fsync (the default) a returned save is durable across power loss: on macOS plain fsync() leaves data in the drive's cache, so every sync there is fcntl(F_FULLFSYNC), falling back to fsync() only where the filesystem refuses it. That costs milliseconds per save on Apple SSDs; pass fsync: false when atomicity alone is enough.
 *  An incremental save never overwrites existing data. It appends the changed 16 KiB chunks and an overlay table, fsyncs, then rewrites the OLDER header slot and fsyncs again. A crash or power loss at any step loads as the previous or the new state.
 *  It falls back to a full save when: the instance did not save this file or load it last (lineage/generation mismatch); the first save after a load; the layout changed; or the appended space exceeds the base size (compaction).
 *  load checks before trusting anything: magic, version, byte order, superblock/slot/overlay/section checksums, every offset and length, then the structure's own invariants. A file of another class is EPERSIST_TYPE.
 *  mmap: true maps the file privately. The raw classes use their arrays in place: writes stay copy-on-write and the file is never modified, and the instance keeps the mapping and one descriptor until it is collected. Another process truncating or rewriting the file in place while it is mapped raises SIGBUS; dyna's own saves never do either (full saves rename, incremental saves only append). The default is a private copy.
 *  Errors are Error objects with .code. EPERSIST_IO also carries .errno. The other codes: EPERSIST_MAGIC, EPERSIST_VERSION, EPERSIST_ENDIAN, EPERSIST_TRUNCATED, EPERSIST_CORRUPT, EPERSIST_CHECKSUM, EPERSIST_TYPE, EPERSIST_MISSING, EPERSIST_TOO_LARGE, EPERSIST_NOMEM. A record that fails to decode (reachable with verify: false) throws EPERSIST_CHECKSUM or EPERSIST_CORRUPT; Heap.load rebuilds through push, so its compare function runs during load; an error it throws comes through unchanged (no .code added). A path that is not a dyna:file Path, or a non-boolean option, is a TypeError.
 *  Stored arrays are written index by index with holes as undefined; serialize() throws RangeError for an array with more than 2^24 holes beyond its real elements. */
declare module "dyna:structures" {
    /** Options for `save(path, opts)` on every dyna:structures class. */
    interface PersistSaveOptions {
        /** Durably sync the file, then its directory (default true; F_FULLFSYNC on macOS, see FILES); false trades durability for speed, atomicity is kept. */
        fsync?: boolean;
        /** Default false. BloomFilter, CountMinSketch and HyperLogLog only: append just the changed 16 KiB chunks and commit through the older header slot; other classes, and every case listed under FILES, write a full save. */
        incremental?: boolean;
    }

    /** Options for `Class.load(path, opts)`. */
    interface PersistLoadOptions {
        /** Map the file (MAP_PRIVATE) instead of reading it (default false). BloomFilter, CountMinSketch and HyperLogLog then use their arrays in place, copy-on-write; see FILES for the SIGBUS hazard. */
        mmap?: boolean;
        /** Check every section checksum (default true); false skips only those, never the header checksum or the bounds checks. */
        verify?: boolean;
    }

    /** What `save` reports. */
    interface PersistSaveResult {
        /** The path argument, as passed. */
        path: import("dyna:file").Path;
        /** The file's logical size after the save. */
        bytes: number;
        /** Bytes this save wrote (smaller than `bytes` for an incremental save). */
        written: number;
        /** True when the save appended chunks instead of rewriting the file. */
        incremental: boolean;
    }

    /** Batch input: an Array, typed array (BigInt kinds give BigInts; Float16Array is a TypeError) or iterable; read fully before the structure changes, so a throw commits nothing. At most 2^28 items. */
    type StructureSource<T> = Iterable<T> | ArrayLike<T>;

    /** drainInto destination; values are stored with typed-array conversion (wrap, clamp for Uint8Clamped). Detached or non-numeric is a TypeError. */
    type StructureDrainTarget = Int8Array | Uint8Array | Uint8ClampedArray | Int16Array | Uint16Array | Int32Array | Uint32Array | Float32Array | Float64Array;

    /** LRU cache keyed by string, number or BigInt (types never collide; -0 is +0; other keys use ToString); O(1) get/set/delete.
     * Optional per-entry ttl, a size budget (maxSize + sizeCalculation) and fetch() that runs one loader per key at a time. */
    class LRU<V = unknown> {
        /** `capacity` 1..2^24 entries. ttlMs: default ttl; maxSize: size budget (needs a size per entry); allowStale: a stale get returns once then drops; updateAgeOnGet: a hit restarts its ttl. */
        constructor(capacity: number, opts?: LRUOptions<V>);
        /** Rebuilds from serialize() bytes; T flows through, so no cast is needed. */
        static deserialize<T>(this: new (capacity: number, opts?: LRUOptions<T>) => LRU<T>, bytes: SerializedBytes): LRU<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new (capacity: number, opts?: LRUOptions<T>) => LRU<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): LRU<T>;
        /** Builds from [key, value] pairs, later pairs MRU; `capacity` defaults to max(pairs, 1). A non-pair is a TypeError. */
        static from<T>(entries: StructureSource<[LRUKey, T]>, capacity?: number, opts?: LRUOptions<T>): LRU<T>;
        /** The value and moves the entry to MRU. An expired entry is dropped (counted in `expired`, onEvict called) before the miss. */
        get(key: LRUKey): V | undefined;
        /** The value without touching recency or stats; a stale entry reads undefined unless allowStale. */
        peek(key: LRUKey): V | undefined;
        /** Inserts or updates as MRU, then evicts LRU entries while over capacity or maxSize (never this entry); an entry larger than maxSize is not stored and removes the old one. */
        put(key: LRUKey, value: V): this;
        /** put() with options: `ttl` ms (0 = never expires) overrides ttlMs, `size` overrides sizeCalculation; unknown keys are a TypeError. */
        set(key: LRUKey, value: V, opts?: { ttl?: number; size?: number }): this;
        /** Stores an entry with its own lifetime in ms (> 0). */
        setWithTTL(key: LRUKey, value: V, ms: number): this;
        /** ms until the entry expires: Infinity without a ttl, 0 when absent or stale. */
        getRemainingTTL(key: LRUKey): number;
        /** A fresh value resolves at once (a hit); otherwise one loader(key) per key at a time, its value stored on fulfil. A rejection or a throw is not cached; set/delete/clear of the key during the load keep the loaded value out. */
        fetch(key: LRUKey, loader: (key: LRUKey) => V | PromiseLike<V>): Promise<V>;
        /** Presence without touching recency or counting a hit; an expired key reads absent. */
        has(key: LRUKey): boolean;
        /** Removes the entry if present (no onEvict). */
        delete(key: LRUKey): boolean;
        /** get() per key, in order (hits move to MRU; stats count each). */
        getMany(keys: StructureSource<LRUKey>): (V | undefined)[];
        /** put() per pair, in order; the lists must be the same length (RangeError). Every key and sizeCalculation is
         *  read before any entry changes; onEvict runs once per victim after the whole batch. */
        setMany(keys: StructureSource<LRUKey>, values: StructureSource<V>): this;
        /** 1 where has(key), else 0. */
        hasMany(keys: StructureSource<LRUKey>): Uint8Array;
        /** delete() per key; the count removed. */
        deleteMany(keys: StructureSource<LRUKey>): number;
        /** Reclaims every expired entry now; returns the count removed. */
        purgeExpired(): number;
        /** Removes every entry (no onEvict) and abandons in-flight fetches; stats are kept. */
        clear(): void;
        /** Rehashes to the smallest bucket table that fits the entries (min 16). */
        shrinkToFit(): this;
        /** A copy with the same options, entries, recency, sizes and expiries; stats start at 0. */
        clone(): LRU<V>;
        /** Same keys in the same recency order with SameValueZero-equal values. */
        equals(other: unknown): boolean;
        /** `[key, value]` pairs MRU to LRU, skipping expired entries. */
        entries(): [LRUKey, V][];
        /** Snapshot iterators, MRU to LRU (r* = LRU to MRU), skipping expired entries. */
        keys(): IterableIterator<LRUKey>;
        values(): IterableIterator<V>;
        rkeys(): IterableIterator<LRUKey>;
        rvalues(): IterableIterator<V>;
        rentries(): IterableIterator<[LRUKey, V]>;
        [Symbol.iterator](): IterableIterator<[LRUKey, V]>;
        /** The number of entries. */
        readonly size: number;
        /** The capacity bound. */
        readonly capacity: number;
        /** The sum of entry sizes (0 without maxSize). */
        readonly calculatedSize: number;
        /** The size budget (0 = none). */
        readonly maxSize: number;
        /** Exact native bytes: nodes with their keys, both bucket tables, the wrapper. */
        readonly bytes: number;
        /** `{ hits, misses, evictions, expired, size, capacity }`. */
        readonly stats: { hits: number; misses: number; evictions: number; expired: number; size: number; capacity: number };
        /** The contents as a compact type-tagged record; a cache with any non-string key writes the v2 layout (older builds refuse it). */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** An LRU key; a BigInt must lie in -2^63..2^64-1 (RangeError). */
    type LRUKey = string | number | bigint;

    /** LRU options; unknown keys are a TypeError. */
    interface LRUOptions<V> {
        /** Default entry lifetime in ms (> 0). */
        ttlMs?: number;
        /** Called with (key, value) for each eviction and expiry; it must not write this cache (TypeError). The first error is rethrown after every victim is freed. */
        onEvict?: (key: LRUKey, value: V) => void;
        /** Size budget, an integer >= 0 (0 = none); each entry then needs `set(k, v, { size })` or sizeCalculation (TypeError otherwise). */
        maxSize?: number;
        /** An entry's size, a positive safe integer (RangeError otherwise); requires maxSize. */
        sizeCalculation?: (value: V, key: LRUKey) => number;
        /** A stale entry is still returned by get (once, then dropped) and by peek. */
        allowStale?: boolean;
        /** A hit restarts the entry's ttl. */
        updateAgeOnGet?: boolean;
    }

    /** Binary heap ordered by a JS comparator or natural number order; a comparator throw leaves the heap unchanged (pop used to drop the root). */
    class Heap<V = number> {
        /** Creates a binary heap; `capacity` preallocates. The comparator must not push/pop its own heap (reentrancy throws `TypeError`). */
        constructor(comparator?: (a: V, b: V) => number, opts?: { capacity?: number });
        /** Builds in O(n) (Floyd heapify). */
        static from<T>(src: StructureSource<T>, comparator?: (a: T, b: T) => number): Heap<T>;
        /** Rebuilds from serialize() bytes with the comparator; T flows from it. */
        static deserialize<T>(bytes: SerializedBytes, cmp: (a: T, b: T) => number): Heap<T>;
        static deserialize<T>(this: new (comparator?: (a: T, b: T) => number) => Heap<T>, bytes: SerializedBytes): Heap<T>;
        /** Reads a file written by save(); `compare` is the comparator (natural order when omitted). See the module notes on FILES. */
        static load<T>(path: import("dyna:file").Path, opts?: PersistLoadOptions & { compare?: (a: T, b: T) => number }): Heap<T>;
        /** Insert and sift; returns the new size. A natural heap accepts numbers only (TypeError). */
        push(v: V): number;
        /** Adds every item: sift-up when k log n < n, else Floyd over all; O(min(k log n, n + k)). Returns the new size. */
        pushMany(src: StructureSource<V>): number;
        /** Removes and returns the root; `undefined` when empty. */
        pop(): V | undefined;
        /** Up to `n` roots in pop order (undefined = all; NaN = 0; negative is a RangeError). */
        popMany(n?: number): V[];
        /** Pops into `dest` from index 0 and returns the count; stops before a non-number root. */
        drainInto(dest: StructureDrainTarget): number;
        /** Push then pop in one sift: returns `v` itself when it would be the root. */
        pushPop(v: V): V;
        /** Pop then push in one sift: returns the old root (undefined when empty; `v` is still pushed). */
        replace(v: V): V | undefined;
        /** The `k` first elements in pop order without removing them; O(n + k log n). */
        topN(k: number): V[];
        /** Every element in pop order (`reverse` = descending); O(n log n), the heap is unchanged. */
        toSortedArray(reverse?: boolean): V[];
        /** The root without removal; never calls the comparator. */
        peek(): V | undefined;
        /** Removes every element. */
        clear(): void;
        /** Frees spare capacity. */
        shrinkToFit(): this;
        /** A copy with the same comparator. */
        clone(): Heap<V>;
        /** The same multiset by this heap's order (equal-ranked runs matched with SameValueZero); a natural and a comparator heap never match. Calls the comparator. */
        equals(other: unknown): boolean;
        /** Snapshot in internal heap (array) order, not sorted. */
        values(): IterableIterator<V>;
        [Symbol.iterator](): IterableIterator<V>;
        /** The element count. Getter; `Heap.length` is the same getter. */
        readonly size: number;
        readonly length: number;
        /** Exact native bytes (16 per slot of capacity). */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. A comparator is not data, so the record cannot carry it. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Atkinson/Sack/Santoro/Strothotte min-max heap: O(1) peek at both ends, O(log n) pop at either. */
    class MinMaxHeap<V = number> {
        /** Creates an empty min-max heap; `capacity` preallocates. */
        constructor(opts?: { capacity?: number });
        /** Builds in O(n); values default to the priorities. */
        static from<T = number>(priorities: StructureSource<number>, values?: StructureSource<T>): MinMaxHeap<T>;
        /** Rebuilds a min-max heap from its record. */
        static deserialize<T>(this: new () => MinMaxHeap<T>, bytes: SerializedBytes): MinMaxHeap<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => MinMaxHeap<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): MinMaxHeap<T>;
        /** Inserts a value with a numeric priority. */
        push(priority: number, value?: V): this;
        /** Inserts every pair (values default to the priorities); a NaN or a length mismatch is a RangeError with nothing added. O(n + k) bulk, O(k log n) small. Returns the size. */
        pushMany(priorities: StructureSource<number>, values?: StructureSource<V>): number;
        /** Removes and returns the minimum's stored value. */
        popMin(): V | undefined;
        /** Removes and returns the maximum's stored value. */
        popMax(): V | undefined;
        /** Up to `n` values from the min (max) end, in pop order; undefined = all, negative is a RangeError. */
        popMinMany(n?: number): V[];
        popMaxMany(n?: number): V[];
        /** Pops from the min (max) end into `dest`, writing priorities; returns the count. */
        drainMinInto(dest: StructureDrainTarget): number;
        drainMaxInto(dest: StructureDrainTarget): number;
        /** The minimum without removal. */
        peekMin(): V | undefined;
        /** The maximum without removal. */
        peekMax(): V | undefined;
        /** The minimum (maximum) priority. */
        peekMinPriority(): number | undefined;
        peekMaxPriority(): number | undefined;
        /** Values by ascending priority (`reverse` = descending), equal priorities in heap order; the heap is unchanged. */
        toSortedArray(reverse?: boolean): V[];
        /** Removes every element. */
        clear(): void;
        /** Frees spare capacity. */
        shrinkToFit(): this;
        /** A copy. */
        clone(): MinMaxHeap<V>;
        /** The same (priority, value) multiset, values compared with SameValueZero. */
        equals(other: unknown): boolean;
        /** Snapshots in internal heap order (the minimum first; later pushes are not seen); [Symbol.iterator] is values(). */
        values(): IterableIterator<V>;
        entries(): IterableIterator<[number, V]>;
        [Symbol.iterator](): IterableIterator<V>;
        /** The element count. */
        readonly size: number;
        /** Exact native bytes. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Set of numbers in sorted order (the same ordered-tree core as BTree). */
    class SortedSet {
        /** Creates an empty set. NaN keys are rejected on insert (`RangeError`). */
        constructor();
        /** Rebuilds a set from its record. */
        static deserialize(bytes: SerializedBytes): SortedSet;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): SortedSet;
        /** Inserts the key if absent; duplicates are no-ops. */
        add(x: number): this;
        /** Whether the key is present. */
        has(x: number): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(x: number): boolean;
        /** The smallest key. */
        first(): number | undefined;
        /** The largest key. */
        last(): number | undefined;
        /** The largest element <= x (ceil: the smallest >= x). */
        floor(x: number): number | undefined;
        /** The smallest key ≥ `x`; `undefined` if none or `x` is NaN. */
        ceil(x: number): number | undefined;
        /** Ascending keys in [lo, hi]. */
        rangeQuery(lo: number, hi: number): number[];
        /** All keys ascending. */
        toArray(): number[];
        /** The key count. */
        readonly size: number;
        [Symbol.iterator](): Iterator<number>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Sorted map from numeric key to value (same core as BTree, but a DISTINCT serialize format and no [Symbol.iterator]). */
    class SortedMap<V = unknown> {
        /** Creates an empty map. NaN keys are rejected on insert (`RangeError`). */
        constructor();
        /** Rebuilds a map from its record. */
        static deserialize<T>(this: new () => SortedMap<T>, bytes: SerializedBytes): SortedMap<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => SortedMap<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): SortedMap<T>;
        /** Inserts or replaces. A NaN key throws `RangeError`. */
        set(k: number, v: V): this;
        /** The value; `undefined` for absent or NaN keys. */
        get(k: number): V | undefined;
        /** Whether the key is present. */
        has(k: number): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(k: number): boolean;
        /** The smallest key. */
        firstKey(): number | undefined;
        /** The largest key. */
        lastKey(): number | undefined;
        /** The largest key <= k (ceilKey: the smallest >= k). */
        floorKey(k: number): number | undefined;
        /** The smallest key ≥ `k`; `undefined` if none or `k` is NaN. */
        ceilKey(k: number): number | undefined;
        /** Ascending `[k, v]` pairs in `[lo, hi]`. */
        rangeQuery(lo: number, hi: number): [number, V][];
        /** Ascending keys. */
        keys(): number[];
        /** The key count. */
        readonly size: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Ordered-map options: `keys` is "number" (default; NaN refused, -0 stored as +0) or "string" (UTF-8 byte order). */
    interface OrderedTreeOptions {
        /** The key kind. */
        keys?: "number" | "string";
    }

    /** Ordered map; O(log n) updates, in-order iteration. The name is historical: storage is the
     * counted B-tree shared with WBTree and SkipList (31 keys per node; each node is its own allocation
     * addressed by a u32 slot table, leaves without child links or counts; see WBTree for the D4 layout), not a red-black tree.
     * Iteration order, answers and save() records are byte-identical to the old red-black tree. Up to
     * 128 entries the map is one sorted array grown 2, 4, ... 128 (no node pool), then it is
     * bulk-loaded into the B-tree. Measured against the red-black tree: at N=16..512 every op is
     * 1.0-1.9x faster at 37-60 B/entry (was 61-85); at N >= 1024 set 1.25-2.8x, get 1.15-1.7x,
     * delete 1.3-2.4x, floorKey/ceilKey 1.25-1.9x faster at 37-47 B/entry (was 60); repeated
     * build/drop runs plateau. */
    class RBTree<K extends number | string = number, V = unknown> {
        /** Creates an empty tree. */
        constructor(options?: OrderedTreeOptions);
        /** Inserts or replaces. */
        set(k: K, v: V): this;
        /** The value, or `undefined`. */
        get(k: K): V | undefined;
        /** Whether the key is present. */
        has(k: K): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(k: K): boolean;
        /** Ascending keys. */
        keys(): K[];
        /** Values in key order. */
        values(): V[];
        /** Ascending `[key, value]` pairs. */
        entries(): [K, V][];
        [Symbol.iterator](): Iterator<[K, V]>;
        /** The smallest key. */
        firstKey(): K | undefined;
        /** The largest key. */
        lastKey(): K | undefined;
        /** The largest key <= `k`. */
        floorKey(k: K): K | undefined;
        /** The smallest key >= `k`. */
        ceilKey(k: K): K | undefined;
        /** The key count. */
        readonly size: number;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): RBTree;
    }

    /** Ordered map with O(log n) rank and select. The name is historical: storage is the counted
     * B-tree shared with RBTree and SkipList, not a weight-balanced tree. Iteration order, answers
     * and save() records are byte-identical to the old weight-balanced tree. Up to 128 entries the
     * map is one sorted array (see RBTree). Layout (D4, 11-21): one allocation per node (no 32-node chunk slack);
     * unused number-key slots hold +Infinity so get/rank/floorKey/ceilKey count all 31 slots without a
     * data-dependent branch (set/delete keep the branchy scan, whose speculation wins on writes); rank adds the
     * child counts left of the descent with one masked NEON/SSE2 sum; a full leaf receiving a key past its last
     * (or before its first) key on the tree's right (left) edge keeps 30 keys and starts a new edge leaf, so
     * ascending/descending fills stay near 30 of 31 slots. Measured against the weight-balanced tree (best of 5
     * interleaved, number keys, random order): every op at N=16..1M is 1.05-2.4x faster (rank 1.25x at 16,
     * 1.31x at 256, 1.19x at 1024, 1.55x at 64K, 2.25x at 1M); memory 36-49 B/entry at N=128..64K random and
     * 28-49 ascending (was 48-51), 37.3 at 1M (was 48.3), never above the old tree at any swept N; repeated
     * build/drop runs plateau. Against the pre-D4 B-tree: every op 1.0-1.4x faster except iterate at 1M (0.97x),
     * and the chunk sawtooth (62 B/entry at 768, 70 ascending) is gone. */
    class WBTree<K extends number | string = number, V = unknown> {
        /** Creates an empty tree. */
        constructor(options?: OrderedTreeOptions);
        /** Inserts or replaces. */
        set(k: K, v: V): this;
        /** The value, or `undefined`. */
        get(k: K): V | undefined;
        /** Whether the key is present. */
        has(k: K): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(k: K): boolean;
        /** Ascending keys. */
        keys(): K[];
        /** Values in key order. */
        values(): V[];
        /** Ascending `[key, value]` pairs. */
        entries(): [K, V][];
        [Symbol.iterator](): Iterator<[K, V]>;
        /** The smallest key. */
        firstKey(): K | undefined;
        /** The largest key. */
        lastKey(): K | undefined;
        /** The largest key <= `k`. */
        floorKey(k: K): K | undefined;
        /** The smallest key >= `k`. */
        ceilKey(k: K): K | undefined;
        /** The key count. */
        readonly size: number;
        /** The number of keys below `k`. */
        rank(k: K): number;
        /** The `[key, value]` at sorted position `i` (negative counts from the end). */
        at(i: number): [K, V] | undefined;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): WBTree;
    }

    /** Ordered map with O(log n) rank and select. The name is historical: storage is a counted B-tree
     * (31 keys per node, per-child subtree counts in inner nodes only, each node its own allocation; see WBTree), not a skip list.
     * Iteration order, rank/at answers and save() records are byte-identical to the old skip list.
     * Measured against it at N=128..100K: set 1.5-1.8x, get 1.5-2.1x, delete 1.3-1.6x,
     * rank 1.5-2.1x, at 1.3-1.9x faster; 37-47 B/entry at N >= 1024 (was 66); up to 128 entries it
     * is one sorted array (see RBTree): 60 B/entry at 16 (was 1147 on the first B-tree), 37 at 128
     * (was 73 on the skip list). Splitting leaves into their own pool cost 3-8% CPU on set, get and
     * rank at N=512..100K against the single-pool B-tree for 20% less memory (46.9 -> 37.5 B/entry
     * at 100K). floorKey/ceilKey take one descent. */
    class SkipList<K extends number | string = number, V = unknown> {
        /** Creates an empty list. */
        constructor(options?: OrderedTreeOptions);
        /** Inserts or replaces. */
        set(k: K, v: V): this;
        /** The value, or `undefined`. */
        get(k: K): V | undefined;
        /** Whether the key is present. */
        has(k: K): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(k: K): boolean;
        /** Ascending keys. */
        keys(): K[];
        /** Values in key order. */
        values(): V[];
        /** Ascending `[key, value]` pairs. */
        entries(): [K, V][];
        [Symbol.iterator](): Iterator<[K, V]>;
        /** The smallest key. */
        firstKey(): K | undefined;
        /** The largest key. */
        lastKey(): K | undefined;
        /** The largest key <= `k`. */
        floorKey(k: K): K | undefined;
        /** The smallest key >= `k`. */
        ceilKey(k: K): K | undefined;
        /** The key count. */
        readonly size: number;
        /** The number of keys below `k`. */
        rank(k: K): number;
        /** The `[key, value]` at sorted position `i` (negative counts from the end). */
        at(i: number): [K, V] | undefined;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): SkipList;
    }

    /** Sparse array over 64-bit indices (a radix tree with 3 mark bits per slot); indices above 2^53 are BigInts. */
    class XArray<V = unknown> {
        /** Creates an empty array. */
        constructor();
        /** Builds from `[index, value]` pairs, or from a typed array as position -> element. */
        static from<T>(src: StructureSource<[number | bigint, T]> | AnyTypedArray): XArray<T>;
        /** Stores `v` at index `i` (a safe integer or a BigInt below 2^64); marks on an occupied slot are kept. */
        set(i: number | bigint, v: V): this;
        /** The value at `i`, or `undefined`. */
        get(i: number | bigint): V | undefined;
        /** Whether index `i` holds a value. */
        has(i: number | bigint): boolean;
        /** Removes index `i` and its marks, reporting whether it held a value. */
        delete(i: number | bigint): boolean;
        /** set() per pair in order; a BigInt64Array/BigUint64Array of indices is read raw. A length mismatch is a RangeError. */
        setMany(indices: StructureSource<number | bigint>, values: StructureSource<V>): this;
        /** get() per index, in order. */
        getMany(indices: StructureSource<number | bigint>): (V | undefined)[];
        /** 1 where has(i), else 0. */
        hasMany(indices: StructureSource<number | bigint>): Uint8Array;
        /** delete() per index; the count removed. */
        deleteMany(indices: StructureSource<number | bigint>): number;
        /** Removes every slot in `[from, max]` (inclusive); the count removed. O(removed + depth). */
        eraseRange(from: number | bigint, max: number | bigint): number;
        /** The first `[index, value]` with `from <= index <= max`. */
        next(from?: number | bigint, max?: number | bigint): [number | bigint, V] | undefined;
        /** The first `[index, value]` in `[from, max]` carrying `mark` (0..2). */
        nextMarked(mark: number, from?: number | bigint, max?: number | bigint): [number | bigint, V] | undefined;
        /** Ascending indices in `[from, max]` carrying `mark`, at most `limit`; an index above 2^53-1 is a RangeError (use findMarkedInto). */
        findMarked(mark: number, from?: number | bigint, max?: number | bigint, limit?: number): Float64Array;
        /** Fills `dest` with ascending marked indices in `[from, max]`; returns the count. BigUint64Array carries the full 64-bit range. */
        findMarkedInto(mark: number, dest: Float64Array | BigUint64Array, from?: number | bigint, max?: number | bigint): number;
        /** Sets (or with `on` false clears) `mark` on an occupied slot; false when the slot is empty. */
        mark(i: number | bigint, mark: number, on?: boolean): boolean;
        /** Whether slot `i` carries `mark`. */
        isMarked(i: number | bigint, mark: number): boolean;
        /** `[index, value]` pairs in index order within `[from, max]`. */
        entries(from?: number | bigint, max?: number | bigint): [number | bigint, V][];
        /** Snapshot iterators in ascending index order (r* = descending). */
        keys(): IterableIterator<number | bigint>;
        values(): IterableIterator<V>;
        rkeys(): IterableIterator<number | bigint>;
        rvalues(): IterableIterator<V>;
        rentries(): IterableIterator<[number | bigint, V]>;
        [Symbol.iterator](): IterableIterator<[number | bigint, V]>;
        /** Removes every slot. */
        clear(): void;
        /** Frees empty nodes and collapses an unused top of the tree. */
        shrinkToFit(): this;
        /** A copy with values and marks. */
        clone(): XArray<V>;
        /** Same indices, SameValueZero values and identical marks. */
        equals(other: unknown): boolean;
        /** The occupied slot count. */
        readonly size: number;
        /** Exact native bytes of the tree nodes. */
        readonly bytes: number;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): XArray;
    }

    /** Path-compressed binary trie over string, byte or CIDR keys; a trie holds one key space at a time. serialize/save
     * write record version 2 (raw keys in walk order, loaded with a path cursor in about linear time); version 1
     * records still load, and a build that predates version 2 refuses it as a truncated DYNS record.
     * Storage: 16-byte nodes with u32 children in 1024-entry chunks (the first chunk grows 8, 16, .. 1024 so small tries stay
     * small and repeated build/drop runs plateau), plus one value slot per entry holding keys up to 16 bytes inline (longer keys
     * own one heap block). Lookups test only the branch bits and compare the full key once at the end; walk order, records and
     * longestPrefix results are unchanged. About 60-68 B/entry for short string keys (was 116), 112 for 35-byte keys (was 173). */
    class PatriciaTrie<V = unknown> {
        /** Creates a trie over UTF-8 strings (default) or `Uint8Array` keys (`keys: "bytes"`). */
        constructor(options?: { keys?: "string" | "bytes" });
        /** Inserts or replaces. */
        set(k: string | Uint8Array, v: V): this;
        /** The value, or `undefined`. */
        get(k: string | Uint8Array): V | undefined;
        /** Whether the key is present. */
        has(k: string | Uint8Array): boolean;
        /** Removes the key, reporting whether it was present. */
        delete(k: string | Uint8Array): boolean;
        /** The `[key, value]` of the longest stored key that prefixes `k`. */
        longestPrefix(k: string | Uint8Array): [string | Uint8Array, V] | undefined;
        /** Every `[key, value]` whose key starts with `prefix`, in byte order. */
        withPrefix(prefix?: string | Uint8Array): [string | Uint8Array, V][];
        /** Stores `v` under an IPv4/IPv6 block such as "10.0.0.0/8" (no length: a host route). */
        addCIDR(cidr: string, v: V): this;
        /** The value of the most specific block containing `ip`; IPv4 and IPv6 never match each other. */
        matchIP(ip: string): V | undefined;
        /** Removes a block, reporting whether it was present. */
        deleteCIDR(cidr: string): boolean;
        /** The key count. */
        readonly size: number;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): PatriciaTrie;
    }

    /** Immutable graph in compressed sparse row form, nodes 0..n-1. */
    class CSRGraph {
        /** Builds from `[src, dst, weight = 1]` edges over 0..2^26 nodes; undirected (`directed: false`) stores each edge both ways. */
        constructor(nodes: number, edges: [number, number, number?][], options?: { directed?: boolean });
        /** The node count. */
        readonly nodes: number;
        /** The stored edge count (twice the input for undirected graphs). */
        readonly edgeCount: number;
        /** Out-neighbours of `v`. */
        neighbors(v: number): Uint32Array;
        /** Out-edge weights of `v`, aligned with `neighbors(v)`. */
        weights(v: number): Float64Array;
        /** The out-degree of `v`. */
        degree(v: number): number;
        /** Hop counts from `src`; -1 where unreachable. */
        bfs(src: number): Int32Array;
        /** Shortest distances and predecessors from `src` (-1: none); a negative weight throws `RangeError`. */
        dijkstra(src: number): { dist: Float64Array; prev: Int32Array };
        /** PageRank by power iteration; dangling mass is spread evenly (defaults 0.85, 100, 1e-10). */
        pagerank(options?: { damping?: number; iterations?: number; tolerance?: number }): Float64Array;
        /** Weakly connected components: a label per node and their count. */
        components(): { count: number; labels: Uint32Array };
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): CSRGraph;
    }

    /** Columns for `SyntaxTree.fromParents`; every column has one entry per node (RangeError otherwise). */
    interface SyntaxTreeColumns {
        /** Parent input index per node; 0xFFFFFFFF marks a root. Out of range: RangeError; a cycle: RangeError. */
        parent: Uint32Array;
        /** Kind index per node, < kinds.length. */
        kind: Uint16Array;
        /** Role index per node, < roles.length (roles option required). */
        role?: Uint8Array;
        /** Sibling sort key; siblings sort by order, then input index (default: input index). */
        order?: Uint32Array;
        /** Token span start; requires tokEnd, tok <= tokEnd. */
        tok?: Uint32Array;
        /** Token span end (inclusive or exclusive is the caller's choice). */
        tokEnd?: Uint32Array;
        /** Opaque 32-bit payload per node. */
        value?: Uint32Array;
    }

    /** Immutable language-generic syntax tree in preorder SoA columns, up to 2^30 nodes, 22 B/node core; queries run in C. */
    class SyntaxTree {
        /** Builds in O(n) (radix sort when order is given), no recursion; kinds: 1..65536 names, roles: up to 256 names. */
        static fromParents(columns: SyntaxTreeColumns, options: { kinds: string[]; roles?: string[] }): SyntaxTree;
        /** Node count; preorder ids are 0..size-1. */
        readonly size: number;
        /** Root count. */
        readonly roots: number;
        /** Kind names, by kind index. */
        readonly kinds: string[];
        /** Role names, by role index. */
        readonly roles: string[];
        /** Bytes held natively. */
        readonly memoryUsage: number;
        /** Kind index of node i (a RangeError when i is not a node id, as for every method taking a node). */
        kind(i: number): number;
        /** Kind name of node i. */
        kindName(i: number): string;
        /** Parent id, -1 for a root. */
        parent(i: number): number;
        /** Exclusive end of the subtree of i: descendants are i+1..end(i)-1. */
        end(i: number): number;
        /** Root depth is 0. */
        depth(i: number): number;
        /** Role index, undefined without a role column. */
        role(i: number): number | undefined;
        /** Payload, undefined without a value column. */
        value(i: number): number | undefined;
        /** Input index this node came from. */
        orig(i: number): number;
        /** [tok, tokEnd], undefined without span columns. */
        span(i: number): [number, number] | undefined;
        /** A copy of a column; parent uses 0xFFFFFFFF for roots; optional columns read undefined when absent; unknown name: RangeError. */
        column(name: "kind"): Uint16Array;
        column(name: "role"): Uint8Array | undefined;
        column(name: "parent" | "end" | "depth" | "orig"): Uint32Array;
        column(name: "tok" | "tokEnd" | "value"): Uint32Array | undefined;
        /** Child ids of i in order; no argument: the roots. */
        children(i?: number): Uint32Array;
        /** Ascending ids of nodes of this kind (index or name) inside root's subtree (itself included), or the whole tree; O(log n + k). */
        ofKind(kind: number | string, root?: number): Uint32Array;
        /** Nearest proper ancestor of i with this kind, -1 if none; O(depth). */
        ancestorOfKind(i: number, kind: number | string): number;
        /** True when a is a proper ancestor of b; O(1). */
        isAncestor(a: number, b: number): boolean;
        /** Single-pass scan over [root, end(root)), skipping notUnderKind and maxDepth subtrees in O(1); strict spec. */
        findInSubtree(root: number, spec: {
            kind?: number | string | (number | string)[];
            role?: number | string | (number | string)[];
            value?: number;
            minDepth?: number;
            maxDepth?: number;
            notUnderKind?: number | string | (number | string)[];
            limit?: number;
        }): Uint32Array;
        /** Immediate children of i with the given kind (index or name), in order; O(degree). */
        childrenOfKind(i: number, kind: number | string): Uint32Array;
        /** First immediate child of i with the given role (index or name), or -1 if none; O(degree). */
        childByRole(i: number, role: number | string): number;
        /** Nearest proper ancestor of i matching any kind in kinds, or -1 if none; O(depth). */
        nearestAncestorAny(i: number, kinds: (number | string)[]): number;
        /** Packed [outer0, inner0, ...] pairs for outerKind ancestors of innerKind nodes via C17 merge-join;
         *  directOnly: true emits only the nearest enclosing outerKind per inner node. */
        subtreesJoin(outerKind: number | string, innerKind: number | string, opts?: {
            directOnly?: boolean;
            limit?: number;
        }): Uint32Array;
        /** A deep copy. */
        clone(): SyntaxTree;
        /** Same columns and names. */
        equals(other: unknown): boolean;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); every invariant is re-validated, parent/depth/kind index rebuilt; see FILES. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): SyntaxTree;
    }

    /** R*-tree of axis-aligned boxes with numeric ids, 1..8 dimensions. */
    class RStarTree {
        /** Creates a tree of `dims` dimensions (default 2). */
        constructor(dims?: number);
        /** Adds box `[lo, hi]` with id `id` (a non-negative safe integer). */
        insert(lo: number[], hi: number[], id: number): this;
        /** Removes the entry with exactly this box and id, reporting whether it existed. */
        remove(lo: number[], hi: number[], id: number): boolean;
        /** Ids of every box intersecting `[lo, hi]` (edges inclusive). */
        search(lo: number[], hi: number[]): number[];
        /** The `k` (1..100000) boxes nearest `point`, closest first, with Euclidean box distance. */
        nearest(point: number[], k?: number): { id: number; distance: number }[];
        /** The entry count. */
        readonly size: number;
        /** The tree height (1 for a single leaf). */
        readonly height: number;
        /** The dimension count. */
        readonly dims: number;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. The tree is bulk-built (STR packing), so its height, node layout, search() order and serialize() bytes may differ from the saved tree; the entry set and every query result set are the same. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): RStarTree;
    }

    /** Suffix array (SA-IS) over a string or bytes; string positions and lengths are UTF-16 units, order is UTF-8 byte order. */
    class SuffixArray {
        /** Builds the array; text over 4 GiB of UTF-8 throws `RangeError`. `cache` (default off): `bucket` (or `cache: true`)
         * builds a table of where each first byte (texts of 1024+ bytes, 1 KiB) or first two bytes (2^18+ bytes, 256 KiB)
         * start in the array, so count/find of patterns at least that long search one block: about 1.3-1.5x faster below
         * 2^18 bytes, 2x at 2^18, 3x at 10 MB. Results never change; a loaded or deserialized array starts without it.
         * Unknown option keys throw TypeError. */
        constructor(text: string | Uint8Array, options?: { cache?: boolean | { bucket?: boolean } });
        /** Suffix start positions in sorted order. */
        array(): Uint32Array;
        /** LCP of each suffix with the previous one in `array()` order (0 first). */
        lcp(): Uint32Array;
        /** How many times `pattern` occurs (0 for the empty pattern). */
        count(pattern: string | Uint8Array): number;
        /** count() for every pattern, converted like count(); a string source is a TypeError. */
        countMany(patterns: StructureSource<string | Uint8Array>): Uint32Array;
        /** Cursors over array() (r* reversed); the array never changes. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        [Symbol.iterator](): IterableIterator<number>;
        /** An independent copy (the bucket table too). */
        clone(): SuffixArray;
        /** Same kind (string or bytes) and same text. */
        equals(other: unknown): boolean;
        /** Exact native bytes: text, array, lcp and bucket table when built, UTF-16 maps for a string. */
        readonly bytes: number;
        /** Ascending start positions of every occurrence of `pattern`. */
        find(pattern: string | Uint8Array): number[];
        /** The longest substring that occurs at least twice, or `undefined`. */
        longestRepeat(): { start: number; length: number } | undefined;
        /** The text length (UTF-16 units for a string, bytes otherwise). */
        readonly length: number;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): SuffixArray;
    }

    /** Ordered map on numeric keys as a B-tree of order 32; iterable over [key, value]; its serialize format differs from SortedMap's. */
    class BTree<V = unknown> {
        /** Creates an empty tree. NaN keys throw `TypeError` ("keys must be ordered numbers, not NaN"). */
        constructor();
        /** Rebuilds a tree from its record. */
        static deserialize<T>(this: new () => BTree<T>, bytes: SerializedBytes): BTree<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => BTree<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): BTree<T>;
        /** Inserts or replaces. O(log n). */
        set(k: number, v: V): this;
        /** The value. O(log n). */
        get(k: number): V | undefined;
        /** Whether the key is present. O(log n). */
        has(k: number): boolean;
        /** Removes the key, reporting whether it was present. O(log n). */
        delete(k: number): boolean;
        /** The smallest key. */
        firstKey(): number | undefined;
        /** The largest key. */
        lastKey(): number | undefined;
        /** The largest key <= k (ceilKey: the smallest >= k). */
        floorKey(k: number): number | undefined;
        /** The smallest key ≥ `k`; `undefined` if none. */
        ceilKey(k: number): number | undefined;
        /** Ascending `[k, v]` pairs in `[lo, hi]`. */
        rangeQuery(lo: number, hi: number): [number, V][];
        /** Ascending keys. */
        keys(): number[];
        /** The key count. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[number, V]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Double-ended queue with O(1) push/pop at both ends; capacity is a power of two that halves when a quarter full. */
    class Deque<V = unknown> {
        /** Creates an empty deque; `capacity` preallocates (at most 2^28, RangeError); a number argument is ignored. */
        constructor(opts?: { capacity?: number });
        /** Builds from `src` in order. */
        static from<T>(src: StructureSource<T>, opts?: { capacity?: number }): Deque<T>;
        /** Rebuilds a deque from its record. */
        static deserialize<T>(this: new () => Deque<T>, bytes: SerializedBytes): Deque<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => Deque<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): Deque<T>;
        /** Appends at the back and returns the new length. */
        pushBack(v: V): number;
        /** Prepends at the front and returns the new length. */
        pushFront(v: V): number;
        /** Appends every item in order; returns the new length. */
        pushBackMany(src: StructureSource<V>): number;
        /** pushFront() per item in order, so the last item ends up first; returns the new length. */
        pushFrontMany(src: StructureSource<V>): number;
        /** Removes and returns the front; `undefined` when empty. */
        popFront(): V | undefined;
        /** Removes and returns the back; `undefined` when empty. */
        popBack(): V | undefined;
        /** Up to `n` items from the front (back), in removal order; undefined = all, NaN = 0, negative is a RangeError. */
        shiftMany(n?: number): V[];
        popMany(n?: number): V[];
        /** Up to `count` items from index `start` without removal; O(count). */
        peekMany(start?: number, count?: number): V[];
        /** Moves the last `k` items to the front (negative: the first to the back); O(min(k, n - k)) mod n. */
        rotate(k?: number): this;
        /** Pops from the front into `dest` and returns the count; nothing is removed if any of those items is not a number (TypeError). */
        drainInto(dest: StructureDrainTarget): number;
        /** The front without removal. */
        peekFront(): V | undefined;
        /** The back without removal. */
        peekBack(): V | undefined;
        /** The element at index `i`. */
        get(i: number): V | undefined;
        /** Removes every element. */
        clear(): void;
        /** Shrinks the buffer to the smallest power of two >= max(length, 8) (freed when empty). */
        shrinkToFit(): this;
        /** A copy. */
        clone(): Deque<V>;
        /** Same length and SameValueZero-equal items in order. */
        equals(other: unknown): boolean;
        /** The element count. */
        readonly length: number;
        readonly size: number;
        /** Exact native bytes (16 per slot of capacity). */
        readonly bytes: number;
        /** A snapshot of the elements. */
        toArray(): V[];
        /** Snapshot iterators front to back (rvalues: back to front); later changes do not show. */
        values(): IterableIterator<V>;
        rvalues(): IterableIterator<V>;
        [Symbol.iterator](): IterableIterator<V>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Doubly-linked list of JS values; element identity is stable. */
    class List<V = unknown> {
        /** Creates an empty list. */
        constructor();
        /** Builds from `src` in order. */
        static from<T>(src: StructureSource<T>): List<T>;
        /** Rebuilds a list from its record. */
        static deserialize<T>(this: new () => List<T>, bytes: SerializedBytes): List<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => List<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): List<T>;
        /** Prepends and returns the new length. */
        pushFront(v: V): number;
        /** Appends and returns the new length. */
        pushBack(v: V): number;
        /** pushFront() per item in order (the last item ends up first); returns the new length. */
        pushFrontMany(src: StructureSource<V>): number;
        /** Appends every item in order; returns the new length. */
        pushBackMany(src: StructureSource<V>): number;
        /** Removes and returns the front. */
        popFront(): V | undefined;
        /** Removes and returns the back. */
        popBack(): V | undefined;
        /** Up to `n` items from the front (back), in removal order; undefined = all, NaN = 0, negative is a RangeError. */
        popFrontMany(n?: number): V[];
        popBackMany(n?: number): V[];
        /** Pops from the front into `dest` and returns the count; nothing is removed if any of those items is not a number (TypeError). */
        drainInto(dest: StructureDrainTarget): number;
        /** Reverses in place by relinking; O(n). */
        reverse(): this;
        /** The front without removal. */
        front(): V | undefined;
        /** The back without removal. */
        back(): V | undefined;
        /** Removes every element. */
        clear(): void;
        /** No-op (nodes are freed as they are removed). */
        shrinkToFit(): this;
        /** A copy. */
        clone(): List<V>;
        /** Same length and SameValueZero-equal items in order. */
        equals(other: unknown): boolean;
        /** The element count. */
        readonly length: number;
        readonly size: number;
        /** Exact native bytes (one node per element). */
        readonly bytes: number;
        /** A head-to-tail snapshot. */
        toArray(): V[];
        /** Snapshot iterators head to tail (rvalues: tail to head). */
        values(): IterableIterator<V>;
        rvalues(): IterableIterator<V>;
        [Symbol.iterator](): IterableIterator<V>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Fixed-capacity circular buffer; push overwrites the oldest when full. */
    class RingBuffer<V = unknown> {
        /** Creates a fixed-capacity circular buffer (1..2^24). */
        constructor(capacity: number);
        /** Builds from `src`, keeping the newest `capacity` items; `capacity` defaults to max(items, 1). */
        static from<T>(src: StructureSource<T>, capacity?: number): RingBuffer<T>;
        /** Rebuilds a buffer from its record. */
        static deserialize<T>(this: new (capacity: number) => RingBuffer<T>, bytes: SerializedBytes): RingBuffer<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new (capacity: number) => RingBuffer<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): RingBuffer<T>;
        /** Appends, evicting the oldest when full; returns the count. */
        push(v: V): number;
        /** push() per item in order; returns the count. */
        pushMany(src: StructureSource<V>): number;
        /** Removes and returns the oldest (newest); `undefined` when empty. */
        shift(): V | undefined;
        pop(): V | undefined;
        /** Up to `n` oldest (newest) items in removal order; undefined = all, NaN = 0, negative is a RangeError. */
        shiftMany(n?: number): V[];
        popMany(n?: number): V[];
        /** Up to `count` items from index `start` without removal. */
        peekMany(start?: number, count?: number): V[];
        /** Moves the newest `k` items to the front (negative: the oldest to the back); O(1) when full. */
        rotate(k?: number): this;
        /** Shifts into `dest` and returns the count; nothing is removed if any of those items is not a number (TypeError). */
        drainInto(dest: StructureDrainTarget): number;
        /** The element at index `i`. */
        get(i: number): V | undefined;
        /** Removes every element; the capacity is kept. */
        clear(): void;
        /** No-op: the capacity is part of the buffer's meaning. */
        shrinkToFit(): this;
        /** A copy with the same capacity. */
        clone(): RingBuffer<V>;
        /** Same capacity, length and SameValueZero-equal items in order. */
        equals(other: unknown): boolean;
        /** The current count. */
        readonly length: number;
        readonly size: number;
        /** The capacity. */
        readonly capacity: number;
        /** Whether the buffer holds `capacity` elements. */
        readonly full: boolean;
        /** Exact native bytes (16 per slot of capacity). */
        readonly bytes: number;
        /** The elements in insertion order. */
        toArray(): V[];
        /** Snapshot iterators oldest to newest (rvalues: newest to oldest). */
        values(): IterableIterator<V>;
        rvalues(): IterableIterator<V>;
        [Symbol.iterator](): IterableIterator<V>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Dynamic bit set backed by 64-bit words. */
    class BitSet {
        /** `nbits` is an initial capacity hint (up to 2^30 bits); the set grows on demand. `cache` (default off) keeps
         * derived acceleration state: `count` (or `cache: true`) keeps the population count up to date on set/clear/flip
         * and recounts once after and/or/xor, so `count` is O(1) instead of O(words); it costs no memory and nothing
         * measurable per write. The cache never changes results or serialize() bytes, and a deserialized or loaded set
         * starts with it off. Unknown option keys throw TypeError. */
        constructor(nbits?: number, options?: { cache?: boolean | { count?: boolean } });
        /** A set with every listed index set; an index >= 2^30 is a RangeError. */
        static from(indices: StructureSource<number>): BitSet;
        /** Rebuilds a bit set from its record (chunked or raw, up to 2^24 words; chunked past 2^22 words needs a set last word);
         * allocated words stay under twice the end of the last non-empty 1024-word chunk; a larger or malformed record throws. */
        static deserialize(bytes: SerializedBytes): BitSet;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): BitSet;
        /** Sets the bit; indices above the current size grow the set. NaN, negative, fractional or ≥ 2^30 is a `RangeError`. */
        set(i: number): this;
        /** Clears the bit (any integer 0..2^32-1; past the size a no-op); NaN, negative or fractional is a RangeError. */
        clear(i: number): this;
        /** Clears every bit; the capacity stays (shrinkToFit frees it). */
        clearAll(): void;
        /** set() per index; an index >= 2^30 is a RangeError and nothing is set. */
        setMany(indices: StructureSource<number>): this;
        /** clear() per index. */
        clearMany(indices: StructureSource<number>): this;
        /** get() per index: 1 or 0. */
        getMany(indices: StructureSource<number>): Uint8Array;
        /** Flips the bit; indices above the current size grow the set. NaN, negative, fractional or ≥ 2^30 is a `RangeError`. */
        flip(i: number): this;
        /** False past the allocated size; the index is an integer 0..2^32-1, else RangeError. */
        get(i: number): boolean;
        /** The first set bit at position >= from (an integer 0..2^32-1, else RangeError), or -1. */
        nextSet(from: number): number;
        /** Number of set bits. */
        readonly count: number;
        /** Number of set bits (Set-style alias of count). */
        readonly size: number;
        /** Exact native bytes: 16 plus 8 per allocated word. */
        readonly bytes: number;
        /** Frees the words past the last set bit. */
        shrinkToFit(): this;
        /** Same set bits, whatever the capacities; false for anything but a BitSet. */
        equals(other: unknown): boolean;
        /** An independent copy (count cache setting included). */
        clone(): BitSet;
        /** In-place word AND; bits past `other` clear. */
        and(other: BitSet): this;
        /** In-place word OR; `this` grows as needed. */
        or(other: BitSet): this;
        /** In-place word XOR; `this` grows as needed. */
        xor(other: BitSet): this;
        /** Ascending indices of set bits (a snapshot); more than 2^28 is a RangeError. */
        toArray(): number[];
        /** Live cursors, ascending (r* = descending): each step yields the next set index past the last one, so bits set ahead
         * are seen and cleared ones skipped, at any count; keys() = values(), entries() yields [i, i]. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        keys(): IterableIterator<number>;
        rkeys(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        rentries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<number>;
        /** Writes set indices from the `start`-th (0-based, default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The contents as a compact type-tagged record: chunked at every size, trailing zero words not written. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Disjoint-set forest with path halving and union by rank. */
    class UnionFind {
        /** Elements are 0..n-1 (n up to 2^26). Iterates as an array of representatives: index = element, value = find(element). */
        constructor(n?: number);
        /** union(i, labels[i]) for every i, so from(uf.toArray()) rebuilds uf's partition. A label >= labels.length is a RangeError. */
        static from(labels: StructureSource<number>): UnionFind;
        /** Rebuilds a forest from its record. */
        static deserialize(bytes: SerializedBytes): UnionFind;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): UnionFind;
        /** The representative of the set containing x. */
        find(x: number): number;
        /** Merges the sets of x and y; false when they were already joined. */
        union(x: number, y: number): boolean;
        /** Whether both elements are in the same component. */
        connected(x: number, y: number): boolean;
        /** union() per pair in order; returns the merges. Unequal lengths or any element out of range is a RangeError and nothing is merged. */
        unionMany(xs: StructureSource<number>, ys: StructureSource<number>): number;
        /** 1 where connected(xs[i], ys[i]), else 0. */
        connectedMany(xs: StructureSource<number>, ys: StructureSource<number>): Uint8Array;
        /** find() per element. */
        findMany(xs: StructureSource<number>): Uint32Array;
        /** Members in x's set. The first call builds a 4 byte/element size table (O(n)) that union keeps; shrinkToFit drops it. */
        setSize(x: number): number;
        /** One ascending member list per set, sets ordered by smallest member. */
        components(): Uint32Array[];
        /** Number of disjoint components. */
        readonly count: number;
        /** Element count. */
        readonly size: number;
        /** Exact native bytes (5 per element, 9 while the size table exists). */
        readonly bytes: number;
        /** Puts every element back in its own set. */
        clear(): void;
        /** Frees the setSize() table. */
        shrinkToFit(): this;
        /** Same size and the same partition, whatever the representatives. */
        equals(other: unknown): boolean;
        /** Snapshot iterators in index order (r* = reverse); later changes do not show. Iteration yields values. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        keys(): IterableIterator<number>;
        rkeys(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        rentries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<number>;
        /** Every value in index order. */
        toArray(): number[];
        /** Writes values from index `start` (default 0; negative is a RangeError) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** A copy. */
        clone(): UnionFind;
        /** The contents as a compact type-tagged record; more than 2^24 elements throws RangeError (save() too). */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Fenwick tree over a fixed-size vector of doubles. */
    class Fenwick {
        /** `n` positions (up to 2^26), all 0. Iterates as an array of the values. */
        constructor(n: number);
        /** Builds from the values in O(n); batch values must be numbers (TypeError). */
        static from(values: StructureSource<number>): Fenwick;
        /** Rebuilds a tree from its record. */
        static deserialize(bytes: SerializedBytes): Fenwick;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): Fenwick;
        /** Adds `delta` to position `i`. Out-of-range throws `RangeError`. */
        update(i: number, delta: number): this;
        /** update() per pair in order. Unequal lengths or any index out of range is a RangeError and nothing changes. */
        updateMany(indices: StructureSource<number>, deltas: StructureSource<number>): this;
        /** The value at `i`, derived from the partial sums: exact for integer sums below 2^53, rounded otherwise, NaN after an Infinity. */
        get(i: number): number;
        /** Sum of positions [0..i] inclusive. */
        prefixSum(i: number): number;
        /** prefixSum() per index. */
        prefixSumMany(indices: StructureSource<number>): Float64Array;
        /** Sum of [lo..hi] inclusive; 0 for an empty range. */
        rangeQuery(lo: number, hi: number): number;
        /** rangeQuery() per pair; unequal lengths or an index out of range is a RangeError. */
        rangeQueryMany(lo: StructureSource<number>, hi: StructureSource<number>): Float64Array;
        /** First index whose prefixSum is >= sum (upperBound: > sum), else size; O(log n). Needs values >= 0; NaN is a RangeError. */
        lowerBound(sum: number): number;
        upperBound(sum: number): number;
        /** The number of positions. */
        readonly size: number;
        /** Exact native bytes (8 per position). */
        readonly bytes: number;
        /** Sets every value to 0. */
        clear(): void;
        /** No-op (the array is exactly sized). */
        shrinkToFit(): this;
        /** Same size and SameValueZero partial sums, so every query answers alike. */
        equals(other: unknown): boolean;
        /** Snapshot iterators in index order (r* = reverse); later changes do not show. Iteration yields values. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        keys(): IterableIterator<number>;
        rkeys(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        rentries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<number>;
        /** Every value in index order. */
        toArray(): number[];
        /** Writes values from index `start` (default 0; negative is a RangeError) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** A copy. */
        clone(): Fenwick;
        /** The contents as a compact type-tagged record; more than 2^24 positions throws RangeError (save() too). */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Iterative segment tree with an associative fold: "sum"|"min"|"max". */
    class SegTree {
        /** `n` leaves (1..2^26) at the identity: 0, +Infinity (min), -Infinity (max). min/max follow Math.min/Math.max (NaN wins, -0 < +0). */
        constructor(n: number, op?: SegOp);
        /** Builds from the leaf values in O(n); 1..2^26 numbers (RangeError, TypeError). */
        static from(values: StructureSource<number>, op?: SegOp): SegTree;
        /** Rebuilds a tree from its record. */
        static deserialize(bytes: SerializedBytes): SegTree;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): SegTree;
        /** Assigns leaf `i`, re-folding the path to the root. */
        update(i: number, value: number): this;
        /** update() per pair in order (O(n) rebuild for large batches). Unequal lengths or any index out of range changes nothing. */
        updateMany(indices: StructureSource<number>, values: StructureSource<number>): this;
        /** The leaf at `i`. */
        get(i: number): number;
        /** The fold over `[lo..hi]`; the identity for an empty (`lo > hi`) range. */
        rangeQuery(lo: number, hi: number): number;
        /** rangeQuery() per pair; unequal lengths or an index out of range is a RangeError. */
        rangeQueryMany(lo: StructureSource<number>, hi: StructureSource<number>): Float64Array;
        /** The number of leaves. */
        readonly size: number;
        /** The fold this tree was built with. */
        readonly op: SegOp;
        /** Exact native bytes (16 per leaf). */
        readonly bytes: number;
        /** Sets every leaf to the identity. */
        clear(): void;
        /** No-op (the array is exactly sized). */
        shrinkToFit(): this;
        /** Same op, size and SameValueZero leaves. */
        equals(other: unknown): boolean;
        /** Snapshot iterators in index order (r* = reverse); later changes do not show. Iteration yields values. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        keys(): IterableIterator<number>;
        rkeys(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        rentries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<number>;
        /** Every value in index order. */
        toArray(): number[];
        /** Writes values from index `start` (default 0; negative is a RangeError) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** A copy. */
        clone(): SegTree;
        /** The contents as a compact type-tagged record; more than 2^23 leaves throws RangeError (save() too). */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Probabilistic set membership; no false negatives. False-positive rate about (1 - e^(-hashes*n/bits))^hashes after n keys. */
    class BloomFilter {
        /** `bits` 1..2^30; `hashes` defaults to 3 (ToNumber, clamped to 1..32). `seed` (integer 0..2^53-1 or bigint < 2^64; default
         * a fresh random seed per instance) keys xxh64 against hash flooding; filters merge only with an equal seed, so pass the same { seed } to both. Unknown option keys throw TypeError. */
        constructor(bits: number, hashes?: number, options?: { seed?: number | bigint });
        /** Rebuilds a filter from its record, seed and hash kind included (pre-seed records keep their unseeded hash, seed 0n); accepts every size the constructor does.
         * A record claiming more than 2^30 bits, or carrying fewer words than it claims, is a TypeError; sparse records stop at 2^22 words, larger filters are written raw. */
        static deserialize(bytes: SerializedBytes): BloomFilter;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): BloomFilter;
        /** Sets the key's `hashes` bits (key = ToString(key)). */
        add(key: string): this;
        /** False means definitely absent; true means probably present. */
        mayContain(key: string): boolean;
        /** add() per key; every key is converted (ToString; integer typed arrays as decimal) before any bit is set. A string source is a TypeError. */
        addMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): this;
        /** mayContain() per key: 1 or 0. */
        mayContainMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): Uint8Array;
        /** Word OR of `other` into this; TypeError unless bits, hashes and seed are equal. */
        merge(other: BloomFilter): this;
        /** Clears every bit; size and seed stay. */
        clear(): this;
        /** An independent copy (same seed). */
        clone(): BloomFilter;
        /** Same bits, hashes, seed and set bits; false for anything but a BloomFilter. */
        equals(other: unknown): boolean;
        /** Writes set-bit indices, ascending, from the `start`-th (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The number of bits. */
        readonly bits: number;
        /** The number of hashes. */
        readonly hashes: number;
        /** The hash seed. */
        readonly seed: bigint;
        /** Exact native bytes: 32 plus 8 per 64-bit word. */
        readonly bytes: number;
        /** The number of set bits. */
        readonly setBits: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Set of byte strings with prefix queries. */
    class Trie {
        /** Creates an empty trie. */
        constructor();
        /** Rebuilds a trie from its record. */
        static deserialize(bytes: SerializedBytes): Trie;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): Trie;
        /** Stores the key; re-inserting an existing key is a no-op. */
        insert(key: string): this;
        /** Whether the key is present. */
        has(key: string): boolean;
        /** Removes the key, reporting whether it was present; the branch the key leaves empty is unlinked (its node memory is kept until the trie is freed), so every reachable node still leads to a stored key. */
        delete(key: string): boolean;
        /** Every stored key starting with `prefix`. Ascending order is *not* guaranteed (sibling insertion order). */
        keysWithPrefix(prefix: string): string[];
        /** Whether some stored key starts with `prefix` (UTF-8 bytes); "" is true for a non-empty trie. One walk of O(len prefix), allocating nothing and building no key list, unlike keysWithPrefix(prefix).length > 0. */
        hasPrefix(prefix: string): boolean;
        /** The longest stored key that is a prefix of str, or "". */
        longestPrefix(str: string): string;
        /** The number of stored keys. */
        readonly size: number;
        [Symbol.iterator](): Iterator<string>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** String key to uint64 count, saturating at 2^64-1; counts above 2^53-1 read back as the nearest double. */
    class Multiset {
        /** Creates an empty multiset. */
        constructor();
        /** Rebuilds a multiset from its record. */
        static deserialize(bytes: SerializedBytes): Multiset;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): Multiset;
        /** The key's new count. Defaults: n 1. */
        add(key: string, n?: number): number;
        /** Subtracts, returning the new count (flooring at 0; the record is dropped at 0). Defaults: n 1. */
        remove(key: string, n?: number): number;
        /** The key's count. */
        count(key: string): number;
        /** Whether the key is present. */
        has(key: string): boolean;
        /** Sets the count exactly. */
        setCount(key: string, count: number): this;
        /** Removes the key entirely, reporting whether it was present. */
        delete(key: string): boolean;
        /** Drops all entries. */
        clear(): void;
        /** The distinct keys. */
        elementSet(): string[];
        /** The keys with their counts. */
        entrySet(): [string, number][];
        /** Distinct key count. */
        readonly size: number;
        /** Sum of all counts. */
        readonly totalSize: number;
        [Symbol.iterator](): Iterator<[string, number]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** String key to a growing value array. */
    class Multimap<V = unknown> {
        /** Creates an empty multimap. */
        constructor();
        /** Rebuilds a multimap from its record. */
        static deserialize<T>(this: new () => Multimap<T>, bytes: SerializedBytes): Multimap<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => Multimap<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): Multimap<T>;
        /** Appends one value. */
        put(key: string, value: V): this;
        /** A fresh array of all values for the key (empty if none). */
        get(key: string): V[];
        /** The number of values for the key. */
        count(key: string): number;
        /** Removes every value for the key; returns how many. */
        delete(key: string): number;
        /** Removes the value at `index`. Both arguments required (`TypeError` otherwise). */
        removeAt(key: string, index: number): V | undefined;
        /** The distinct keys. */
        keys(): string[];
        /** Flattened pairs. */
        entries(): [string, V][];
        /** Total values. */
        readonly size: number;
        /** Distinct keys. */
        readonly keyCount: number;
        [Symbol.iterator](): Iterator<[string, V]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Two-way string-to-string map. */
    class BiMap {
        /** Creates an empty bimap. */
        constructor();
        /** Rebuilds a bimap from its record. */
        static deserialize(bytes: SerializedBytes): BiMap;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): BiMap;
        /** Throws `TypeError` if the value is already bound to another key. */
        set(key: string, value: string): this;
        /** Sets the pair, evicting any entry that already holds the value. */
        forceSet(key: string, value: string): this;
        /** Forward lookup. */
        get(key: string): string | undefined;
        /** The key mapped to `value` (the inverse lookup). */
        keyOf(value: string): string | undefined;
        /** Whether the key is bound. */
        has(key: string): boolean;
        /** Whether the value is bound. */
        hasValue(value: string): boolean;
        /** Drops the key and its value, reporting whether it was present. */
        delete(key: string): boolean;
        /** Drops the value and its key, reporting whether it was present. */
        deleteValue(value: string): boolean;
        /** The forward pairs. */
        entries(): [string, string][];
        /** The inverse pairs. */
        inverseEntries(): [string, string][];
        /** Drops all pairs. */
        clear(): void;
        /** The number of pairs. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[string, string]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Sparse two-dimensional string-to-string-to-value map. */
    class Table<V = unknown> {
        /** Creates an empty table. */
        constructor();
        /** Rebuilds a table from its record. */
        static deserialize<T>(this: new () => Table<T>, bytes: SerializedBytes): Table<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => Table<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): Table<T>;
        /** Sets a cell, replacing the old value. */
        put(row: string, col: string, value: V): this;
        /** The cell value. */
        get(row: string, col: string): V | undefined;
        /** Whether the cell is present. */
        has(row: string, col: string): boolean;
        /** Removes a cell, reporting whether it was present. */
        delete(row: string, col: string): boolean;
        row(r: string): [string, V][];
        /** The column's cells; a linear scan of the sparse cell array. */
        column(c: string): [string, V][];
        /** Every occupied cell. */
        cells(): [string, string, V][];
        /** The cell count. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[string, string, V]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** A set of numeric intervals [lo, hi), kept disjoint and merged on insert. */
    class RangeSet {
        /** Creates an empty range set. */
        constructor();
        /** Rebuilds a range set from its record. */
        static deserialize(bytes: SerializedBytes): RangeSet;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): RangeSet;
        /** Unions an interval; overlapping neighbours merge as needed. NaN bounds throw `RangeError`. */
        add(lo: number, hi: number): this;
        /** Subtracts an interval; overlapping neighbours split as needed. */
        remove(lo: number, hi: number): this;
        /** Whether the point is covered. */
        contains(x: number): boolean;
        /** True when [lo, hi) lies entirely inside the set. */
        encloses(lo: number, hi: number): boolean;
        /** Whether the interval overlaps any stored range. */
        intersects(lo: number, hi: number): boolean;
        /** The disjoint ranges in order. */
        ranges(): [number, number][];
        /** The gaps of [lo, hi) outside the set. */
        complement(lo: number, hi: number): [number, number][];
        /** Drops all ranges. */
        clear(): void;
        /** The number of disjoint ranges. */
        readonly size: number;
        /** The total covered length. */
        readonly measure: number;
        [Symbol.iterator](): Iterator<[number, number]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Map from numeric intervals [lo, hi) to values; overlapping puts split. */
    class RangeMap<V = unknown> {
        /** Creates an empty range map. */
        constructor();
        /** Rebuilds a range map from its record. */
        static deserialize<T>(this: new () => RangeMap<T>, bytes: SerializedBytes): RangeMap<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => RangeMap<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): RangeMap<T>;
        /** Assigns the whole span; an empty range (`hi <= lo`) stores nothing. */
        put(lo: number, hi: number, value: V): this;
        /** The value of the range containing `x`, or `undefined` if uncovered. */
        get(x: number): V | undefined;
        /** Clears a span, splitting neighbour ranges. */
        remove(lo: number, hi: number): this;
        /** The stored ranges in order. */
        entries(): [number, number, V][];
        /** The number of stored ranges. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[number, number, V]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Interval store with overlap enumeration (closed [lo, hi] spans). */
    class IntervalTree<V = unknown> {
        /** Creates an empty interval tree. */
        constructor();
        /** Rebuilds an interval tree from its record. */
        static deserialize<T>(this: new () => IntervalTree<T>, bytes: SerializedBytes): IntervalTree<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => IntervalTree<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): IntervalTree<T>;
        /** `lo` must not exceed `hi`; an inverted pair or a NaN bound is a RangeError. */
        insert(lo: number, hi: number, value: V): this;
        /** Entries whose interval overlaps [lo, hi] (closed endpoints); at(x) returns those containing x. */
        overlapping(lo: number, hi: number): [number, number, V][];
        /** The degenerate point query `[x, x]`. */
        at(x: number): [number, number, V][];
        /** The interval count. */
        readonly size: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Count-min sketch: depth rows of width saturating u64 counters; count(k) overestimates by at most e*N/width with probability 1 - e^-depth. */
    class CountMinSketch {
        /** `depth` defaults to 5 (at most 64); width * depth must not exceed 2^24 counters. `seed` (integer 0..2^53-1 or bigint < 2^64;
         * default a fresh random seed per instance) keys xxh64 against flooding; sketches merge only with an equal seed, so pass the same { seed } to both. Unknown option keys throw TypeError. */
        constructor(width: number, depth?: number, options?: { seed?: number | bigint });
        /** Rebuilds a sketch from its record, seed included (pre-seed records decode with seed 0n); accepts every size the constructor does.
         * A record claiming more than 2^24 counters, or carrying fewer counters than it claims, is a TypeError; sparse records stop at 2^22 counters, larger ones are raw. */
        static deserialize(bytes: SerializedBytes): CountMinSketch;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): CountMinSketch;
        /** Counts `n` occurrences (default 1): a number 0..2^64 (fractions truncate) or a bigint < 2^64; NaN, Infinity or negative is a RangeError. */
        add(key: string, n?: number | bigint): this;
        /** The estimate for the key; an overestimate (an upper bound); above 2^53 it rounds. */
        count(key: string): number;
        /** add() per key; `counts` (numbers, same length; default 1 each) are all checked before anything is added. A string source is a TypeError. */
        addMany(keys: StructureSource<string | number | bigint> | AnyTypedArray, counts?: StructureSource<number>): this;
        /** count() per key. */
        countMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): Float64Array;
        /** Adds another sketch into this one; TypeError unless width, depth and seed are equal, or for the sketch itself. */
        merge(other: CountMinSketch): this;
        /** Zeroes every counter and the total; shape and seed stay. */
        clear(): this;
        /** An independent copy (same seed). */
        clone(): CountMinSketch;
        /** Same shape, seed, total and counters; false for anything but a CountMinSketch. */
        equals(other: unknown): boolean;
        /** Writes counters, row-major, from the `start`-th (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The number of counters per row. */
        readonly width: number;
        /** The number of rows. */
        readonly depth: number;
        /** The total number of occurrences added. */
        readonly totalCount: number;
        /** The hash seed. */
        readonly seed: bigint;
        /** Exact native bytes: 32 plus 8 per counter. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Cardinality estimator over string keys (Ertl's improved estimator); relative standard error about 1.04 / sqrt(2^precision). */
    class HyperLogLog {
        /** `precision` is 4..18, default 14 (16 KiB of registers). `seed` (integer 0..2^53-1 or bigint < 2^64; default a fresh random seed per instance)
         * keys xxh64 against flooding; estimators merge only with an equal seed, so pass the same { seed } to both. Unknown option keys throw TypeError. */
        constructor(precision?: number, options?: { seed?: number | bigint });
        /** Rebuilds an estimator from its record (seed included; records written before seeds decode with seed 0n). */
        static deserialize(bytes: SerializedBytes): HyperLogLog;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): HyperLogLog;
        /** Folds the key's hash into one register. */
        add(key: string): this;
        /** add() per key; every key is converted (ToString; integer typed arrays as decimal) first. A string source is a TypeError. */
        addMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): this;
        /** The cardinality estimate. */
        count(): number;
        /** Unions the registers; TypeError unless precision and seed are equal. */
        merge(other: HyperLogLog): this;
        /** Zeroes every register; precision and seed stay. */
        clear(): this;
        /** An independent copy (same seed). */
        clone(): HyperLogLog;
        /** Same precision, seed and registers; false for anything but a HyperLogLog. */
        equals(other: unknown): boolean;
        /** Writes registers from the `start`-th (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The exponent: the estimator holds `2^precision` registers. */
        readonly precision: number;
        /** The number of registers (`2^precision`). */
        readonly registers: number;
        /** The hash seed. */
        readonly seed: bigint;
        /** Exact native bytes: 296 plus 1 per register. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Redis-style sorted set: unique string members ordered by (score, member bytes), with O(log n) rank queries. */
    class ZSet {
        /** Creates an empty sorted set. */
        constructor();
        /** Rebuilds a sorted set from its record. */
        static deserialize(bytes: SerializedBytes): ZSet;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): ZSet;
        /** Sets the member's score; true when the member is new. A NaN score is a TypeError. */
        add(member: string, score: number): boolean;
        /** Adds `delta` to the score (a missing member starts at 0) and returns the new score. */
        incrBy(member: string, delta: number): number;
        /** The member's score, or undefined. */
        score(member: string): number | undefined;
        /** Whether the member is present. */
        has(member: string): boolean;
        /** Removes the member; false when it was absent. */
        delete(member: string): boolean;
        /** The 0-based position in ascending order, or undefined. */
        rank(member: string): number | undefined;
        /** The 0-based position in descending order, or undefined. */
        revRank(member: string): number | undefined;
        /** The entry at a 0-based rank; a negative index counts from the end. */
        at(index: number): [string, number] | undefined;
        /** Entries from rank `start` to `stop` inclusive (negatives count from the end, as ZRANGE). */
        range(start: number, stop: number, opts?: { reverse?: boolean }): [string, number][];
        /** Every entry in ascending order. */
        entries(): [string, number][];
        /** Entries with min <= score <= max; `reverse` walks from max down. */
        rangeByScore(min: number, max: number, opts?: { offset?: number; limit?: number; reverse?: boolean }): [string, number][];
        /** The number of members with min <= score <= max, without materialising them. */
        countByScore(min: number, max: number): number;
        /** Removes members with min <= score <= max and returns how many. */
        removeRangeByScore(min: number, max: number): number;
        /** Removes ranks `start`..`stop` inclusive (ZREMRANGEBYRANK) and returns how many. */
        removeRangeByRank(start: number, stop: number): number;
        /** Removes and returns the lowest entry. */
        popMin(): [string, number] | undefined;
        /** Removes and returns the highest entry. */
        popMax(): [string, number] | undefined;
        /** Removes every member. */
        clear(): void;
        /** The member count. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[string, number]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Sorted map over string keys in UTF-8 byte order (code-point order), with O(1) get and O(log n) seeks and ranks. */
    class OrderedMap<V = unknown> {
        /** Creates an empty map. */
        constructor();
        /** Rebuilds a map from its record. */
        static deserialize<T>(this: new () => OrderedMap<T>, bytes: SerializedBytes): OrderedMap<T>;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load<T>(this: new () => OrderedMap<T>, path: import("dyna:file").Path, opts?: PersistLoadOptions): OrderedMap<T>;
        /** Inserts or replaces the value for `key`. */
        set(key: string, value: V): this;
        /** The value for `key`, or undefined. */
        get(key: string): V | undefined;
        /** Whether `key` is present. */
        has(key: string): boolean;
        /** Removes `key`; false when it was absent. */
        delete(key: string): boolean;
        /** The smallest key. */
        firstKey(): string | undefined;
        /** The largest key. */
        lastKey(): string | undefined;
        /** The largest key <= `key`. */
        floorKey(key: string): string | undefined;
        /** The smallest key >= `key`. */
        ceilKey(key: string): string | undefined;
        /** The largest key < `key`. */
        lowerKey(key: string): string | undefined;
        /** The smallest key > `key`. */
        higherKey(key: string): string | undefined;
        /** The number of keys < `key`. */
        rank(key: string): number;
        /** The entry at a 0-based position; a negative index counts from the end. */
        at(index: number): [string, V] | undefined;
        /** Entries with lo <= key <= hi; `reverse` walks from hi down. */
        rangeQuery(lo: string, hi: string, opts?: { limit?: number; reverse?: boolean }): [string, V][];
        /** Entries whose key starts with `prefix`, in key order. */
        prefix(prefix: string, opts?: { limit?: number }): [string, V][];
        /** Removes keys with lo <= key <= hi and returns how many. */
        deleteRange(lo: string, hi: string): number;
        /** Every key in order. */
        keys(): string[];
        /** Every entry in key order. */
        entries(): [string, V][];
        /** Removes every key. */
        clear(): void;
        /** The key count. */
        readonly size: number;
        [Symbol.iterator](): Iterator<[string, V]>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Compressed set of uint32 values (array, bitmap and full 2^16 containers); set algebra runs in C per 64 Ki chunk. */
    class RoaringBitmap {
        /** Creates a bitmap, optionally from integers in 0..2^32-1. */
        constructor(values?: StructureSource<number>);
        /** new RoaringBitmap(values). */
        static from(values: StructureSource<number>): RoaringBitmap;
        /** Rebuilds a bitmap from its record; only canonical containers are accepted. */
        static deserialize(bytes: SerializedBytes): RoaringBitmap;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): RoaringBitmap;
        /** Adds `x` (an integer in 0..2^32-1). */
        add(x: number): this;
        /** Adds `x`; true when it was not already present. */
        tryAdd(x: number): boolean;
        /** Adds every value (any order; sorted natively); all or nothing on a bad value or out of memory. */
        addMany(values: StructureSource<number>): this;
        /** Removes every value; returns how many were present. All or nothing. */
        removeMany(values: StructureSource<number>): number;
        /** has() per value: 1 or 0. */
        hasMany(values: StructureSource<number>): Uint8Array;
        /** Adds the half-open range [lo, hi); bounds are integers in 0..2^32. All or nothing on out of memory. */
        addRange(lo: number, hi: number): this;
        /** Removes the half-open range [lo, hi). All or nothing on out of memory. */
        removeRange(lo: number, hi: number): this;
        /** Removes `x`; false when it was absent. */
        delete(x: number): boolean;
        /** Whether `x` is present. */
        has(x: number): boolean;
        /** The number of values <= `x`. */
        rank(x: number): number;
        /** The value at a 0-based position in ascending order; undefined past the end, RangeError for NaN, negative or fractional. */
        select(i: number): number | undefined;
        /** The number of values in [lo, hi). */
        rangeCardinality(lo: number, hi: number): number;
        /** Intersects in place. */
        and(other: RoaringBitmap): this;
        /** Unions in place. */
        or(other: RoaringBitmap): this;
        /** Symmetric difference in place. */
        xor(other: RoaringBitmap): this;
        /** Removes every value of `other` in place. */
        andNot(other: RoaringBitmap): this;
        /** |this AND other| without building the result. */
        andCardinality(other: RoaringBitmap): number;
        /** |this OR other| without building the result. */
        orCardinality(other: RoaringBitmap): number;
        /** |this XOR other| without building the result. */
        xorCardinality(other: RoaringBitmap): number;
        /** |this AND NOT other| without building the result. */
        andNotCardinality(other: RoaringBitmap): number;
        /** Whether the two share a value. */
        intersects(other: RoaringBitmap): boolean;
        /** Whether every value is also in `other`. */
        isSubsetOf(other: RoaringBitmap): boolean;
        /** Whether both hold the same values; false for anything but a RoaringBitmap. */
        equals(other: unknown): boolean;
        /** |A AND B| / |A OR B|; 1 for two empty bitmaps. */
        jaccard(other: RoaringBitmap): number;
        /** The smallest value. */
        min(): number | undefined;
        /** The largest value. */
        max(): number | undefined;
        /** The values in ascending order (a snapshot); more than 2^28 values is a RangeError. */
        toArray(): Uint32Array;
        /** Writes values from the `start`-th (0-based, default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** Trims array containers and the container list to their sizes. */
        shrinkToFit(): this;
        /** An independent copy. */
        clone(): RoaringBitmap;
        /** Removes every value. */
        clear(): void;
        /** Whether no value is present. */
        isEmpty(): boolean;
        /** The number of values (up to 2^32). */
        readonly size: number;
        /** Exact native bytes: 16, 24 per container slot, 2 per array slot, 8192 per bitmap container. */
        readonly bytes: number;
        /** Live cursors, ascending (r* = descending): each step yields the next value past the last one, so values added ahead
         * are seen and deleted ones skipped, at any count; keys() = values(), entries() yields [v, v]. */
        values(): IterableIterator<number>;
        rvalues(): IterableIterator<number>;
        keys(): IterableIterator<number>;
        rkeys(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        rentries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<number>;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Merging t-digest (k1 scale): streaming quantiles whose error shrinks toward the tails. */
    class TDigest {
        /** `compression` (delta, 10..10000) defaults to 100; about 1.6 * delta centroids are kept. */
        constructor(compression?: number);
        /** Rebuilds a digest from its record. */
        static deserialize(bytes: SerializedBytes): TDigest;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): TDigest;
        /** Adds a finite value with a positive finite weight (default 1); RangeError, nothing added, when the total
         * weight would pass 2^1023 or the weighted sum would overflow. */
        add(x: number, weight?: number): this;
        /** add() per value with weights[i] (default 1, same length); a non-finite value is a RangeError. All are checked first (all or nothing). */
        addMany(values: StructureSource<number> | Float64Array | Float32Array, weights?: StructureSource<number>): this;
        /** The estimated value at quantile q in 0..1, within [min, max]; NaN when empty. Reads (quantile, quantiles, cdf, centroids, merge's source, serialize) never flush the insert buffer (out of memory: they flush, merge throws), so a queried or checkpointed digest estimates like one that was not.
         * One sample counts as weight min(1, smallest centroid weight): weights >= 1 are sample counts; uniform fractional weights estimate like unit ones. */
        quantile(q: number): number;
        /** quantile() for each q, in one call. */
        quantiles(qs: StructureSource<number> | Float64Array): Float64Array;
        /** The estimated fraction of weight <= x; NaN when empty. */
        cdf(x: number): number;
        /** cdf() for each x, in one call; a NaN element is a TypeError. */
        cdfs(xs: StructureSource<number> | Float64Array): Float64Array;
        /** Adds another digest's centroids (and its unflushed values) into this one (any compression merges, merging itself doubles every weight);
         * `other` is left unchanged. RangeError, nothing changed, when the total weight would pass 2^1023 or the sum overflow. */
        merge(other: TDigest): this;
        /** Empties the digest; compression stays. */
        clear(): this;
        /** An independent copy that estimates identically. */
        clone(): TDigest;
        /** Same compression and bit-identical state (centroids, insert buffer, min, max, sum); false for anything but a TDigest. */
        equals(other: unknown): boolean;
        /** Writes the compressed centroids as mean, weight cells from cell `start` (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The total weight added. It is the left-to-right sum of the stored weights, so a serialize() round trip keeps it bit-exact. */
        readonly count: number;
        /** The smallest value added, or undefined. */
        readonly min: number | undefined;
        /** The largest value added, or undefined. */
        readonly max: number | undefined;
        /** The exact weighted mean, or undefined. */
        readonly mean: number | undefined;
        /** The centroid count a compression of the current contents yields. */
        readonly centroids: number;
        /** The delta given to the constructor. */
        readonly compression: number;
        /** Native bytes: 96 plus 16 * (6 * compression + 64) per centroid array (1 to 3; queries add 2). */
        readonly bytes: number;
        /** The contents as a compact type-tagged record, insert buffer included: deserialize() restores the exact state, so later estimates match a digest that was never serialized. Records from earlier versions (no buffer) still load. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Space-Saving heavy hitters: k counters; any key seen more than total/k times is guaranteed to be listed. */
    class TopK {
        /** `k` is 1..2^20. Keys index through xxh64 with a fresh random per-instance seed (never stored; results do not depend on it). */
        constructor(k: number);
        /** Rebuilds a summary from its record (a fresh index seed). */
        static deserialize(bytes: SerializedBytes): TopK;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): TopK;
        /** Counts `n` (positive finite, default 1) occurrences; returns the key it evicted (smallest count, ties by key bytes), if any.
         * RangeError when total would overflow and out-of-memory errors leave the summary unchanged. */
        add(key: string, n?: number): string | undefined;
        /** add() per key with counts[i] (default 1, same length); counts and the total are checked first; out of memory part way keeps the keys before it. */
        addMany(keys: StructureSource<string | number | bigint> | AnyTypedArray, counts?: StructureSource<number>): this;
        /** The estimated count (an upper bound), or 0 when untracked. */
        count(key: string): number;
        /** count() per key. */
        countMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): Float64Array;
        /** Whether the key holds a counter. */
        has(key: string): boolean;
        /** has() per key: 1 or 0. */
        hasMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): Uint8Array;
        /** The overestimate bound for a tracked key; count - error is a lower bound. */
        error(key: string): number | undefined;
        /** [key, count, error] for every counter, highest count first (ties by key). */
        list(): [string, number, number][];
        /** Parallel Space-Saving merge (Cafaro et al.): keys missing on a full side gain its smallest count as count and error; the top k stay.
         * TypeError unless k is equal, or for the summary itself; the guarantees hold for the combined stream. */
        merge(other: TopK): this;
        /** Drops every counter and the total; k stays. */
        clear(): this;
        /** An independent copy. */
        clone(): TopK;
        /** Same k, total and per-key count and error; false for anything but a TopK. */
        equals(other: unknown): boolean;
        /** Writes counts in list() order from the `start`-th (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The counter capacity. */
        readonly k: number;
        /** The counters in use. */
        readonly size: number;
        /** The total of every count added. */
        readonly total: number;
        /** Native bytes: 56, 36 per counter slot, 32 per index slot, key bytes + 1 per key. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Cuckoo filter (4-slot buckets, 16-bit fingerprints, one-entry stash): membership with deletion; false positives about 8 * load / 65536. */
    class CuckooFilter {
        /** Sized for `capacity` keys (1..2^26) at a 95% load factor. `seed` (integer 0..2^53-1 or bigint < 2^64; default a fresh random seed per instance)
         * keys xxh64 and the eviction order against flooding. No merge: fingerprints of two filters do not combine. Unknown option keys throw TypeError. */
        constructor(capacity: number, options?: { seed?: number | bigint });
        /** Rebuilds a filter from its record (seed included; records written before seeds keep their fixed hash). */
        static deserialize(bytes: SerializedBytes): CuckooFilter;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): CuckooFilter;
        /** Inserts the key; false when the filter is full (the stash is taken; nothing changes). */
        add(key: string): boolean;
        /** False means definitely absent; true means probably present. */
        mayContain(key: string): boolean;
        /** Removes one copy of a key that was added; deleting a never-added key can remove a colliding one. */
        delete(key: string): boolean;
        /** add() per key in order, stopping at the first full insert; returns the number added (a prefix of the keys). */
        addMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): number;
        /** mayContain() per key: 1 or 0. */
        mayContainMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): Uint8Array;
        /** delete() per key; returns the number removed. */
        deleteMany(keys: StructureSource<string | number | bigint> | AnyTypedArray): number;
        /** Empties every slot and the stash; capacity and seed stay. */
        clear(): this;
        /** An independent copy (same seed and eviction state). */
        clone(): CuckooFilter;
        /** Same buckets, seed, slots and stash; false for anything but a CuckooFilter. */
        equals(other: unknown): boolean;
        /** Writes slot fingerprints (0 = empty) from the `start`-th (default 0) into `dest`; returns the count written. */
        copyInto(dest: StructureDrainTarget, start?: number): number;
        /** The number of keys held. */
        readonly size: number;
        /** The slot count. */
        readonly capacity: number;
        /** size / capacity. */
        readonly loadFactor: number;
        /** The hash seed. */
        readonly seed: bigint;
        /** Exact native bytes: 48 plus 2 per slot. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Binary heap keyed by uint32 id: change any id's priority in O(log n) (Dijkstra, schedulers, timers). */
    class IndexedHeap {
        /** A min-heap by default; `max: true` pops the highest priority first. Ties pop the smaller id. `capacity` preallocates. */
        constructor(opts?: { max?: boolean; capacity?: number });
        /** Builds in O(n); a repeated id keeps its last priority. */
        static from(ids: StructureSource<number>, priorities: StructureSource<number>, opts?: { max?: boolean }): IndexedHeap;
        /** Rebuilds a heap from its record. */
        static deserialize(bytes: SerializedBytes): IndexedHeap;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): IndexedHeap;
        /** Inserts `id` or moves it to the new priority. */
        push(id: number, priority: number): this;
        /** push() for every pair (last wins), heapified in O(n + k) when the batch is large; the lists must be the same length. */
        pushMany(ids: ArrayLike<number> | Uint32Array | Int32Array, priorities: ArrayLike<number> | Float64Array): this;
        /** Re-prioritizes ids that are queued (absent ids are skipped); returns how many changed. NaN is a TypeError. */
        updateMany(ids: StructureSource<number>, priorities: StructureSource<number>): number;
        /** Inserts absent ids and lowers (max-heap: raises) queued ones, never worsening; returns how many changed. */
        decreaseKeyMany(ids: StructureSource<number>, priorities: StructureSource<number>): number;
        /** The id's priority, or undefined. */
        priority(id: number): number | undefined;
        /** priority() per id, NaN where absent. */
        priorityMany(ids: StructureSource<number>): Float64Array;
        /** Whether the id is queued. */
        has(id: number): boolean;
        /** 1 where has(id), else 0. */
        hasMany(ids: StructureSource<number>): Uint8Array;
        /** Removes the id; false when it was absent. */
        delete(id: number): boolean;
        /** delete() per id; the count removed. */
        deleteMany(ids: StructureSource<number>): number;
        /** Removes and returns the top id. */
        pop(): number | undefined;
        /** Removes and returns the top [id, priority]. */
        popEntry(): [number, number] | undefined;
        /** Up to `n` top ids in pop order; undefined = all. */
        popMany(n?: number): Uint32Array;
        /** Pops into `ids` (and `priorities`) up to the shorter length; returns the count. */
        drainInto(ids: StructureDrainTarget, priorities?: StructureDrainTarget): number;
        /** Pops every id whose priority is <= limit (>= for a max-heap), at most `max` of them. */
        popUntil(limit: number, max?: number): Uint32Array;
        /** The `k` top ids in pop order without removing them; O(k log k). */
        topN(k: number): Uint32Array;
        /** The top id without removing it. */
        peek(): number | undefined;
        /** The top priority. */
        peekPriority(): number | undefined;
        /** Removes every id. */
        clear(): void;
        /** Frees spare heap and index capacity. */
        shrinkToFit(): this;
        /** A copy. */
        clone(): IndexedHeap;
        /** Same direction and the same id -> priority map. */
        equals(other: unknown): boolean;
        /** Snapshot iterators in internal heap order. */
        keys(): IterableIterator<number>;
        values(): IterableIterator<number>;
        entries(): IterableIterator<[number, number]>;
        [Symbol.iterator](): IterableIterator<[number, number]>;
        /** The queued id count. */
        readonly size: number;
        /** Whether this is a max-heap. */
        readonly isMax: boolean;
        /** Exact native bytes: heap entries plus the id index. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Static k-d tree over finite points (1..64 dims, Euclidean); queries return point indices in input order. */
    class KDTree {
        /** From number[][], or from a flat array / typed array of n*dims coordinates with `dims`. */
        constructor(points: number[][] | ArrayLike<number> | Float64Array | Float32Array, dims?: number);
        /** Rebuilds a tree from its record. */
        static deserialize(bytes: SerializedBytes): KDTree;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): KDTree;
        /** The k nearest points, nearest first (ties by index). */
        knn(query: ArrayLike<number> | Float64Array, k: number): { indices: Int32Array; distances: Float64Array };
        /** The index of the nearest point, or -1 when empty. */
        nearest(query: ArrayLike<number> | Float64Array): number;
        /** knn() for m flat queries in one call; row i of the result is entries i*k..i*k+k-1 (k capped at size). */
        knnMany(queries: ArrayLike<number> | Float64Array, k: number): { indices: Int32Array; distances: Float64Array };
        /** Points within `r` of the query, nearest first. */
        radius(query: ArrayLike<number> | Float64Array, r: number): { indices: Int32Array; distances: Float64Array };
        /** Indices of points inside the closed box [lo, hi] per dimension, ascending. */
        box(lo: ArrayLike<number> | Float64Array, hi: ArrayLike<number> | Float64Array): Int32Array;
        /** The coordinates of point i. */
        point(i: number): Float64Array | undefined;
        /** The point count. */
        readonly size: number;
        /** The dimension count. */
        readonly dims: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** Options of `new BKDTree` / `BKDTree.build`. */
    interface BKDTreeOptions {
        /** Value type (default "f64"). "f64": numbers ordered like Lucene's NumericUtils.doubleToSortableLong: -Infinity < ... < -0 < +0 < ... < +Infinity < NaN, every NaN one key. "i64": signed 64-bit integers given as bigint or integer numbers (BigInt64Array accepted); a value outside the int64 range or a fractional number is a RangeError. "ip": 1-d, IPv4 or IPv6 address strings stored as 16-byte keys in IPv6 order, an IPv4 address as its mapped form ::ffff:a.b.c.d (Lucene InetAddressPoint), so "1.2.3.4" and "::ffff:1.2.3.4" are one key; zone ids (%eth0) are a RangeError. "latlon": 2-d [lat, lon] in degrees as exact float64 (not Lucene's int32 quantization), latitude in [-90, 90] and longitude in [-180, 180], else RangeError. */
        type?: "f64" | "i64" | "ip" | "latlon";
        /** Dimensions per point, 1..4. Defaults to the row length for number[][] rows, else 1. A flat list must be a multiple of dims. */
        dims?: number;
        /** The uint32 document id of each point (default: the point's index). Ids may repeat (multi-valued documents). */
        docIds?: ArrayLike<number> | Uint32Array;
        /** Points per leaf block, 2..65536 (default 512). */
        leafSize?: number;
    }

    /** Immutable block k-d tree over 1..4-dimensional numeric points, IP addresses and lat/lon points (Lucene PointValues / BKD). The build splits on the
     *  widest dimension at the median into a balanced tree of leaves of at most leafSize points; inner split values live
     *  in one flat array. A query classifies each cell against the box: a cell inside the box adds all its doc ids in
     *  bulk with no per-point test, a crossing leaf tests each point, and a cell outside is skipped. Results are
     *  RoaringBitmap sets of doc ids. Bounds are inclusive in the type's key order; a bound with lo > hi on any
     *  dimension matches nothing. Queries run synchronously on the calling thread; `BKDTree.build` runs the build on the
     *  shared io pool and settles on the loop. */
    class BKDTree {
        /** Builds from number[] (1-d), number[][] rows, a flat array / typed array with `dims`, for "i64" a BigInt64Array or (bigint | number)[], for "ip" string[], for "latlon" [lat, lon][] or a flat [lat0, lon0, lat1, ...]. An empty list gives an empty tree. Synchronous: O(n log n) on the calling thread. */
        constructor(values: ArrayLike<number> | ArrayLike<ArrayLike<number>> | Float64Array | Float32Array | BigInt64Array | ArrayLike<bigint | number> | ArrayLike<ArrayLike<bigint | number>>, opts?: BKDTreeOptions);
        /** Same as the constructor, but the inputs are read on the loop and the O(n log n) build runs on the io pool; input errors reject the promise. */
        static build(values: ArrayLike<number> | ArrayLike<ArrayLike<number>> | Float64Array | Float32Array | BigInt64Array | ArrayLike<bigint | number> | ArrayLike<ArrayLike<bigint | number>>, opts?: BKDTreeOptions): Promise<BKDTree>;
        /** Doc ids of points with lo[d] <= p[d] <= hi[d] on every dimension (a box when dims > 1). For dims 1 the bounds may be scalars. For "i64", -Infinity / Infinity bounds mean the int64 extremes. */
        range(lo: number | bigint | ArrayLike<number | bigint>, hi: number | bigint | ArrayLike<number | bigint>): RoaringBitmap;
        /** The number of matching POINTS (not distinct doc ids) of range(lo, hi), without building the bitmap. */
        rangeCount(lo: number | bigint | ArrayLike<number | bigint>, hi: number | bigint | ArrayLike<number | bigint>): number;
        /** ("ip" trees) Doc ids of addresses inside the CIDR prefix, bounds inclusive: an IPv4 prefix a.b.c.d/n is the IPv6 range ::ffff:a.b.c.d/(96+n), so "0.0.0.0/0" matches every IPv4 address and no other IPv6 one, and "::/0" matches everything. Host bits are masked ("1.2.3.7/30" is 1.2.3.4..1.2.3.7). A non-string prefix is a TypeError; a malformed one (no /n, n above 32 or 128, a leading zero, a zone id) is a RangeError. Another tree type is a TypeError. */
        cidr(prefix: string): RoaringBitmap;
        /** ("latlon" trees) Doc ids of points with minLat <= lat <= maxLat and minLon <= lon <= maxLon, all inclusive. minLon > maxLon crosses the antimeridian (lon >= minLon or lon <= maxLon), as in Lucene LatLonPoint.newBoxQuery; minLat > maxLat matches nothing. Out-of-range degrees are a RangeError. */
        box(minLat: number, maxLat: number, minLon: number, maxLon: number): RoaringBitmap;
        /** ("latlon" trees) Doc ids of points within `meters` (finite, >= 0) of (lat, lon) by the haversine formula on a sphere of R = 6371008.7714 m: h = sin((p2-p1)/2)^2 + cos(p1) cos(p2) sin((l2-l1)/2)^2 with angles in radians (deg * PI / 180), d = 2 R asin(sqrt(min(1, h))), match when d <= meters. The formula is exact in float64 as written, so two spellings of one place (a pole at two longitudes, lon 180 and -180) are about 1e-9 m apart and radius 0 matches only the exact coordinates. Cells are pruned by the circle's bounding box (split at the antimeridian, all longitudes when it covers a pole); a cell is taken whole only when its four corners are within the radius and its longitudes lie within 90 degrees of the center, otherwise every point is checked. meters >= PI * R matches every point. */
        distance(lat: number, lon: number, meters: number): RoaringBitmap;
        /** The point count. */
        readonly size: number;
        /** The dimension count. */
        readonly dims: number;
        /** The value type. */
        readonly type: "f64" | "i64" | "ip" | "latlon";
        /** Points per leaf block. */
        readonly leafSize: number;
        /** The tree as a compact type-tagged record (type id 51): the built tree itself (split dims, split values, leaf-ordered keys and doc ids), so deserialize does not rebuild. */
        serialize(): Uint8Array;
        /** Rebuilds a tree from its record (record version 1; records written before "ip" and "latlon" existed load unchanged). The record is validated: header fields, split dims, every point inside its leaf cell and latlon degrees in range, so a forged record is a TypeError or a tree whose answers match a scan of its points. */
        static deserialize(bytes: SerializedBytes): BKDTree;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): BKDTree;
    }

    /** ConsistentHash options; unknown keys inside `cache` are a TypeError. */
    interface ConsistentHashOptions {
        /** Virtual nodes per unit of weight, 1..1000 (RangeError); default 160. */
        replicas?: number;
        /** `jump` (or true): a table on the top bits of the key hash (about 8 points per bucket, 0.5 byte per point); get/getN
         * 1.4x faster at 10K points, 2x at 1M; rebuilt O(points) on the first lookup after a change; off after load. */
        cache?: boolean | { jump?: boolean };
        /** Ring and key hash seed: integer 0..2^53-1 or bigint < 2^64 (RangeError/TypeError); default 0 (same placement in
         * every process and language); kept in records. */
        seed?: number | bigint;
    }

    /** Consistent-hash ring: replica r of node n sits at XXH64(UTF-8 "n#r", seed 0), a key at XXH64(key, 0); the owner is the
     *  first point at or after the key, wrapping (ties by name), so any language with xxHash64 can place keys identically. */
    class ConsistentHash {
        /** An empty ring; option errors are listed on ConsistentHashOptions. With untrusted keys pass a secret `seed`
         * shared by every client, so placement cannot be targeted. */
        constructor(opts?: ConsistentHashOptions);
        /** Rebuilds a ring from its record, seed included (records written before seeds decode with seed 0). */
        static deserialize(bytes: SerializedBytes): ConsistentHash;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): ConsistentHash;
        /** Jump consistent hash (Lamping & Veach 2014) of XXH64(key, 0): a bucket in 0..buckets-1 that moves minimally as buckets grow. */
        static jump(key: string, buckets: number): number;
        /** Adds a node or changes its weight (1..1000, default 1). Only this node's points are hashed and merged into the sorted ring: O(ring) per call, routing identical to a full rebuild; a change whose ring would pass 4,194,304 points throws and leaves the ring as it was. */
        addNode(name: string, weight?: number): this;
        /** Removes a node; false when it was absent. O(ring): its points are filtered out of the sorted ring, nothing is re-hashed. */
        removeNode(name: string): boolean;
        /** Whether the node is on the ring. */
        hasNode(name: string): boolean;
        /** The node owning the key, or undefined when the ring is empty. */
        get(key: string): string | undefined;
        /** Up to n distinct nodes clockwise from the key (replica placement). */
        getN(key: string, n: number): string[];
        /** get() for every key as a node index into nodes() per key, 4294967295 on an empty ring. Keys convert like get(). */
        getMany(keys: StructureSource<string> | AnyTypedArray): Uint32Array;
        /** The node names in insertion order (a weight change keeps the place; removeNode keeps the others' order). */
        nodes(): string[];
        /** Live cursors over node names (entries: [name, weight]) in insertion order (r* reversed): nodes added during
         * iteration are seen, removed ones skipped, none twice; clear() ends them. */
        values(): IterableIterator<string>;
        keys(): IterableIterator<string>;
        entries(): IterableIterator<[string, number]>;
        rvalues(): IterableIterator<string>;
        rkeys(): IterableIterator<string>;
        rentries(): IterableIterator<[string, number]>;
        [Symbol.iterator](): IterableIterator<string>;
        /** Removes every node; replicas, seed and cache stay. */
        clear(): void;
        /** An independent ring with the same nodes, order, seed, replicas and cache setting. */
        clone(): ConsistentHash;
        /** Same replicas, seed and name -> weight set (so the same routing); insertion order is ignored. */
        equals(other: unknown): boolean;
        /** Exact native bytes: nodes, names, ring points (16 each), jump table, index, wrapper. */
        readonly bytes: number;
        /** The node count. */
        readonly size: number;
        /** Virtual nodes per unit of weight. */
        readonly replicas: number;
        /** The ring point count. */
        readonly points: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** BM25 full-text index over uint32 document ids; tokens are runs of letters, digits, `_` and non-ASCII. */
    class InvertedIndex {
        /** BM25 defaults: k1 1.2, b 0.75. Stop words go through the same tokenizer. */
        constructor(opts?: { k1?: number; b?: number; stopWords?: string[] });
        /** Rebuilds an index from its record. */
        static deserialize(bytes: SerializedBytes): InvertedIndex;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): InvertedIndex;
        /** The tokens the index would store for `text` (ASCII lower-cased, at most 128 bytes each). */
        static tokenize(text: string): string[];
        /** Indexes `text` under `id`, replacing an earlier document with that id. */
        add(id: number, text: string): this;
        /** Removes a document; false when it was absent. */
        remove(id: number): boolean;
        /** Whether the document is indexed. */
        has(id: number): boolean;
        /** The document's token count, or undefined. */
        docLength(id: number): number | undefined;
        /** [id, score] best first (ties by id). Defaults: mode "or", limit 10; `prefix` expands the last term. */
        search(query: string, opts?: { mode?: "and" | "or"; limit?: number; prefix?: boolean }): [number, number][];
        /** The number of documents containing the term. */
        docFreq(term: string): number;
        /** [term, docFreq] for indexed terms starting with `prefix`, most frequent first. Defaults: limit 10. */
        suggest(prefix: string, limit?: number): [string, number][];
        /** The document count. */
        readonly size: number;
        /** The number of terms that appear in some document. */
        readonly termCount: number;
        /** The mean document length in tokens. */
        readonly avgLength: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }

    /** String interner: dense uint32 ids in first-seen order (dictionary encoding), strings kept in arena chunks. */
    class Interner {
        /** Creates an empty interner. */
        constructor();
        /** Rebuilds an interner from its record; ids are preserved. */
        static deserialize(bytes: SerializedBytes): Interner;
        /** Reads a file written by save(); see the module notes on FILES for options and errors. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): Interner;
        /** The id for `s`, assigning the next id when new. */
        intern(s: string): number;
        /** The id for `s`, or undefined without assigning one. */
        lookup(s: string): number | undefined;
        /** Whether `s` has an id. */
        has(s: string): boolean;
        /** The string for an id, or undefined. */
        get(id: number): string | undefined;
        /** intern() for every string, in one call. */
        internMany(strings: string[]): Uint32Array;
        /** get() for every id; unknown ids give undefined; a non-integer or negative id is a RangeError. */
        getMany(ids: StructureSource<number> | Uint32Array | Int32Array): (string | undefined)[];
        /** lookup() for every string, -1 when absent; elements convert with ToString (integer typed arrays as decimals). */
        lookupMany(strings: StructureSource<string> | AnyTypedArray): Int32Array;
        /** An interner with intern() applied to each element in order (ToString; a string source is a TypeError). */
        static from(strings: StructureSource<string> | AnyTypedArray): Interner;
        /** Live cursors in id order (r* reversed): values are strings, keys ids, entries [id, string]; ids interned
         * during iteration are seen; clear() ends them. */
        values(): IterableIterator<string>;
        keys(): IterableIterator<number>;
        entries(): IterableIterator<[number, string]>;
        rvalues(): IterableIterator<string>;
        rkeys(): IterableIterator<number>;
        rentries(): IterableIterator<[number, string]>;
        [Symbol.iterator](): IterableIterator<string>;
        /** Removes every string; ids restart at 0. */
        clear(): void;
        /** Drops spare id-table capacity. */
        shrinkToFit(): this;
        /** An independent copy with the same ids. */
        clone(): Interner;
        /** Same strings under the same ids. */
        equals(other: unknown): boolean;
        /** The number of distinct strings. */
        readonly size: number;
        /** Exact native bytes: string arena (chunks 256 B doubling to 64 KiB), id table (16 per slot), index, wrapper. */
        readonly bytes: number;
        /** The contents as a compact type-tagged record. */
        serialize(): Uint8Array;
        /** Writes the structure to `path` atomically; see the module notes on FILES. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
    }
}
