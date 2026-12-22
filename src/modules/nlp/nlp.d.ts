/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:nlp
/** dyna:nlp — tiktoken BPE (cl100k_base, o200k_base), HuggingFace tokenizer.json (WordPiece, Unigram, BPE), UAX #15 normalization, minHash, minHash LSH and simHash, all over Unicode 17.0.0 (graphemes 18).
 *  Vocabularies are read from files and never embedded; all parsing, normalization and encoding run in C. */
declare module "dyna:nlp" {
    /** Which OpenAI split regex and special-token defaults a tokenizer uses. */
    type TokenizerPattern = "cl100k_base" | "o200k_base";

    /** "all", or special-token texts of this tokenizer; any other string throws RangeError. */
    type SpecialSelection = "all" | readonly string[];

    interface TokenizerOptions {
        /** Default "cl100k_base". */
        pattern?: TokenizerPattern;
        /** Text to id; at most 4096, text 1..65535 bytes, ids integers in [0, 2^24) that are not a vocabulary rank; duplicates throw RangeError. */
        special?: Record<string, number>;
    }

    interface EncodeOptions {
        /** Special tokens encoded as their single id; default none, so their text is encoded as ordinary text unless disallowed. */
        allowedSpecial?: SpecialSelection;
        /** Special tokens that throw RangeError when present (this wins over allowedSpecial); default "all" minus allowedSpecial, as tiktoken. */
        disallowedSpecial?: SpecialSelection;
    }

    /** UAX #15 NFC/NFD/NFKC/NFKD: a string gives a string (lone surrogates pass through, an unchanged string is returned as is); a byte view must be valid UTF-8 (RangeError) and gives a Uint8Array.
     *  Runs on the calling thread: about 2 GB/s on mostly ASCII prose, 600 MB/s on text that changes. */
    function unicodeNormalize(text: string, form: "NFC" | "NFD" | "NFKC" | "NFKD"): string;
    function unicodeNormalize(text: ByteSource | string, form: "NFC" | "NFD" | "NFKC" | "NFKD"): Uint8Array;

    /** Options of a Tokenizer made by fromJSON; every key is validated (unknown keys throw TypeError). */
    interface JsonEncodeOptions {
        /** Default true: the post-processor's special tokens (CLS/SEP, BOS/EOS) are added. */
        addSpecialTokens?: boolean;
        /** Truncate to this many ids including specials (below their count only specials remain), 1..2^24 (RangeError); default the file's.
         *  Pairs follow the file's strategy as tokenizers does: LongestFirst gives the odd id to the longer sequence, to the second on a tie. */
        maxLength?: number;
        /** Which end truncation drops, also for the file's max_length; default the file's direction (right). */
        truncateSide?: "left" | "right";
        /** Pad to this many ids (1..2^24) with the file's pad id (0 without a padding section); default the file's Fixed padding. */
        padTo?: number;
        /** Which end padding fills, also for the file's Fixed length; default the file's direction (right). */
        padSide?: "left" | "right";
        /** "longest" (encodeBatch only) replaces a Fixed padding and pads rows to the longest with the file's pad id (TypeError without a padding section).
         *  false: no padding, on any method (TypeError with padTo). */
        padding?: "longest" | false;
        /** false ignores the file's truncation section (TypeError with maxLength). */
        truncation?: false;
        /** encode, count, encodeFull, encodeInto: the second sequence, laid out by the post-processor's pair template (TypeError when the file has none); truncated by the file's strategy. */
        pair?: TokenizerText;
    }

    /** encodeFull result; offsets are [start, end) pairs in UTF-16 units of a string input (bytes of a byte input), (0, 0) for added specials and padding; typeIds are the template's type_id per token. */
    interface EncodedText {
        ids: Uint32Array;
        offsets: Uint32Array;
        specialMask: Uint8Array;
        attentionMask: Uint8Array;
        typeIds: Uint8Array;
    }

    /** A string is encoded as UTF-8 with a lone surrogate as U+FFFD (as tiktoken); bytes must be valid UTF-8 (RangeError with the offset). At most 1 GiB; SharedArrayBuffer text and ids are copied first. */
    type TokenizerText = ByteSource | string;

    /** One row of encodeBatchFull: a text, or a JS array of exactly two texts (any other length: TypeError). */
    type BatchInput = TokenizerText | readonly [TokenizerText, TokenizerText];

    /** encodeBatchFull options; unknown keys throw TypeError. maxLength, truncateSide, truncation, padSide, addSpecialTokens are as in JsonEncodeOptions. */
    interface BatchOptions {
        addSpecialTokens?: boolean;
        maxLength?: number;
        truncateSide?: "left" | "right";
        truncation?: false;
        /** Minimum row width, 1..2^24 (RangeError); longer rows widen the matrix. Default: the file's Fixed length. */
        padTo?: number;
        padSide?: "left" | "right";
        /** Pad to the longest row (or padTo) and ignore the file's Fixed length; the matrix is always padded. */
        padding?: "longest";
        /** Also return offsets and specialMask. */
        offsets?: boolean;
    }

    /** rows x length row-major matrices; pads hold the file's pad id and type (0 without a padding section), attentionMask 0, specialMask 1. */
    interface EncodedBatch {
        rows: number;
        length: number;
        ids: Uint32Array;
        attentionMask: Uint8Array;
        typeIds: Uint8Array;
        /** Unpadded ids per row, specials included. */
        lengths: Uint32Array;
        /** With offsets: true, 2 per slot (UTF-16 units of a string, bytes of a Uint8Array; 0,0 on the template's specials and on pads). */
        offsets?: Uint32Array;
        specialMask?: Uint8Array;
    }

    /** Shingles hashed for minHash and simHash, "features v1": NFKC and simple lowercase; words of letters, numbers, marks and _, each CJK ideograph and symbol (So) alone.
     *  "char": code points of those with one space between; unknown keys TypeError, size or seed out of range RangeError. */
    interface FeatureOptions {
        /** Default "word". */
        feature?: "word" | "char";
        /** Words or code points per shingle, 1..16, default 2; a text with fewer gives one shingle of all of them. */
        size?: number;
        /** Default 0: an integer in [0, 2^53) or any bigint (taken mod 2^64); only equal feature options and seed are comparable. */
        seed?: number | bigint;
    }

    interface MinHashOptions extends FeatureOptions {
        /** Signature length, 16..4096, default 128. */
        numHashes?: number;
    }

    /** minHash v1 signature (Fast Similarity Sketching, arXiv 1704.04370): numHashes 32-bit slots; a text with no features gives all 0xFFFFFFFF.
     *  Bytes must be valid UTF-8 (RangeError). Calling thread, 230 to 330 MB/s on ASCII prose from 4 KiB (word, 128); an interrupt stops it. */
    function minHash(text: TokenizerText, options?: MinHashOptions): Uint32Array;
    /** texts.length x numHashes row-major; at most 2^24 texts and 2^28 slots (RangeError). Every element is read first; runs on up to --io-threads cpus while the caller waits. */
    function minHashBatch(texts: readonly TokenizerText[], options?: MinHashOptions): Uint32Array;
    /** minHashBatch off the calling thread: texts are read and byte views copied before it returns; every error rejects. */
    function minHashBatchOffload(texts: readonly TokenizerText[], options?: MinHashOptions): Promise<Uint32Array>;
    /** minHash of a set of caller hashes (repeats and order do not matter); no hashes gives all 0xFFFFFFFF. Calling thread, 2 to 3 ns per hash from 4096 hashes (128 slots). */
    function minHashOfHashes(hashes: BigUint64Array, options?: { seed?: number | bigint; numHashes?: number }): Uint32Array;
    /** Estimated Jaccard similarity: equal non-empty slots / length; NaN for two empty signatures (or length 0). Different lengths: RangeError. */
    function minHashJaccard(a: Uint32Array, b: Uint32Array): number;

    interface MinHashLSHOptions {
        /** Slots per signature, 16..4096, default 128: the numHashes the stored minHash signatures were made with. */
        numHashes?: number;
        /** Jaccard similarity in (0, 1), default 0.8; bands and rows are chosen for it (least false-positive plus false-negative area). */
        threshold?: number;
        /** Instead of threshold, with rows (TypeError if one is missing or threshold is given too); bands * rows <= numHashes (RangeError). */
        bands?: number;
        /** Slots per band. */
        rows?: number;
        /** Seeds the band hash, default 0, as FeatureOptions.seed. The hash is not cryptographic: chosen signatures can collide (long chains, false candidates). */
        seed?: number | bigint;
    }

    /** Banded LSH over minHash signatures: a stored one of Jaccard J is a candidate with probability about 1-(1-J^rows)^bands (default 9x13: 0.08 at 0.7, 0.4 at 0.8, 0.92 at 0.9; sets under numHashes: up to 0.05 lower).
     *  Candidates are unverified (check minHashJaccard), bands match by 64-bit hash (v1, frozen); about 220 to 320 B per signature at the defaults. */
    class MinHashLSH implements DynResource {
        constructor(options?: MinHashLSHOptions);
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
        readonly numHashes: number;
        readonly bands: number;
        readonly rows: number;
        /** Signatures stored. */
        readonly size: number;
        /** id: integer in [0, 2^53) or bigint below 2^64 - 1; signature: numHashes slots. RangeError: id invalid or present, wrong length,
         *  all slots 0xFFFFFFFF (no features), over 2^26 stored; an id that is not a number or bigint is a TypeError. */
        add(id: number | bigint, signature: Uint32Array): void;
        /** All or none: signatures holds ids.length rows (as minHashBatch returns). Errors as add; an interrupt adds nothing. */
        addMany(ids: BigUint64Array | Uint32Array, signatures: Uint32Array): void;
        /** Ids sharing a band with signature, ascending and distinct; none for an all-0xFFFFFFFF signature. RangeError over 2^28 candidates. */
        query(signature: Uint32Array): BigUint64Array;
        /** Row i of signatures (at most 2^24 rows) has ids.subarray(offsets[i], offsets[i + 1]); RangeError over 2^28 ids in all; an interrupt stops it. */
        queryMany(signatures: Uint32Array): { offsets: Uint32Array; ids: BigUint64Array };
        /** false for an absent or invalid id; TypeError unless a number or bigint. */
        has(id: number | bigint): boolean;
        /** As has; true if it was stored. Its memory returns once removed entries outnumber stored ones (and exceed 64). */
        remove(id: number | bigint): boolean;
        /** Writes the ids and band keys as one dyna persist v1 file; fsync defaults to true. Failures throw with a code, as VectorIndex.save. */
        save(path: import("dyna:file").Path, opts?: { fsync?: boolean }): { path: import("dyna:file").Path; bytes: number };
        /** save with the copy taken now and the write off the calling thread; every error rejects. */
        saveOffload(path: import("dyna:file").Path, opts?: { fsync?: boolean }): Promise<{ path: import("dyna:file").Path; bytes: number }>;
        /** A saved index. The file is hostile input: EPERSIST_* codes for damage or forgery; verify (default true) checks checksums; an interrupt stops it. */
        static load(path: import("dyna:file").Path, opts?: { verify?: boolean }): MinHashLSH;
        /** load off the calling thread; every error rejects. */
        static loadOffload(path: import("dyna:file").Path, opts?: { verify?: boolean }): Promise<MinHashLSH>;
    }

    /** Charikar simHash of the shingles (repeats count) as an unsigned 64-bit bigint: similar texts differ in few bits; no features gives 0n. Bytes must be valid UTF-8 (RangeError). Calling thread. */
    function simHash(text: TokenizerText, options?: FeatureOptions): bigint;
    /** simHash of each text; limits and threads as minHashBatch. */
    function simHashBatch(texts: readonly TokenizerText[], options?: FeatureOptions): BigUint64Array;
    function simHashBatchOffload(texts: readonly TokenizerText[], options?: FeatureOptions): Promise<BigUint64Array>;
    /** simHash of caller hashes: bit b is 1 when the weights of hashes with it exceed the others' (default weight 1, ties 0). RangeError unless weights.length equals hashes.length. */
    function simHashOfHashes(hashes: BigUint64Array, weights?: Int32Array): bigint;

    /** An immutable vocabulary plus a lazily built encoder; methods run on the calling thread, the Offload ones on the shared cpu pool.
     *  close() frees the vocabulary now; calls in flight keep their own reference. */
    class Tokenizer implements DynResource {
        private constructor();
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;

        /** source: a file path or the bytes of .tiktoken text (base64 token, space, rank per line; at most 64 MiB, all 256 single bytes present).
         *  SyntaxError for a malformed line; RangeError for ids >= 2^24, id space over 2n + 4096, tokens over 65535 bytes and duplicates. */
        static fromTiktoken(source: string | ByteSource, options?: TokenizerOptions): Tokenizer;

        /** The named OpenAI encoding with its special tokens (cl100k_base: endoftext 100257, fim_prefix/middle/suffix 100258-100260, endofprompt 100276;
         *  o200k_base: endoftext 199999, endofprompt 200018). options.vocab (path or bytes) is required and must be the published file: any other sha256 throws RangeError. */
        static encoding(name: TokenizerPattern, options: { vocab: string | ByteSource }): Tokenizer;

        /** fromTiktoken off the calling thread: options are read and bytes copied before it returns, the file read and parse run on the pool; every error rejects. */
        static fromTiktokenOffload(source: string | ByteSource, options?: TokenizerOptions): Promise<Tokenizer>;

        /** encoding off the calling thread, as fromTiktokenOffload (the sha256 check included). */
        static encodingOffload(name: TokenizerPattern, options: { vocab: string | ByteSource }): Promise<Tokenizer>;

        /** tokenizer.json (path or bytes, at most 128 MiB): WordPiece, Unigram or BPE; the normalizers, pre-tokenizers, post-processors and decoders of the common files (ByteLevel, Precompiled, Split, Digits, Replace, Strip, Prepend, Metaspace, templates).
         *  Unsupported part or BPE dropout: TypeError naming it; malformed JSON SyntaxError; a limit (depth 64, 2^25 JSON nodes, 2^24 trie nodes) RangeError. */
        static fromJSON(source: string | ByteSource): Tokenizer;

        /** fromJSON with the file read, parsed and the vocabulary built on the shared cpu pool (about 100 ms for a 250k-piece Unigram vocabulary of 8.5 MB); every error rejects. */
        static fromJSONOffload(source: string | ByteSource): Promise<Tokenizer>;

        /** "bpe" for tiktoken vocabularies; "wordpiece" or "unigram" for fromJSON. */
        readonly model: "bpe" | "wordpiece" | "unigram";

        /** Largest id + 1 over ranks and special tokens. */
        readonly vocabSize: number;
        /** null for fromJSON tokenizers. */
        readonly pattern: TokenizerPattern | null;
        /** A fresh text-to-id object on every read (fromJSON: the added tokens). */
        readonly specialTokens: Record<string, number>;

        /** Ids of text as tiktoken's encode. TypeError for a wrong type, RangeError for invalid UTF-8 or a disallowed special; no partial result.
         *  Faster than encodeOffload below about 16 KiB (fromJSON: about 4 KiB, 60 MB/s); one tiktoken pre-token of n bytes needs about 40 n bytes of scratch. */
        encode(text: TokenizerText, options?: EncodeOptions): Uint32Array;
        encode(text: TokenizerText, options?: JsonEncodeOptions): Uint32Array;

        /** fromJSON only (TypeError otherwise): encode with offsets and masks; a composed character reports the union of its sources, a decomposed one each source. */
        encodeFull(text: TokenizerText, options?: JsonEncodeOptions): EncodedText;

        /** encode into out, stopping before the first piece (or special) whose ids do not fit; read is UTF-16 units of a string, bytes otherwise.
         *  Resume with the rest of the text; read and written 0 mean the next piece needs a larger out. */
        encodeInto(out: Uint32Array, text: TokenizerText, options?: EncodeOptions): { read: number; written: number };
        /** fromJSON: all ids or RangeError naming the size needed (a subword split is not resumable); read is the whole text. */
        encodeInto(out: Uint32Array, text: TokenizerText, options?: JsonEncodeOptions): { read: number; written: number };

        /** encode(text).length without the result array (fromJSON: see the next overload); a pure-ASCII string needs no copy at all. */
        count(text: TokenizerText, options?: EncodeOptions): number;
        /** fromJSON: ids before the file's padding and truncation; only an explicit padTo or maxLength applies. */
        count(text: TokenizerText, options?: JsonEncodeOptions): number;

        /** fromJSON only (TypeError otherwise): rows as encodeFull in padded matrices, encoded on up to --io-threads cpus while the caller waits; rows x length <= 2^28, rows <= 2^24
         *  (RangeError). The lowest row that fails fails the call (truncation and pair-template errors name its index); an interrupt stops it between rows. */
        encodeBatchFull(inputs: readonly BatchInput[], options?: BatchOptions): EncodedBatch;

        /** encodeBatchFull off the calling thread: inputs are read and byte views copied before it returns; every error rejects (bad UTF-8 after type errors).
         *  A script that ends with it in flight (uncaught throw, --timeout-ms) cancels it between rows; one row is never interrupted. */
        encodeBatchFullOffload(inputs: readonly BatchInput[], options?: BatchOptions): Promise<EncodedBatch>;

        /** encode of each text in order (a file with BatchLongest padding pads to the longest); all read before the first is encoded; at most 2^24 texts.
         *  An interrupt stops it between texts. */
        encodeBatch(texts: readonly TokenizerText[], options?: EncodeOptions): Uint32Array[];
        encodeBatch(texts: readonly TokenizerText[], options?: JsonEncodeOptions): Uint32Array[];

        /** encode on the shared cpu pool: the text is copied first and every error rejects. Hand-off about 10 us; encode wins below ~16 KiB, and
         *  from ~64 KiB with several jobs overlapped each costs less than encode (one alone beats it only from ~4 MiB, but frees the thread). */
        encodeOffload(text: TokenizerText, options?: EncodeOptions): Promise<Uint32Array>;
        encodeOffload(text: TokenizerText, options?: JsonEncodeOptions): Promise<Uint32Array>;

        /** encodeBatch as one pool job; every error rejects. A script that ends with it in flight cancels it between texts, one text is never interrupted. */
        encodeBatchOffload(texts: readonly TokenizerText[], options?: EncodeOptions): Promise<Uint32Array[]>;
        encodeBatchOffload(texts: readonly TokenizerText[], options?: JsonEncodeOptions): Promise<Uint32Array[]>;

        /** The text of ids (specials give their text); partial UTF-8 becomes U+FFFD. ids: Uint32Array or integers in [0, 2^24) (fromJSON: [0, 2^32)), at most 2^28;
         *  RangeError for an id outside the vocabulary or more than 1 GiB of output. */
        decode(ids: Uint32Array | readonly number[], options?: { skipSpecialTokens?: boolean }): string;

        /** The raw bytes behind decode(ids). */
        decodeBytes(ids: Uint32Array | readonly number[], options?: { skipSpecialTokens?: boolean }): Uint8Array;
    }
}
