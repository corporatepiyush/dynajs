/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:mmapds
/** dyna:mmapds — Per-instance partitioned meta-file + mmap data structures (64 KiB–64 MiB data / 16 KiB–16 MiB meta partitions, CRC32C, zero-copy async offload).
 *  No internal WAL: for disk crash durability enable filesystem-level WAL/journaling/CoW (APFS, ZFS, Btrfs, ext4/XFS) and call persist({ full: true }). CRC32C detects damage, not forgery. */
declare module "dyna:mmapds" {
    import type { Path } from "dyna:file";

    export const MIN_PARTITION_SIZE: number;
    export const MAX_PARTITION_SIZE: number;
    export const DEFAULT_PARTITION_SIZE: number;
    export const MIN_META_PARTITION_SIZE: number;
    export const MAX_META_PARTITION_SIZE: number;
    export const DEFAULT_META_PARTITION_SIZE: number;
    export const SLAB_SIZE: number;

    export interface MmapDSOptions {
        path?: Path;
        partitionSize?: number;
        metaPartitionSize?: number;
        maxResidentBytes?: number;
        preload?: boolean;
    }

    export interface MmapOpenOptions extends Omit<MmapDSOptions, "path"> {
        path: Path;
        readOnly?: boolean;
    }

    export interface SeededMmapDSOptions extends MmapDSOptions {
        seed?: number | bigint;
    }

    export interface PersistOptions {
        /** When true, issues a full device flush barrier (F_FULLFSYNC on macOS / fsync+dir on Linux); default false lets the OS flush. */
        full?: boolean;
    }

    export interface ScanOptions {
        after?: number;
        limit?: number;
    }

    export interface ScanPage<T> {
        items: [number, T][];
        nextCursor: number | undefined;
        done: boolean;
    }

    export interface BitScanPage {
        items: number[];
        nextCursor: number | undefined;
        done: boolean;
    }

    export interface U32ScanPage {
        items: Uint32Array;
        nextCursor: number | undefined;
        done: boolean;
    }

    export interface F64ScanPage {
        items: Float64Array;
        nextCursor: number | undefined;
        done: boolean;
    }

    export interface MmapStats {
        partitionSize: number;
        metaPartitionSize: number;
        maxResidentBytes: number;
        partCount: number;
        metaPartCount: number;
        liveParts: number;
        dirtyParts: number;
        slabCount: number;
        mappedSlabs: number;
        mappedBytes: number;
        residentBytes: number;
        diskBytes: number;
        bgHints: number;
        persistCount: number;
        isDisk: boolean;
        readOnly: boolean;
        usingMmap: boolean;
    }

    export type SegOp = "sum" | "min" | "max";

    export class BTree<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<V = unknown>(options: MmapOpenOptions): BTree<V>;

        readonly size: number;
        readonly closed: boolean;

        get(key: number): V | undefined;
        has(key: number): boolean;
        set(key: number, value: V): this;
        delete(key: number): boolean;
        clear(): void;
        first(): [number, V] | undefined;
        last(): [number, V] | undefined;
        rank(key: number): number;
        at(index: number): [number, V] | undefined;

        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<ScanPage<V>>;
        getMany(keys: readonly number[]): Promise<(V | undefined)[]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface BloomFilterOptions extends SeededMmapDSOptions {
        bits: number;
        hashes?: number;
    }

    export class BloomFilter {
        constructor(options: BloomFilterOptions);
        static open(options: MmapOpenOptions): BloomFilter;

        readonly bits: number;
        readonly hashes: number;
        readonly setBits: number;
        readonly seed: bigint;
        readonly closed: boolean;

        add(key: string): this;
        mayContain(key: string): boolean;
        addMany(keys: readonly (string | number | bigint)[]): Promise<void>;
        mayContainMany(keys: readonly (string | number | bigint)[]): Promise<Uint8Array>;
        merge(other: BloomFilter): Promise<void>;
        clear(): this;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface CountMinSketchOptions extends SeededMmapDSOptions {
        width: number;
        depth?: number;
    }

    export class CountMinSketch {
        constructor(options: CountMinSketchOptions);
        static open(options: MmapOpenOptions): CountMinSketch;

        readonly width: number;
        readonly depth: number;
        readonly totalCount: number;
        readonly seed: bigint;
        readonly closed: boolean;

        add(key: string, n?: number): this;
        count(key: string): number;
        addMany(keys: readonly (string | number | bigint)[], counts?: readonly number[] | Float64Array): Promise<void>;
        countMany(keys: readonly (string | number | bigint)[]): Promise<Float64Array>;
        merge(other: CountMinSketch): Promise<void>;
        clear(): this;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface HyperLogLogOptions extends SeededMmapDSOptions {
        precision?: number;
    }

    export class HyperLogLog {
        constructor(options?: HyperLogLogOptions);
        static open(options: MmapOpenOptions): HyperLogLog;

        readonly precision: number;
        readonly registers: number;
        readonly seed: bigint;
        readonly closed: boolean;

        add(key: string): this;
        addMany(keys: readonly (string | number | bigint)[]): Promise<void>;
        count(): number;
        merge(other: HyperLogLog): Promise<void>;
        clear(): this;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface CuckooFilterOptions extends SeededMmapDSOptions {
        capacity: number;
    }

    export class CuckooFilter {
        constructor(options: CuckooFilterOptions);
        static open(options: MmapOpenOptions): CuckooFilter;

        readonly size: number;
        readonly capacity: number;
        readonly loadFactor: number;
        readonly seed: bigint;
        readonly closed: boolean;

        add(key: string): boolean;
        mayContain(key: string): boolean;
        delete(key: string): boolean;
        addMany(keys: readonly (string | number | bigint)[]): Promise<number>;
        mayContainMany(keys: readonly (string | number | bigint)[]): Promise<Uint8Array>;
        deleteMany(keys: readonly (string | number | bigint)[]): Promise<number>;
        clear(): this;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface BitSetOptions extends MmapDSOptions {
        size?: number;
    }

    export class BitSet {
        constructor(options?: BitSetOptions);
        static open(options: MmapOpenOptions): BitSet;

        readonly count: number;
        readonly size: number;
        readonly closed: boolean;

        set(i: number): this;
        clear(i: number): this;
        clearAll(): void;
        flip(i: number): this;
        get(i: number): boolean;
        nextSet(from: number): number;
        toArray(): number[];

        setMany(indices: readonly number[] | Uint32Array | Int32Array): Promise<void>;
        clearMany(indices: readonly number[] | Uint32Array | Int32Array): Promise<void>;
        getMany(indices: readonly number[] | Uint32Array | Int32Array): Promise<Uint8Array>;
        and(other: BitSet): Promise<void>;
        or(other: BitSet): Promise<void>;
        xor(other: BitSet): Promise<void>;
        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<BitScanPage>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface FenwickOptions extends MmapDSOptions {
        size?: number;
        values?: readonly number[] | Float64Array;
    }

    export interface FenwickFromOptions extends MmapDSOptions {
        values: readonly number[] | Float64Array;
    }

    export class Fenwick {
        constructor(options: FenwickOptions);
        static from(options: FenwickFromOptions): Fenwick;
        static open(options: MmapOpenOptions): Fenwick;

        readonly size: number;
        readonly closed: boolean;

        update(i: number, delta: number): this;
        get(i: number): number;
        prefixSum(i: number): number;
        rangeQuery(lo: number, hi: number): number;
        lowerBound(sum: number): number;
        upperBound(sum: number): number;
        clear(): void;

        updateMany(indices: readonly number[] | Uint32Array | Int32Array, deltas: readonly number[] | Float64Array): Promise<void>;
        prefixSumMany(indices: readonly number[] | Uint32Array | Int32Array): Promise<Float64Array>;
        rangeQueryMany(lo: readonly number[] | Uint32Array | Int32Array, hi: readonly number[] | Uint32Array | Int32Array): Promise<Float64Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface SegTreeOptions extends MmapDSOptions {
        size?: number;
        values?: readonly number[] | Float64Array;
        op?: SegOp;
    }

    export interface SegTreeFromOptions extends MmapDSOptions {
        values: readonly number[] | Float64Array;
        op?: SegOp;
    }

    export class SegTree {
        constructor(options: SegTreeOptions);
        static from(options: SegTreeFromOptions): SegTree;
        static open(options: MmapOpenOptions): SegTree;

        readonly size: number;
        readonly op: SegOp;
        readonly closed: boolean;

        update(i: number, value: number): this;
        get(i: number): number;
        rangeQuery(lo: number, hi: number): number;
        clear(): void;

        updateMany(indices: readonly number[] | Uint32Array | Int32Array, values: readonly number[] | Float64Array): Promise<void>;
        rangeQueryMany(lo: readonly number[] | Uint32Array | Int32Array, hi: readonly number[] | Uint32Array | Int32Array): Promise<Float64Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface UnionFindOptions extends MmapDSOptions {
        size?: number;
    }

    export class UnionFind {
        constructor(options?: UnionFindOptions);
        static open(options: MmapOpenOptions): UnionFind;

        readonly count: number;
        readonly size: number;
        readonly closed: boolean;

        find(x: number): number;
        union(x: number, y: number): boolean;
        connected(x: number, y: number): boolean;
        setSize(x: number): number;
        clear(): void;

        unionMany(xs: readonly number[] | Uint32Array | Int32Array, ys: readonly number[] | Uint32Array | Int32Array): Promise<number>;
        connectedMany(xs: readonly number[] | Uint32Array | Int32Array, ys: readonly number[] | Uint32Array | Int32Array): Promise<Uint8Array>;
        findMany(xs: readonly number[] | Uint32Array | Int32Array): Promise<Uint32Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface CSRGraphOptions extends MmapDSOptions {
        nodes: number;
        edges: [number, number, number?][];
        directed?: boolean;
    }

    export class CSRGraph {
        constructor(options: CSRGraphOptions);
        static open(options: MmapOpenOptions): CSRGraph;

        readonly nodes: number;
        readonly edgeCount: number;
        readonly closed: boolean;

        degree(v: number): number;
        neighbors(v: number): Uint32Array;
        weights(v: number): Float64Array;

        bfs(src: number): Promise<Int32Array>;
        dijkstra(src: number): Promise<{ dist: Float64Array; prev: Int32Array }>;
        pagerank(options?: { damping?: number; iterations?: number; tolerance?: number }): Promise<Float64Array>;
        components(): Promise<{ count: number; labels: Uint32Array }>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface KDTreeOptions extends MmapDSOptions {
        points: number[][] | Float64Array | Float32Array | readonly number[];
        dims?: number;
    }

    export class KDTree {
        constructor(options: KDTreeOptions);
        static open(options: MmapOpenOptions): KDTree;

        readonly size: number;
        readonly dims: number;
        readonly closed: boolean;

        nearest(query: readonly number[] | Float64Array): number;
        point(i: number): Float64Array | undefined;

        knn(query: readonly number[] | Float64Array, k: number): Promise<{ indices: Int32Array; distances: Float64Array }>;
        knnMany(queries: readonly number[] | Float64Array, k: number): Promise<{ indices: Int32Array; distances: Float64Array }>;
        radius(query: readonly number[] | Float64Array, r: number): Promise<{ indices: Int32Array; distances: Float64Array }>;
        box(lo: readonly number[] | Float64Array, hi: readonly number[] | Float64Array): Promise<Int32Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface BKDTreeOptions extends MmapDSOptions {
        values:
            | readonly number[]
            | readonly (readonly number[])[]
            | Float64Array
            | Float32Array
            | BigInt64Array
            | readonly (bigint | number)[]
            | readonly (readonly (bigint | number)[])[]
            | readonly string[];
        type?: "f64" | "i64" | "ip" | "latlon";
        dims?: number;
        docIds?: readonly number[] | Uint32Array;
        leafSize?: number;
    }

    export class BKDTree {
        constructor(options: BKDTreeOptions);
        static open(options: MmapOpenOptions): BKDTree;

        readonly size: number;
        readonly dims: number;
        readonly type: "f64" | "i64" | "ip" | "latlon";
        readonly leafSize: number;
        readonly closed: boolean;

        range(lo: number | bigint | string | readonly (number | bigint | string)[], hi: number | bigint | string | readonly (number | bigint | string)[]): Promise<Uint32Array>;
        rangeCount(lo: number | bigint | string | readonly (number | bigint | string)[], hi: number | bigint | string | readonly (number | bigint | string)[]): Promise<number>;
        cidr(prefix: string): Promise<Uint32Array>;
        box(minLat: number, maxLat: number, minLon: number, maxLon: number): Promise<Uint32Array>;
        distance(lat: number, lon: number, meters: number): Promise<Uint32Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface SuffixArrayOptions extends MmapDSOptions {
        text: string | Uint8Array;
        cache?: boolean;
    }

    export class SuffixArray {
        constructor(options: SuffixArrayOptions);
        static open(options: MmapOpenOptions): SuffixArray;

        readonly length: number;
        readonly closed: boolean;

        count(pattern: string | Uint8Array): number;
        longestRepeat(): { start: number; length: number } | undefined;

        array(): Promise<Uint32Array>;
        lcp(): Promise<Uint32Array>;
        find(pattern: string | Uint8Array): Promise<Uint32Array>;
        countMany(patterns: readonly (string | Uint8Array)[]): Promise<Uint32Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface RStarTreeOptions extends MmapDSOptions {
        dims?: number;
    }

    export class RStarTree {
        constructor(options?: RStarTreeOptions);
        static open(options: MmapOpenOptions): RStarTree;

        readonly size: number;
        readonly height: number;
        readonly dims: number;
        readonly closed: boolean;

        insert(lo: readonly number[], hi: readonly number[], id: number): this;
        remove(lo: readonly number[], hi: readonly number[], id: number): boolean;

        search(lo: readonly number[], hi: readonly number[]): Promise<Float64Array>;
        nearest(point: readonly number[], k?: number): Promise<{ id: number; distance: number }[]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface RangeScanPage {
        items: [number, number][];
        nextCursor: number | undefined;
        done: boolean;
    }

    export class RangeSet {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): RangeSet;

        readonly size: number;
        readonly measure: number;
        readonly closed: boolean;

        add(lo: number, hi: number): this;
        remove(lo: number, hi: number): this;
        contains(x: number): boolean;
        encloses(lo: number, hi: number): boolean;
        intersects(lo: number, hi: number): boolean;
        clear(): void;

        ranges(): Promise<[number, number][]>;
        complement(lo: number, hi: number): Promise<[number, number][]>;
        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<RangeScanPage>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface TDigestOptions extends MmapDSOptions {
        compression?: number;
    }

    export class TDigest {
        constructor(options?: TDigestOptions);
        static open(options: MmapOpenOptions): TDigest;

        readonly count: number;
        readonly min: number | undefined;
        readonly max: number | undefined;
        readonly mean: number | undefined;
        readonly centroids: number;
        readonly compression: number;
        readonly closed: boolean;

        add(x: number, weight?: number): this;
        quantile(q: number): number;
        cdf(x: number): number;
        merge(other: TDigest): this;
        clear(): this;

        addMany(values: readonly number[] | Float64Array, weights?: readonly number[] | Float64Array): Promise<void>;
        quantiles(qs: readonly number[] | Float64Array): Promise<Float64Array>;
        cdfs(xs: readonly number[] | Float64Array): Promise<Float64Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class RoaringBitmap {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): RoaringBitmap;

        readonly size: number;
        readonly closed: boolean;

        add(x: number): this;
        tryAdd(x: number): boolean;
        delete(x: number): boolean;
        has(x: number): boolean;
        addRange(lo: number, hi: number): this;
        removeRange(lo: number, hi: number): this;
        rangeCardinality(lo: number, hi: number): number;
        rank(x: number): number;
        select(i: number): number | undefined;
        min(): number | undefined;
        max(): number | undefined;
        clear(): void;
        isEmpty(): boolean;

        and(other: RoaringBitmap): this;
        or(other: RoaringBitmap): this;
        xor(other: RoaringBitmap): this;
        andNot(other: RoaringBitmap): this;
        andCardinality(other: RoaringBitmap): number;
        orCardinality(other: RoaringBitmap): number;
        xorCardinality(other: RoaringBitmap): number;
        andNotCardinality(other: RoaringBitmap): number;
        intersects(other: RoaringBitmap): boolean;
        isSubsetOf(other: RoaringBitmap): boolean;
        jaccard(other: RoaringBitmap): number;

        addMany(values: readonly number[] | Uint32Array | Int32Array): Promise<void>;
        removeMany(values: readonly number[] | Uint32Array | Int32Array): Promise<number>;
        hasMany(values: readonly number[] | Uint32Array | Int32Array): Promise<Uint8Array>;
        toArray(): Promise<Uint32Array>;
        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<U32ScanPage>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Interner {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): Interner;

        readonly size: number;
        readonly closed: boolean;

        intern(s: string): number;
        lookup(s: string): number | undefined;
        has(s: string): boolean;
        get(id: number): string | undefined;
        clear(): void;

        internMany(strings: readonly string[]): Promise<Uint32Array>;
        lookupMany(strings: readonly string[]): Promise<Int32Array>;
        getMany(ids: readonly number[] | Uint32Array | Int32Array): Promise<(string | undefined)[]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Trie {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): Trie;

        readonly size: number;
        readonly closed: boolean;

        insert(key: string): this;
        has(key: string): boolean;
        delete(key: string): boolean;
        hasPrefix(prefix: string): boolean;
        longestPrefix(str: string): string;
        clear(): void;

        keysWithPrefix(prefix?: string): Promise<string[]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface PatriciaTrieOptions extends MmapDSOptions {
        keys?: "string" | "bytes";
    }

    export class PatriciaTrie<V = unknown> {
        constructor(options?: PatriciaTrieOptions);
        static open<V = unknown>(options: MmapOpenOptions): PatriciaTrie<V>;

        readonly size: number;
        readonly closed: boolean;

        set(key: string | Uint8Array, value: V): this;
        get(key: string | Uint8Array): V | undefined;
        has(key: string | Uint8Array): boolean;
        delete(key: string | Uint8Array): boolean;
        longestPrefix(key: string | Uint8Array): [string | Uint8Array, V] | undefined;
        addCIDR(cidr: string, value: V): this;
        matchIP(ip: string): V | undefined;
        deleteCIDR(cidr: string): boolean;

        withPrefix(prefix?: string | Uint8Array): Promise<[string | Uint8Array, V][]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface XArrayScanPage<V> {
        items: [number | bigint, V][];
        nextCursor: number | bigint | undefined;
        done: boolean;
    }

    export class XArray<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<V = unknown>(options: MmapOpenOptions): XArray<V>;

        readonly size: number;
        readonly closed: boolean;

        set(i: number | bigint, v: V): this;
        get(i: number | bigint): V | undefined;
        has(i: number | bigint): boolean;
        delete(i: number | bigint): boolean;
        mark(i: number | bigint, mark: number, on?: boolean): boolean;
        isMarked(i: number | bigint, mark: number): boolean;
        next(from?: number | bigint, max?: number | bigint): [number | bigint, V] | undefined;
        nextMarked(mark: number, from?: number | bigint, max?: number | bigint): [number | bigint, V] | undefined;
        eraseRange(from: number | bigint, max: number | bigint): number;
        clear(): void;

        findMarked(mark: number, from?: number | bigint, max?: number | bigint, limit?: number): Promise<Float64Array>;
        scan(from?: number | bigint, max?: number | bigint, options?: { after?: number | bigint; limit?: number }): Promise<XArrayScanPage<V>>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface InvertedIndexOptions extends MmapDSOptions {
        k1?: number;
        b?: number;
        stopWords?: readonly string[];
    }

    export class InvertedIndex {
        constructor(options?: InvertedIndexOptions);
        static open(options: MmapOpenOptions): InvertedIndex;
        static tokenize(text: string): string[];

        readonly size: number;
        readonly termCount: number;
        readonly avgLength: number;
        readonly closed: boolean;

        add(id: number, text: string): this;
        remove(id: number): boolean;
        has(id: number): boolean;
        docLength(id: number): number | undefined;
        docFreq(term: string): number;

        search(query: string, opts?: { mode?: "and" | "or"; limit?: number; prefix?: boolean }): Promise<[number, number][]>;
        suggest(prefix: string, limit?: number): Promise<[string, number][]>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface GraphOptions extends MmapDSOptions {
        directed?: boolean;
        weighted?: boolean;
    }

    export class Graph {
        constructor(options?: GraphOptions);
        static open(options: MmapOpenOptions): Graph;

        readonly nodeCount: number;
        readonly edgeCount: number;
        readonly closed: boolean;

        addNode(): number;
        addEdge(u: number, v: number, w?: number, type?: number): this;
        hasEdge(u: number, v: number): boolean;
        neighbors(u: number): Uint32Array;
        exportCSR(): { offsets: Int32Array; edges: Int32Array; weights?: Float64Array; types?: Uint8Array; directed: boolean };

        bfs(src: number, opts?: { types?: number }): Promise<Int32Array>;
        dfs(src: number, opts?: { types?: number }): Promise<Int32Array>;
        shortestPathTree(src: number): Promise<{ dist: Float64Array; pred: Int32Array }>;
        shortestPath(src: number, dst: number, opts?: { types?: number }): Promise<{ dist: number; path: Int32Array }>;
        topologicalSort(): Promise<Int32Array>;
        stronglyConnectedComponents(): Promise<{ count: number; labels: Int32Array }>;
        weaklyConnectedComponents(): Promise<{ count: number; labels: Int32Array }>;
        pageRank(opts?: { damping?: number; tolerance?: number; maxIterations?: number }): Promise<Float64Array>;
        louvain(opts?: { resolution?: number; threshold?: number; seed?: number }): Promise<{ communities: Int32Array; count: number; modularity: number; levels: number }>;
        coreNumbers(): Promise<Int32Array>;
        triangles(): Promise<{ total: number; perVertex: Float64Array }>;
        maxFlow(source: number, sink: number): Promise<{ value: number; flows: Float64Array; sourceSide: Uint8Array }>;
        bridges(): Promise<Int32Array>;
        articulationPoints(): Promise<Int32Array>;
        dominators(entry: number): Promise<Int32Array>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export type LRUKey = string | number | bigint;

    export interface LRUOptions extends MmapDSOptions {
        capacity: number;
        ttlMs?: number;
        maxSize?: number;
        allowStale?: boolean;
        updateAgeOnGet?: boolean;
    }

    export class LRU<V = unknown> {
        constructor(options: LRUOptions);
        static open<T = unknown>(options: MmapOpenOptions): LRU<T>;

        readonly size: number;
        readonly capacity: number;
        readonly calculatedSize: number;
        readonly maxSize: number;
        readonly cacheStats: { hits: number; misses: number; evictions: number; expired: number; size: number; capacity: number };
        readonly closed: boolean;

        get(key: LRUKey): V | undefined;
        peek(key: LRUKey): V | undefined;
        put(key: LRUKey, value: V): this;
        set(key: LRUKey, value: V, opts?: { ttl?: number; size?: number }): this;
        setWithTTL(key: LRUKey, value: V, ms: number): this;
        getRemainingTTL(key: LRUKey): number;
        has(key: LRUKey): boolean;
        delete(key: LRUKey): boolean;
        purgeExpired(): number;
        clear(): void;
        entries(): [LRUKey, V][];
        rentries(): [LRUKey, V][];
        keys(): LRUKey[];
        values(): V[];

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        storeStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Multiset {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): Multiset;

        readonly size: number;
        readonly totalSize: number;
        readonly closed: boolean;

        add(key: string, n?: number): number;
        remove(key: string, n?: number): number;
        count(key: string): number;
        has(key: string): boolean;
        setCount(key: string, count: number): this;
        delete(key: string): boolean;
        clear(): void;
        elementSet(): string[];
        entrySet(): [string, number][];

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Multimap<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): Multimap<T>;

        readonly size: number;
        readonly keyCount: number;
        readonly closed: boolean;

        put(key: string, value: V): this;
        get(key: string): V[];
        count(key: string): number;
        delete(key: string): number;
        removeAt(key: string, index: number): V | undefined;
        keys(): string[];
        entries(): [string, V][];

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class BiMap {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): BiMap;

        readonly size: number;
        readonly closed: boolean;

        set(key: string, value: string): this;
        forceSet(key: string, value: string): this;
        get(key: string): string | undefined;
        keyOf(value: string): string | undefined;
        has(key: string): boolean;
        hasValue(value: string): boolean;
        delete(key: string): boolean;
        deleteValue(value: string): boolean;
        entries(): [string, string][];
        inverseEntries(): [string, string][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Table<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): Table<T>;

        readonly size: number;
        readonly closed: boolean;

        put(row: string, col: string, value: V): this;
        get(row: string, col: string): V | undefined;
        has(row: string, col: string): boolean;
        delete(row: string, col: string): boolean;
        row(r: string): [string, V][];
        column(c: string): [string, V][];
        cells(): [string, string, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface ConsistentHashOptions extends SeededMmapDSOptions {
        replicas?: number;
    }

    export class ConsistentHash {
        constructor(options?: ConsistentHashOptions);
        static open(options: MmapOpenOptions): ConsistentHash;
        static jump(key: string, buckets: number): number;

        readonly size: number;
        readonly replicas: number;
        readonly points: number;
        readonly closed: boolean;

        addNode(name: string, weight?: number): this;
        removeNode(name: string): boolean;
        hasNode(name: string): boolean;
        get(key: string): string | undefined;
        getN(key: string, n: number): string[];
        getMany(keys: readonly string[]): Promise<Uint32Array>;
        nodes(): string[];
        entries(): [string, number][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface TopKOptions extends MmapDSOptions {
        k: number;
    }

    export class TopK {
        constructor(options: TopKOptions);
        static open(options: MmapOpenOptions): TopK;

        readonly k: number;
        readonly size: number;
        readonly total: number;
        readonly closed: boolean;

        add(key: string, n?: number): string | undefined;
        addMany(keys: readonly string[], counts?: readonly number[] | Float64Array): Promise<void>;
        count(key: string): number;
        countMany(keys: readonly string[]): Promise<Float64Array>;
        has(key: string): boolean;
        hasMany(keys: readonly string[]): Promise<Uint8Array>;
        error(key: string): number | undefined;
        list(): [string, number, number][];
        merge(other: TopK): this;
        clear(): this;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface CapacityMmapOptions extends MmapDSOptions {
        capacity?: number;
    }

    export class Deque<V = unknown> {
        constructor(options?: CapacityMmapOptions);
        static open<T = unknown>(options: MmapOpenOptions): Deque<T>;

        readonly length: number;
        readonly size: number;
        readonly closed: boolean;

        pushBack(v: V): number;
        pushFront(v: V): number;
        pushBackMany(src: Iterable<V>): number;
        pushFrontMany(src: Iterable<V>): number;
        popFront(): V | undefined;
        popBack(): V | undefined;
        shiftMany(n?: number): V[];
        popMany(n?: number): V[];
        peekMany(start?: number, count?: number): V[];
        peekFront(): V | undefined;
        peekBack(): V | undefined;
        get(i: number): V | undefined;
        rotate(k?: number): this;
        toArray(): V[];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface RingBufferOptions extends MmapDSOptions {
        capacity: number;
    }

    export class RingBuffer<V = unknown> {
        constructor(options: RingBufferOptions);
        static open<T = unknown>(options: MmapOpenOptions): RingBuffer<T>;

        readonly length: number;
        readonly size: number;
        readonly capacity: number;
        readonly full: boolean;
        readonly closed: boolean;

        push(v: V): number;
        pushMany(src: Iterable<V>): number;
        shift(): V | undefined;
        pop(): V | undefined;
        shiftMany(n?: number): V[];
        popMany(n?: number): V[];
        peekMany(start?: number, count?: number): V[];
        get(i: number): V | undefined;
        rotate(k?: number): this;
        toArray(): V[];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class List<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): List<T>;

        readonly length: number;
        readonly size: number;
        readonly closed: boolean;

        pushFront(v: V): number;
        pushBack(v: V): number;
        pushFrontMany(src: Iterable<V>): number;
        pushBackMany(src: Iterable<V>): number;
        popFront(): V | undefined;
        popBack(): V | undefined;
        popFrontMany(n?: number): V[];
        popBackMany(n?: number): V[];
        front(): V | undefined;
        back(): V | undefined;
        reverse(): this;
        toArray(): V[];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class Heap<V = number> {
        constructor(options?: CapacityMmapOptions);
        static open<T = number>(options: MmapOpenOptions): Heap<T>;

        readonly size: number;
        readonly length: number;
        readonly closed: boolean;

        push(v: V): number;
        pushMany(src: readonly V[] | Float64Array | Float32Array | Int32Array | Uint32Array): Promise<number>;
        pop(): V | undefined;
        popMany(n?: number): V[];
        peek(): V | undefined;
        pushPop(v: V): V;
        replace(v: V): V | undefined;
        topN(k: number): Promise<V[]>;
        toSortedArray(reverse?: boolean): Promise<V[]>;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class MinMaxHeap<V = number> {
        constructor(options?: CapacityMmapOptions);
        static open<T = number>(options: MmapOpenOptions): MinMaxHeap<T>;

        readonly size: number;
        readonly closed: boolean;

        push(priority: number, value?: V): this;
        pushMany(priorities: readonly number[] | Float64Array, values?: readonly V[]): Promise<number>;
        popMin(): V | undefined;
        popMax(): V | undefined;
        popMinMany(n?: number): V[];
        popMaxMany(n?: number): V[];
        peekMin(): V | undefined;
        peekMax(): V | undefined;
        peekMinPriority(): number | undefined;
        peekMaxPriority(): number | undefined;
        toSortedArray(reverse?: boolean): Promise<V[]>;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface IndexedHeapOptions extends CapacityMmapOptions {
        max?: boolean;
    }

    export class IndexedHeap {
        constructor(options?: IndexedHeapOptions);
        static open(options: MmapOpenOptions): IndexedHeap;

        readonly size: number;
        readonly isMax: boolean;
        readonly closed: boolean;

        push(id: number, priority: number): this;
        pushMany(ids: readonly number[] | Uint32Array | Int32Array, priorities: readonly number[] | Float64Array): Promise<void>;
        updateMany(ids: readonly number[] | Uint32Array | Int32Array, priorities: readonly number[] | Float64Array): Promise<number>;
        decreaseKeyMany(ids: readonly number[] | Uint32Array | Int32Array, priorities: readonly number[] | Float64Array): Promise<number>;
        priority(id: number): number | undefined;
        priorityMany(ids: readonly number[] | Uint32Array | Int32Array): Promise<Float64Array>;
        has(id: number): boolean;
        hasMany(ids: readonly number[] | Uint32Array | Int32Array): Promise<Uint8Array>;
        delete(id: number): boolean;
        deleteMany(ids: readonly number[] | Uint32Array | Int32Array): Promise<number>;
        pop(): number | undefined;
        popEntry(): [number, number] | undefined;
        popMany(n?: number): Uint32Array;
        popUntil(limit: number, max?: number): Uint32Array;
        topN(k: number): Promise<Uint32Array>;
        peek(): number | undefined;
        peekPriority(): number | undefined;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class SortedSet {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): SortedSet;

        readonly size: number;
        readonly closed: boolean;

        add(x: number): this;
        has(x: number): boolean;
        delete(x: number): boolean;
        first(): number | undefined;
        last(): number | undefined;
        floor(x: number): number | undefined;
        ceil(x: number): number | undefined;
        rank(x: number): number;
        at(i: number): number | undefined;
        rangeQuery(lo: number, hi: number): number[];
        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<F64ScanPage>;
        toArray(): number[];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class SortedMap<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): SortedMap<T>;

        readonly size: number;
        readonly closed: boolean;

        set(k: number, v: V): this;
        get(k: number): V | undefined;
        has(k: number): boolean;
        delete(k: number): boolean;
        firstKey(): number | undefined;
        lastKey(): number | undefined;
        floorKey(k: number): number | undefined;
        ceilKey(k: number): number | undefined;
        rangeQuery(lo: number, hi: number): [number, V][];
        keys(): number[];
        scan(lo?: number, hi?: number, options?: ScanOptions): Promise<ScanPage<V>>;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface OrderedTreeOptions extends MmapDSOptions {
        keys?: "number" | "string";
    }

    export class RBTree<K extends number | string = number, V = unknown> {
        constructor(options?: OrderedTreeOptions);
        static open<K extends number | string = number, T = unknown>(options: MmapOpenOptions): RBTree<K, T>;

        readonly size: number;
        readonly closed: boolean;

        set(k: K, v: V): this;
        get(k: K): V | undefined;
        has(k: K): boolean;
        delete(k: K): boolean;
        firstKey(): K | undefined;
        lastKey(): K | undefined;
        floorKey(k: K): K | undefined;
        ceilKey(k: K): K | undefined;
        keys(): K[];
        values(): V[];
        entries(): [K, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class WBTree<K extends number | string = number, V = unknown> {
        constructor(options?: OrderedTreeOptions);
        static open<K extends number | string = number, T = unknown>(options: MmapOpenOptions): WBTree<K, T>;

        readonly size: number;
        readonly closed: boolean;

        set(k: K, v: V): this;
        get(k: K): V | undefined;
        has(k: K): boolean;
        delete(k: K): boolean;
        firstKey(): K | undefined;
        lastKey(): K | undefined;
        floorKey(k: K): K | undefined;
        ceilKey(k: K): K | undefined;
        rank(k: K): number;
        at(i: number): [K, V] | undefined;
        keys(): K[];
        values(): V[];
        entries(): [K, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class SkipList<K extends number | string = number, V = unknown> {
        constructor(options?: OrderedTreeOptions);
        static open<K extends number | string = number, T = unknown>(options: MmapOpenOptions): SkipList<K, T>;

        readonly size: number;
        readonly closed: boolean;

        set(k: K, v: V): this;
        get(k: K): V | undefined;
        has(k: K): boolean;
        delete(k: K): boolean;
        firstKey(): K | undefined;
        lastKey(): K | undefined;
        floorKey(k: K): K | undefined;
        ceilKey(k: K): K | undefined;
        rank(k: K): number;
        at(i: number): [K, V] | undefined;
        keys(): K[];
        values(): V[];
        entries(): [K, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class OrderedMap<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): OrderedMap<T>;

        readonly size: number;
        readonly closed: boolean;

        set(key: string, value: V): this;
        get(key: string): V | undefined;
        has(key: string): boolean;
        delete(key: string): boolean;
        firstKey(): string | undefined;
        lastKey(): string | undefined;
        floorKey(key: string): string | undefined;
        ceilKey(key: string): string | undefined;
        lowerKey(key: string): string | undefined;
        higherKey(key: string): string | undefined;
        rank(key: string): number;
        at(index: number): [string, V] | undefined;
        rangeQuery(lo: string, hi: string, opts?: { limit?: number; reverse?: boolean }): [string, V][];
        prefix(prefix: string, opts?: { limit?: number }): [string, V][];
        deleteRange(lo: string, hi: string): number;
        keys(): string[];
        values(): V[];
        entries(): [string, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class RangeMap<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): RangeMap<T>;

        readonly size: number;
        readonly closed: boolean;

        put(lo: number, hi: number, value: V): this;
        get(x: number): V | undefined;
        remove(lo: number, hi: number): this;
        entries(): [number, number, V][];
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class IntervalTree<V = unknown> {
        constructor(options?: MmapDSOptions);
        static open<T = unknown>(options: MmapOpenOptions): IntervalTree<T>;

        readonly size: number;
        readonly closed: boolean;

        insert(lo: number, hi: number, value: V): this;
        overlapping(lo: number, hi: number): Promise<[number, number, V][]>;
        at(x: number): Promise<[number, number, V][]>;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export class ZSet {
        constructor(options?: MmapDSOptions);
        static open(options: MmapOpenOptions): ZSet;

        readonly size: number;
        readonly closed: boolean;

        add(member: string, score: number): boolean;
        incrBy(member: string, delta: number): number;
        score(member: string): number | undefined;
        has(member: string): boolean;
        delete(member: string): boolean;
        rank(member: string): number | undefined;
        revRank(member: string): number | undefined;
        at(index: number): [string, number] | undefined;
        range(start: number, stop: number, opts?: { reverse?: boolean }): [string, number][];
        entries(): [string, number][];
        rangeByScore(min: number, max: number, opts?: { offset?: number; limit?: number; reverse?: boolean }): [string, number][];
        countByScore(min: number, max: number): number;
        removeRangeByScore(min: number, max: number): number;
        removeRangeByRank(start: number, stop: number): number;
        popMin(): [string, number] | undefined;
        popMax(): [string, number] | undefined;
        clear(): void;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        stats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }

    export interface SyntaxTreeColumns {
        parent: Uint32Array;
        kind: Uint16Array;
        role?: Uint8Array;
        order?: Uint32Array;
        tok?: Uint32Array;
        tokEnd?: Uint32Array;
        value?: Uint32Array;
    }

    export interface SyntaxTreeOptions extends MmapDSOptions {
        columns: SyntaxTreeColumns;
        kinds: string[];
        roles?: string[];
    }

    export interface SyntaxTreeFindSpec {
        kind?: number | string | (number | string)[];
        role?: number | string | (number | string)[];
        value?: number;
        minDepth?: number;
        maxDepth?: number;
        notUnderKind?: number | string | (number | string)[];
        limit?: number;
    }

    export class SyntaxTree {
        constructor(options: SyntaxTreeOptions);
        static fromParents(options: SyntaxTreeOptions): SyntaxTree;
        static open(options: MmapOpenOptions): SyntaxTree;

        readonly size: number;
        readonly roots: number;
        readonly kinds: string[];
        readonly roles: string[];
        readonly closed: boolean;

        kind(i: number): number;
        kindName(i: number): string;
        parent(i: number): number;
        end(i: number): number;
        depth(i: number): number;
        role(i: number): number | undefined;
        value(i: number): number | undefined;
        orig(i: number): number;
        span(i: number): [number, number] | undefined;
        column(name: "kind"): Uint16Array;
        column(name: "role"): Uint8Array | undefined;
        column(name: "parent" | "end" | "depth" | "orig"): Uint32Array;
        column(name: "tok" | "tokEnd" | "value"): Uint32Array | undefined;
        children(i?: number): Uint32Array;
        ofKind(kind: number | string, root?: number): Uint32Array;
        ancestorOfKind(i: number, kind: number | string): number;
        isAncestor(a: number, b: number): boolean;
        childrenOfKind(i: number, kind: number | string): Uint32Array;
        childByRole(i: number, role: number | string): number;
        nearestAncestorAny(i: number, kinds: (number | string)[]): number;

        findInSubtree(root: number, spec: SyntaxTreeFindSpec): Promise<Uint32Array>;
        subtreesJoin(outerKind: number | string, innerKind: number | string, opts?: { directOnly?: boolean; limit?: number }): Promise<Uint32Array>;
        equals(other: unknown): Promise<boolean>;
        clone(options?: MmapDSOptions): Promise<SyntaxTree>;

        persist(options?: PersistOptions): Promise<void>;
        verify(): Promise<boolean>;
        evictCold(): Promise<void>;
        compact(): Promise<void>;
        mmapStats(): MmapStats;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
    }
}
