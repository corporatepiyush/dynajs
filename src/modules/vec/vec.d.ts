/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:vec
/** dyna:vec — approximate and exact nearest-neighbour search over f32 vectors (HNSW, Flat and IVF-PQ), with 64-bit ids, removal and id filters. */
declare module "dyna:vec" {
    /** Distance metric. l2 = squared Euclidean distance; cosine = 1 - cos(a, b), computed on vectors scaled to unit length and rounded to f32 when stored; ip = -dot(a, b), so that a smaller distance always ranks first. */
    type VectorMetric = "l2" | "cosine" | "ip";

    /** flat = scan of every vector (exact with f32; sq8/binary: see VectorQuantization). hnsw = graph, approximate.
     *  ivfpq = k-means lists of product-quantized residuals, approximate; add needs train() first. */
    type VectorIndexKind = "hnsw" | "ivfpq" | "flat";

    /**
     * Stored vector format. "f32" stores 32-bit floats and every distance is computed from them.
     *
     * "sq8" stores each component as a signed byte code c in [-127, 127]: c = clamp(floor((x - mid_j) / s + 0.5), -127, 127),
     * where mid_j = (lo_j + hi_j) / 2 for each dimension j and one step s = max_j (hi_j - lo_j) / 254 is shared by all
     * dimensions (s = 0 gives code 0). [lo_j, hi_j] covers the stored components (for cosine, after scaling to unit
     * length): the first add sets it to that batch's per-dimension minimum and maximum. A later add with a component
     * outside the range widens each such dimension to cover the batch, plus 25% of the widened width on every side that
     * grew, and re-encodes every stored vector: from its f32 copy, or with dyna.rerank false from its decoded codes
     * (mid_j + s * c_j), which adds rounding. The query is encoded the same way and clamped to the range. Candidate
     * distances are integer sums over the codes a (query) and b (stored): l2 = s^2 * sum_j (a_j - b_j)^2;
     * dot = sum_j mid_j^2 + s * (sum_j mid_j a_j + sum_j mid_j b_j) + s^2 * sum_j a_j b_j, so ip = -dot and cosine = 1 - dot.
     *
     * "binary" stores one bit per dimension, set when the stored component is greater than 0, packed little-endian into
     * 64-bit words (bits past dims are 0). The candidate distance is the Hamming distance (popcount of the XOR) for
     * every metric, so recall depends on data centred on zero, as embedding models produce; it is lower than sq8.
     *
     * With sq8 or binary, the candidate stage ranks by the candidate distance: the hnsw beam, the flat scan, and the
     * filtered exact fallback. With dyna.rerank true (the default), the candidate pool P = min(max(efSearch, k) * dyna.rerankFactor,
     * size) is widened before reranking: the hnsw beam and the flat scan keep the best P by the candidate distance (for
     * size, tombstones count), and those P are re-scored with the stored f32 copies, and the k nearest by that distance are returned with the
     * same distances an f32 index computes. With dyna.rerank false, no f32 copy is kept and the returned distances are
     * candidate distances (sq8: the formula above; binary: bit counts). The hnsw graph is built with f32 distances when
     * the f32 copy is kept, and otherwise with candidate distances between stored codes.
     *
     * Bytes per vector, before ids and links: f32 4*dims. sq8 adds dims, plus 8 for ip and cosine (the per-vector
     * sum_j mid_j b_j). binary adds 8*ceil(dims/64). With rerank false, only the codes are kept.
     */
    type VectorQuantization = "f32" | "sq8" | "binary";

    /** dyna meta options, on by default; unknown keys throw TypeError. flat takes only efSearch, rerank, rerankFactor (sq8,
     *  binary), else TypeError; ivfpq takes all but heuristic; nlist, nprobe and pqM are ivfpq only (TypeError otherwise). */
    interface VectorIndexMetaOptions {
        /** [1, 65536], default 128; a search's efSearch overrides it. hnsw: beam = max(efSearch, k) (at 64, recall@10 on
         *  clustered cosine data fell to 0.925). Also sizes the rerank pool; ivfpq without rerank: only the filter threshold. */
        efSearch?: number;
        /** Default true: a filter of c ids (absent ones count) with c <= candidate pool or c * 16 <= size scans those ids, not
         *  the hnsw beam or ivfpq lists (exact with f32; codes rank, then rerank). false is for measuring the beam. */
        exactFallback?: boolean;
        /** Default true: neighbours are chosen with the HNSW diversity heuristic; for ip the heuristic compares Euclidean distances between the stored vectors, because -dot is not a metric and the plain rule leaves low-norm vectors with no in-links (unreachable by search and filters). false keeps the closest m (cheaper builds, much lower recall on clustered data). */
        heuristic?: boolean;
        /** Default true; sq8, binary, ivfpq (TypeError with f32 otherwise): keep an f32 copy and re-score candidates with it.
         *  false keeps only codes (sq8 4x smaller, binary 32x, ivfpq pqM + 4 bytes + ids) and returns candidate distances. */
        rerank?: boolean;
        /** [1, 64], only with rerank (else TypeError), saved; default 12 binary, else 1. Pool = max(efSearch, k) (ivfpq:
         *  max(efSearch, 4k)) times it, at most size, not scaled by size: binary 4000x64 recall@10 0.45-0.74 at 1, 0.958+ at 12. */
        rerankFactor?: number;
        /** Seed for the hnsw layer draw and ivfpq training, [0, 2^53-1], default 0: same seed, options and
         *  calls give the same index and results. */
        seed?: number;
        /** ivfpq: inverted lists, [1, 65536], fixed at train(); default from its n rows: max(1, floor(min(4*sqrt(n), n/39))). */
        nlist?: number;
        /** ivfpq: lists probed per query, [1, 65536], default 32, clamped to nlist; saved with the index. */
        nprobe?: number;
        /** ivfpq: sub-quantizers = code bytes per vector, [1, dims] (RangeError otherwise), default ceil(dims/4). */
        pqM?: number;
    }

    /** Unknown keys throw TypeError. m and efConstruction are hnsw only: TypeError with index "flat" or "ivfpq". */
    interface VectorIndexOptions {
        /** Vector length, an integer in [1, 65536]; required. */
        dims: number;
        /** Default "l2". */
        metric?: VectorMetric;
        /** Default "hnsw". */
        index?: VectorIndexKind;
        /** Default "f32". With index "ivfpq" only "f32" (else TypeError): it names the copy that dyna.rerank keeps. */
        quantization?: VectorQuantization;
        /** Links per node on the upper layers, an integer in [2, 256]; layer 0 keeps 2*m. Default 16. */
        m?: number;
        /** Beam width while inserting, an integer in [1, 65536]. Default 200. */
        efConstruction?: number;
        /** dyna-specific meta configuration; see VectorIndexMetaOptions. */
        dyna?: VectorIndexMetaOptions;
    }

    /** Search options; unknown keys throw TypeError. */
    interface VectorSearchOptions {
        /** [1, 65536]: hnsw beam = max(efSearch, k). With rerank (sq8, binary) the beam and flat scan keep max(efSearch, k) *
         *  rerankFactor candidates, without it max(efSearch, k); ivfpq: sizes the rerank pool; a flat f32 index ignores it. */
        efSearch?: number;
        /**
         * Allowed ids. Only ids in the filter are returned; ids in the filter that are not in the index are ignored. The
         * beam still walks through disallowed and removed nodes. See dyna.exactFallback.
         * A RoaringBitmap or BitSet holds uint32, so index ids at or above 2^32 never pass one. For 64-bit ids, pass a
         * BigUint64Array sorted strictly ascending (no duplicates); anything else rejects with RangeError. It is a plain
         * typed array, not a new class, because ids already travel as BigUint64Array, a sorted array tests membership by
         * binary search with no build step, and its length is the cardinality the exact fallback needs. The array is
         * copied when search is called. The BigUint64Array and BitSet forms are dyna-specific extensions.
         */
        filter?: import("dyna:mmapds").RoaringBitmap | import("dyna:mmapds").BitSet | BigUint64Array;
        /** ivfpq only (TypeError otherwise): lists probed by this call, [1, 65536]; more are probed while fewer than k
         *  admitted vectors were seen. */
        nprobe?: number;
    }

    /** Nearest neighbours of one query, nearest first; equal distances (compared in double precision) rank by the smaller id. Length is min(k, matching vectors). */
    interface VectorSearchResult {
        ids: BigUint64Array;
        /** Distances computed in double precision over the stored f32 components, per the metric, then rounded to f32; with sq8 or binary and dyna.rerank false, the candidate distances (see VectorQuantization); ivfpq with rerank false: estimates from the PQ codes (cosine may be slightly below 0). */
        distances: Float32Array;
    }

    /** dyna-specific. Nearest neighbours of many queries, k slots per query in query order. */
    interface VectorBatchResult {
        /** Row q holds slots [q*k, q*k+k); slots past counts[q] hold 18446744073709551615n. */
        ids: BigUint64Array;
        /** Slots past counts[q] hold Infinity. */
        distances: Float32Array;
        /** Number of results found for each query. */
        counts: Uint32Array;
    }

    /**
     * An in-memory vector index of f32 vectors, stored as f32, sq8 or binary codes (see VectorQuantization) or ivfpq product codes, keyed by 64-bit ids, integers in [0, 2^64-2] (2^64-1 is reserved as the
     * padding id); ids arrive as BigUint64Array or Uint32Array and are mapped to dense internal slots. Vectors are
     * Float32Array, dims floats each, copied in; NaN, Infinity, and for cosine a zero vector, are refused.
     *
     * train, add, search, searchBatch and saveOffload return Promises and run one at a time, in call order: a call made while earlier ones
     * are unsettled waits for them (so a search sees every add called before it). A call with no earlier unsettled
     * call and little work runs to completion before it returns its Promise; large ones run off the event loop.
     * Arguments are validated and copied when the method is called, and argument errors reject the returned Promise.
     * remove, has and save are synchronous and throw TypeError while any of them is unsettled; close throws TypeError
     * then too (DynResource). Any use after close throws or rejects with TypeError.
     *
     * remove leaves a tombstone (ivfpq: the next adds reuse tombstoned slots, so add/remove churn does not grow the index): the vector is never returned (with or without a filter, and in the exact fallback)
     * but keeps its memory and stays in the graph as a waypoint. A removed id may be added again; it gets a new slot.
     *
     * save(path, opts?) writes one dyna persist v1 file and VectorIndex.load(path, opts?) reads it back; both are
     * synchronous (saveOffload and loadOffload are their pool forms). File format is dyna persist v1 with atomic rename, fsync and EPERSIST_* Error .code values; load refuses a file of another persist type with EPERSIST_TYPE. The file holds the options, the
     * layer-draw state, each slot's vector (its f32 copy when kept, its sq8 or binary codes, and the sq8 range), id and
     * tombstone flag (the id map is rebuilt from ids and tombstones on load) and, for hnsw, each node's level and links, so a loaded index returns exactly what the saved one returned
     * and later adds build the same graph. The same index state always saves to the same bytes (fixed lineage,
     * generation 1), so save, load, save reproduces the file. incremental is accepted and always writes a full save.
     * mmap: true maps the file privately and uses the stored f32 vectors and ivfpq list codes in place (sq8/binary codes are copied), never modifying the
     * file; an add copies out what it grows. ivfpq load also checks every slot is listed once, centroids and f32 rows within 1e16, codewords within 2e16. Before trusting a file, load checks every size and
     * range, that tombstone flags are 0 or 1 and match the live count, that live ids are unique and not 2^64-1, that
     * every component is finite, that the quantization matches its sections and flags, that the rerank factor is in [1, 64] when an f32 copy is reranked and 0 otherwise, that the sq8 range is finite and
     * ordered and its codes are in [-127, 127], that binary codes set no bit past dims, and for hnsw that the entry point is a top-layer node, that each link list is within
     * its degree bound and that every link targets another existing node on that layer; a failed check throws
     * EPERSIST_CORRUPT.
     */
    class VectorIndex implements DynResource {
        /** @throws {TypeError} opts not an object, dims missing, unknown key, wrong type, or an option the index kind or
         *  quantization does not take (see the option types). @throws {RangeError} an option out of range. */
        constructor(opts: VectorIndexOptions);
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
        /** dyna-specific. Number of vectors (removed ones excluded); while an add is unsettled it holds the size before that add. */
        readonly size: number;
        /** dyna-specific. */
        readonly dims: number;
        /** dyna-specific. */
        readonly metric: VectorMetric;
        /** dyna-specific. */
        readonly index: VectorIndexKind;
        /** dyna-specific. */
        readonly quantization: VectorQuantization;
        /** ivfpq only: trains once on n*dims floats, n >= max(nlist, 256), sampled and copied at the call, off the event loop.
         *  Rejects TypeError (other kind, trained, array type, closed), RangeError (length, too few, bad value), InternalError (interrupted); then retryable. */
        train(vectors: Float32Array): Promise<void>;
        /** dyna-specific. false for an ivfpq index until train() has resolved; true for flat and hnsw. */
        readonly trained: boolean;
        /** Appends in order; rejects RangeError (reserved, repeated or present id, length, non-finite, cosine zero, ivfpq l2/ip |x|>1e16) unchanged;
         *  TypeError: array types, untrained ivfpq. Out of memory or an interrupt keeps the rows inserted so far (ivfpq: all or nothing). */
        add(ids: BigUint64Array | Uint32Array, vectors: Float32Array): Promise<void>;
        /**
         * The k nearest vectors to query, k an integer in [1, 65536]. k above the number of matching vectors returns
         * fewer results; an empty or untrained index returns empty arrays. flat f32 is exact; hnsw is approximate unless the exact
         * fallback applies; sq8, binary and ivfpq are approximate (see VectorQuantization). Rejects with RangeError on a bad k, efSearch or nprobe, an ivfpq l2/ip component above 1e16, a length other than dims, a non-finite (or
         * cosine zero) query, or a BigUint64Array filter that is not strictly ascending; TypeError on a bad filter or options.
         */
        search(query: Float32Array, k: number, opts?: VectorSearchOptions): Promise<VectorSearchResult>;
        /** dyna-specific. search() for each dims-long row of queries in one call; rejects with the errors search() rejects with. */
        searchBatch(queries: Float32Array, k: number, opts?: VectorSearchOptions): Promise<VectorBatchResult>;
        /** Removes the given ids and returns how many were present (an id listed twice counts once). @throws {TypeError} on wrong array type or while a train, add or search is unsettled. */
        remove(ids: BigUint64Array | Uint32Array): number;
        /** dyna-specific. Whether id is in the index (removed ids are not); a number or bigint that is not a valid id returns false. @throws {TypeError} when id is not a number or bigint, or while a train, add or search is unsettled. */
        has(id: number | bigint): boolean;
        /** Writes the index to path; see the class notes. @throws {TypeError} when path is not a dyna:file Path, an option is unknown or not a boolean, the index is closed, or a train, add or search is unsettled (also when an option getter closes it or starts one). @throws {Error} with .code EPERSIST_* when the write fails. */
        save(path: import("dyna:file").Path, opts?: PersistSaveOptions): PersistSaveResult;
        /** save queued behind the pending add/train/search calls and written on the pool; every error rejects (calls: as add). */
        saveOffload(path: import("dyna:file").Path, opts?: PersistSaveOptions): Promise<PersistSaveResult>;
        /** load with the file read and checked on the pool; every error rejects. */
        static loadOffload(path: import("dyna:file").Path, opts?: PersistLoadOptions): Promise<VectorIndex>;
        /** Reads an index written by save; see the class notes. @throws {TypeError} when path is not a dyna:file Path or an option is unknown or not a boolean. @throws {Error} with .code EPERSIST_* when the file is missing, damaged, of another type or fails a check. */
        static load(path: import("dyna:file").Path, opts?: PersistLoadOptions): VectorIndex;
    }

    interface RrfOptions {
        k?: number;
        limit?: number;
        weights?: readonly number[] | null;
    }

    interface RrfResult {
        ids: BigUint64Array;
        scores: Float64Array;
    }

    /** ColBERT/ColPali late-interaction MaxSim: `sum_i max_j dot(q[i], d[j])` using SIMD dot_f32 (0 on empty dims; propagates NaN). */
    function maxSim(q: Float32Array, d: Float32Array, nq: number, nd: number, dim: number): number;
    /** Batched MaxSim against contiguous variable-length documents described by `docLens` (scores stored as float32). */
    function maxSimBatch(q: Float32Array, docs: Float32Array, docLens: Uint32Array, nq: number, dim: number): Float32Array;
    /** Reciprocal Rank Fusion over up to 65536 ranked ID lists (1-based rank, per-list dedup, deterministic ascending ID tie-break; k>0 default 60, weights>=0, limit>=0 where 0 keeps all). */
    function rrf(lists: readonly (readonly (number | bigint)[] | Uint32Array | BigUint64Array)[], opts?: RrfOptions | null): RrfResult;

    interface MuveraOptions {
        /** Independent SimHash repetitions (integer in `1..64`, default `10`). */
        reps?: number;
        /** SimHash bit width (integer in `0..10`, `2^kSim` buckets, default `4`). */
        kSim?: number;
        /** CountSketch projection dimension (integer `0` = identity `dim`, default `0`, else `1..dim`). */
        projDim?: number;
        /** Deterministic seed (integer in `[0, 2^53 - 1]`, default `0`; per-CPU-tier SimHash determinism). */
        seed?: number;
        /** `true` sums per bucket (query encoding); `false` averages per bucket (document encoding, default). */
        isQuery?: boolean;
        /** Document only (silently ignored when `isQuery: true`): fill empty buckets with the mean of the nearest non-empty bucket by Hamming distance, lowest-index tie-break (default `false`). */
        fillEmpty?: boolean;
    }

    /** MUVERA Fixed Dimensional Encoding (NeurIPS 2024): compresses multi-vector `[nVecs, dim]` (`nVecs` in `0..2^31-1`, `dim` in `1..65536`) into a single `Float32Array` of length `reps * 2^kSim * (projDim || dim) <= 65536`, scaled by `1 / sqrt(reps)` so `dot(Q, D)` approximates `maxSim(Q, D)`. Empty `nVecs = 0` returns zeros; non-finite input or `float32` output overflow throws `RangeError`. */
    function muveraEncode(vecs: Float32Array, nVecs: number, dim: number, opts?: MuveraOptions | null): Float32Array;
}
