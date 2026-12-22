/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:nn
/** dyna:nn — tensors, matrix products, memory-mapped safetensors files, a BERT encoder and cross-encoder on the fastest kernel the CPU supports (NEON, dotprod, AVX2, AVX-512). Everything heavy runs off the event loop.
 * An interrupt or shutdown stops matmul, quantize, embed, score and create at the next block (matmulInto leaves out partly written); dequantize runs to its end. */
declare module "dyna:nn" {
    /** Element storage; q8_0 (34 bytes) and q4_0 (18 bytes) hold 32 values per block with an f16 scale as in ggml. i8 is storage only. */
    type TensorDType = "f32" | "f16" | "bf16" | "i8" | "q8_0" | "q4_0";

    /** Options of matmul. */
    interface MatmulOptions {
        /** Treat a as stored [K, M]; a quantized b needs false. Default false. */
        transA?: boolean;
        /** Treat b as stored [N, K] (weights as [out, in]). Default true; a quantized b needs true. */
        transB?: boolean;
        /** Scale of the product. Default 1. */
        alpha?: number;
        /** Worker threads, an integer in [1, 256] capped at the usable cores. Default all; products under about 4 MFLOP use one. */
        threads?: number;
    }

    /** Options of matmulInto: those of matmul plus beta. */
    interface MatmulIntoOptions extends MatmulOptions {
        /** Scale of the old out. Default 0, which never reads out (NaN in out does not propagate). */
        beta?: number;
    }

    /** An n-dimensional tensor (rank 0 to 8, at most 4 GiB) in 64-byte aligned native memory that never aliases a JS buffer.
     * Reading a tensor an in-flight call writes, or close() on one an in-flight call uses, throws TypeError. */
    class Tensor implements DynResource {
        /** Zero-filled tensor; the last dimension of a block dtype is a multiple of 32. @throws {TypeError} on a bad shape or dtype type. @throws {RangeError} on a dimension outside [0, 2^31), too many elements or a bad block dimension. */
        constructor(shape: number[], dtype?: TensorDType);
        /** Copies numbers (Array or any typed array but BigInt64Array, BigUint64Array and Uint8ClampedArray) via f32 into dtype (default f32); shape defaults to [values.length]. @throws {RangeError} on a shape that does not hold the values, or a quantized value that is NaN, Infinity or beyond the f16 scale (|x| >= 8.32e6 for q8_0, 524160 for q4_0). */
        static from(values: ArrayLike<number> | ArrayBufferView, shape?: number[], dtype?: TensorDType): Tensor;
        /** Copies raw little-endian storage. @throws {RangeError} when bytes.length is not the storage size of shape and dtype. */
        static fromBytes(bytes: Uint8Array, shape: number[], dtype: TensorDType): Tensor;
        /** Copies a non-shared `dyna:mathx` `NDArray` (including strided/transposed/negative-stride views) into native aligned Tensor memory. Defaults to lossless dtype (`f32`/`f16`/`bf16`/`i8`), else `f32` (may lose precision for `float64`/`int32`). Normalizes non-0/1 `bool` bytes to `0`/`1`. @throws {TypeError} on non-`NDArray`, `SharedArrayBuffer`-backed, detached, or bad-type dtype inputs. @throws {RangeError} on invalid dtype name, rank > 8, or invalid quantized shape/values. */
        static fromNDArray(nd: import("dyna:mathx").NDArray, dtype?: TensorDType): Tensor;
        readonly dtype: TensorDType;
        /** A fresh array on each read. */
        readonly shape: number[];
        /** Element count. */
        readonly size: number;
        /** Storage size in bytes. */
        readonly byteLength: number;
        /** Copy as f32; f16, bf16 and i8 widen, q8_0 and q4_0 dequantize. */
        toFloat32Array(): Float32Array;
        /** Copy of the raw storage. */
        toBytes(): Uint8Array;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** a [M, K] times b ([N, K], or [K, N] with transB false) as a new f32 [M, N] tensor; a is f32, f16 or bf16, b adds q8_0 and q4_0 (then a is f32).
     * Rejects, never throws: TypeError on a non-Tensor, bad dtype or busy input; RangeError on rank != 2, mismatched K or NaN/Infinity activations under a quantized b. */
    function matmul(a: Tensor, b: Tensor, opts?: MatmulOptions): Promise<Tensor>;
    /** out = alpha * a b + beta * out for an f32 [M, N] out, resolving to out; rejects like matmul, and when out is a, b or in use by another call. */
    function matmulInto(out: Tensor, a: Tensor, b: Tensor, opts?: MatmulIntoOptions): Promise<Tensor>;
    /** New tensor in "q8_0" (ties to even, scale max/127) or "q4_0" (round half up, scale signed max/-8) from an f32, f16 or bf16 tensor. Rejects with RangeError on NaN, Infinity or a scale beyond f16; a scale below f16 flushes the block to zeros. */
    function quantize(t: Tensor, format: "q8_0" | "q4_0"): Promise<Tensor>;
    /** New f32 tensor of the same shape from any dtype. */
    function dequantize(t: Tensor): Promise<Tensor>;
    /** Kernel tier in use: "scalar", "neon", "neon+dotprod", "avx2", "avx2+vnni" or "avx512". */
    function kernel(): string;

    /** A read-only view of one tensor of a loaded file. */
    interface SafeTensorInfo {
        /** Safetensors spelling: "F32", "F16", "BF16", "I8", "U8", "I64", ... */
        dtype: string;
        shape: number[];
        byteLength: number;
    }

    /** A memory-mapped .safetensors file; tensors from get() and tensors() are read-only, alias the mapping (copied if misaligned) and outlive close(). */
    class SafeTensors implements DynResource {
        private constructor();
        /** Tensor names in file-offset order. */
        readonly names: string[];
        /** The __metadata__ string map (null prototype). */
        readonly metadata: Record<string, string>;
        /** File size in bytes. */
        readonly byteLength: number;
        has(name: string): boolean;
        /** undefined when the name is absent. */
        info(name: string): SafeTensorInfo | undefined;
        /** Aliasing Tensor of an f32, f16, bf16 or i8 tensor. @throws {RangeError} when absent or above 4 GiB. @throws {TypeError} for other dtypes (use info()). */
        get(name: string): Tensor;
        /** Every tensor get() can represent, by name (a null-prototype object). */
        tensors(): Record<string, Tensor>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Maps and fully validates a safetensors file off the event loop: 100 MB header cap, no unknown keys, duplicate names, NUL, holes or overlaps; the file must not be truncated while loaded.
     * copy: true reads it into aligned memory instead. Rejects with SyntaxError (invalid file), InternalError (cannot open) or TypeError (bad arguments). */
    function loadSafetensors(path: string, opts?: { copy?: boolean }): Promise<SafeTensors>;

    /** The Hugging Face BERT config.json fields the encoder reads; other keys are ignored. */
    interface BertConfig {
        hidden_size: number;
        num_hidden_layers: number;
        num_attention_heads: number;
        intermediate_size: number;
        vocab_size: number;
        max_position_embeddings: number;
        /** "roberta", "xlm-roberta" and "camembert" reject with RangeError: their positions start at pad_token_id + 1. */
        model_type?: string;
        /** Default 2. */
        type_vocab_size?: number;
        /** Default 1e-12. */
        layer_norm_eps?: number;
        /** "gelu" (erf, default) or "gelu_new" | "gelu_pytorch_tanh" | "gelu_fast" (tanh). */
        hidden_act?: string;
        /** Only "absolute" (default, as is null); any other value rejects with RangeError. */
        position_embedding_type?: string;
        /** CrossEncoder only: 1 to 4096, must equal the classifier's rows; null counts as absent. */
        num_labels?: number;
        /** CrossEncoder only: its key count must equal the classifier's rows; null counts as absent. */
        id2label?: Record<string, string>;
    }

    interface BertCreateOptions {
        /** Tensor-name prefix; default auto-detected among "", "bert.", "model.", "roberta.", "0.auto_model.".
         * A prefix containing "roberta." rejects with RangeError (RoBERTa position offsets are not supported). */
        prefix?: string;
        /** Projection-weight storage: "native" (default) aliases the file in its own dtype; others convert once at load (f16 halves, q8_0 and q4_0 quantize per 32 values).
         * A CrossEncoder's pooler and classifier always stay in the file's dtype. */
        weights?: "native" | "f32" | "f16" | "q8_0" | "q4_0";
    }

    interface BertEmbedOptions {
        /** Sequences in a flat ids array; default 1. With rows as ids it must equal their count if given (RangeError). */
        batch?: number;
        /** One entry per token (0 masks a key); default all kept, or the true lengths for ragged ids. */
        attentionMask?: ArrayLike<number> | ArrayLike<number>[];
        /** Segment ids, default all 0. */
        tokenTypeIds?: ArrayLike<number> | ArrayLike<number>[];
        /** "mean" over kept tokens (default) or "cls" (first token). */
        pooling?: "mean" | "cls";
        /** L2-normalise each embedding. Default true. */
        normalize?: boolean;
        /** Worker threads, an integer in [1, 256] capped at the usable cores. Default all. */
        threads?: number;
    }

    /** A BERT-family encoder (token + position + segment embeddings, post-LN layers, mean or CLS pooling) over a loaded safetensors file; compute runs off the event loop and embeddings feed dyna:vec directly. */
    class BertEncoder implements DynResource {
        private constructor();
        /** Validates every tensor name and shape, converts weights if asked, off the loop. Rejects with RangeError (missing or wrongly shaped tensor, bad config) or TypeError (bad arguments). */
        static create(file: SafeTensors, config: BertConfig, opts?: BertCreateOptions): Promise<BertEncoder>;
        /** Hidden size = length of one embedding. */
        readonly dim: number;
        readonly maxSequence: number;
        readonly layers: number;
        readonly vocabSize: number;
        /** Bytes of activation and scratch memory held now (grows with the largest call, then stays). */
        readonly workBytes: number;
        /** ids: a Uint32Array/Int32Array/number[] holding opts.batch sequences, or number[][] / typed arrays of different lengths (right-padded, masked). Resolves to a Float32Array of batch x dim.
         * One call at a time per encoder (a second rejects with TypeError). Rejects RangeError on an id outside the vocabulary or a sequence above maxSequence; at most 2^26 tokens and 4 GiB of output. */
        embed(ids: Uint32Array | Int32Array | ArrayLike<number> | ArrayLike<number>[], opts?: BertEmbedOptions): Promise<Float32Array>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    interface CrossEncoderScoreOptions {
        /** As in BertEmbedOptions. */
        batch?: number;
        /** As in BertEmbedOptions. */
        attentionMask?: ArrayLike<number> | ArrayLike<number>[];
        /** Segment ids, default all 0: pass encodeBatchFull's typeIds for query/passage pairs. */
        tokenTypeIds?: ArrayLike<number> | ArrayLike<number>[];
        /** "none" (default, raw logits) or "sigmoid" per value; the config's activation function is not read. */
        activation?: "none" | "sigmoid";
        /** As in BertEmbedOptions. */
        threads?: number;
    }

    /** A BERT sequence classifier (reranker): encoder, tanh pooler over the first token, linear classifier. Tensors are pooler.dense.* under
     * the prefix and classifier.* at the prefix minus a trailing "bert.". Compute runs off the event loop. */
    class CrossEncoder implements DynResource {
        private constructor();
        /** Rejects like BertEncoder.create, and with RangeError on a missing or mis-shaped head tensor, more than 4096 labels or a config label count that differs. */
        static create(file: SafeTensors, config: BertConfig, opts?: BertCreateOptions): Promise<CrossEncoder>;
        /** Values per sequence in score's result. */
        readonly labels: number;
        readonly maxSequence: number;
        /** Bytes of activation and scratch memory held now (grows with the largest call, then stays). */
        readonly workBytes: number;
        /** ids as for BertEncoder.embed. Resolves to a Float32Array of batch x labels. One call at a time (a second rejects with TypeError);
         * rejects like embed. */
        score(ids: Uint32Array | Int32Array | ArrayLike<number> | ArrayLike<number>[], opts?: CrossEncoderScoreOptions): Promise<Float32Array>;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Synchronous row-major RMSNorm over Float32Array (out may equal x); default eps = 1e-5. */
    function rmsnorm(out: WritableBufferSource & Float32Array, x: Float32Array, gamma: Float32Array, rows: number, cols: number, eps?: number): Float32Array;
    /** Synchronous row-major LayerNorm with optional residual add and bias; default eps = 1e-12. */
    function layernorm(out: WritableBufferSource & Float32Array, x: Float32Array, gamma: Float32Array, beta: Float32Array | null, rows: number, cols: number, opts?: { res?: Float32Array | null; bias?: Float32Array | null; eps?: number }): Float32Array;
    /** Synchronous row-major softmax with optional per-column Uint8Array/Uint8ClampedArray keep mask (0 masks to -Infinity). */
    function softmax(out: WritableBufferSource & Float32Array, x: Float32Array, rows: number, cols: number, keep?: Uint8Array | Uint8ClampedArray | null): Float32Array;
    /** Synchronous in-place row-major L2 normalization; default eps = 1e-12. */
    function l2norm(x: WritableBufferSource & Float32Array, rows: number, cols: number, eps?: number): Float32Array;
    /** Synchronous GELU (erf default, or tanh approximation with { tanh: true }); out may equal x. */
    function gelu(out: WritableBufferSource & Float32Array, x: Float32Array, opts?: { tanh?: boolean }): Float32Array;
    /** Synchronous scaled dot-product attention over [nq,dh] x [nk,dh] -> [nq,dh]; out must not alias inputs. */
    function attention(out: WritableBufferSource & Float32Array, q: Float32Array, k: Float32Array, v: Float32Array, nq: number, nk: number, dh: number, opts?: { scale?: number; keep?: Uint8Array | Uint8ClampedArray | null; ldq?: number; ldk?: number; ldv?: number; ldo?: number }): Float32Array;
    /** Synchronous masked mean pooling over rows of [rows,dim] into out[dim] (nonzero keep bytes count as 1). */
    function poolMean(out: WritableBufferSource & Float32Array, x: Float32Array, rows: number, dim: number, keep?: Uint8Array | Uint8ClampedArray | null, ldx?: number): Float32Array;

    export interface Conv1dOptions {
        cIn: number;
        lenIn: number;
        cOut: number;
        k: number;
        stride?: number;
        pad?: number;
        dilation?: number;
        groups?: number;
    }

    export interface Conv2dOptions {
        cIn: number;
        hIn: number;
        wIn: number;
        cOut: number;
        kh: number;
        kw: number;
        sh?: number;
        sw?: number;
        ph?: number;
        pw?: number;
        dh?: number;
        dw?: number;
        groups?: number;
    }

    export interface Pool2dOptions {
        c: number;
        hIn: number;
        wIn: number;
        kh: number;
        kw: number;
        sh?: number;
        sw?: number;
        ph?: number;
        pw?: number;
        countIncludePad?: boolean;
    }

    /** Synchronous 1D convolution [cIn, lenIn] -> [cOut, lenOut]; defaults stride=1, pad=0, dilation=1, groups=1; out must not alias inputs. */
    function conv1d(out: WritableBufferSource & Float32Array, x: Float32Array, weight: Float32Array, bias: Float32Array | null | undefined, opts: Conv1dOptions): Float32Array;
    /** Synchronous 2D convolution [cIn, hIn, wIn] -> [cOut, hOut, wOut]; defaults sh=sw=dh=dw=groups=1, ph=pw=0; out must not alias inputs. */
    function conv2d(out: WritableBufferSource & Float32Array, x: Float32Array, weight: Float32Array, bias: Float32Array | null | undefined, opts: Conv2dOptions): Float32Array;
    /** Synchronous 2D max pooling [c, hIn, wIn] -> [c, hOut, wOut]; defaults sh=kh, sw=kw, ph=pw=0; empty padded window gives -Infinity. */
    function maxPool2d(out: WritableBufferSource & Float32Array, x: Float32Array, opts: Omit<Pool2dOptions, "countIncludePad">): Float32Array;
    /** Synchronous 2D average pooling [c, hIn, wIn] -> [c, hOut, wOut]; defaults sh=kh, sw=kw, ph=pw=0, countIncludePad=false. */
    function avgPool2d(out: WritableBufferSource & Float32Array, x: Float32Array, opts: Pool2dOptions): Float32Array;
    /** Synchronous GroupNorm over [n, c, spatial] with double-precision variance; default eps=1e-5 in (0, FLT_MAX]; out may equal x. */
    function groupnorm(out: WritableBufferSource & Float32Array, x: Float32Array, gamma: Float32Array | null | undefined, beta: Float32Array | null | undefined, n: number, c: number, spatial: number, groups: number, eps?: number): Float32Array;
    /** Synchronous fused GRU cell step (PyTorch gate order [r, z, n]); hOut may equal hPrev; returns hOut. */
    function gruStep(hOut: WritableBufferSource & Float32Array, x: Float32Array, hPrev: Float32Array, wIh: Float32Array, wHh: Float32Array, bIh: Float32Array | null | undefined, bHh: Float32Array | null | undefined, inputDim: number, hiddenDim: number): Float32Array;
    /** Synchronous fused LSTM cell step (PyTorch gate order [i, f, g, o]); hOut/cOut may equal hPrev/cPrev; returns hOut. */
    function lstmStep(hOut: WritableBufferSource & Float32Array, cOut: WritableBufferSource & Float32Array, x: Float32Array, hPrev: Float32Array, cPrev: Float32Array, wIh: Float32Array, wHh: Float32Array, bIh: Float32Array | null | undefined, bHh: Float32Array | null | undefined, inputDim: number, hiddenDim: number): Float32Array;
    /** Synchronous greedy CTC decode over [steps, vocab] (blank in 0..vocab-1, default 0); all-NaN rows decode as blank. */
    function ctcGreedyDecode(probs: Float32Array, steps: number, vocab: number, opts?: { blank?: number } | null): Uint32Array;
    /** Synchronous CTC prefix beam search over log-probabilities [steps, vocab] (`blank` default 0, `beamWidth` in 1..64 default 4). Returns best prefix `ids` and natural-log probability `score` (empty `ids` and `0` when `steps == 0` or `vocab == 0`). Rows containing `NaN` are skipped. */
    function ctcBeamDecode(logProbs: Float32Array, steps: number, vocab: number, opts?: { blank?: number; beamWidth?: number } | null): { ids: Uint32Array; score: number };
    /** Synchronous PixelShuffle [n, cOut * r * r, h, w] -> [n, cOut, h * r, w * r] (PyTorch layout); out must not overlap x. */
    function pixelShuffle(out: WritableBufferSource & Float32Array, x: Float32Array, n: number, cOut: number, h: number, w: number, r: number): Float32Array;
    /** Synchronous 2D upsample/resize [n, c, hIn, wIn] -> [n, c, hOut, wOut]; mode "nearest" (default) or "bilinear", alignCorners requires "bilinear". out must not overlap x. */
    function upsample2d(out: WritableBufferSource & Float32Array, x: Float32Array, n: number, c: number, hIn: number, wIn: number, hOut: number, wOut: number, opts?: { mode?: "nearest" | "bilinear"; alignCorners?: boolean } | null): Float32Array;
    /** Synchronous Rotary Positional Embedding (RoPE) over [seqLen, nHeads, headDim] (dims in [0, INT32_MAX], even `headDim`). Defaults: `posOffset = 0` (`posOffset + seqLen - 1 <= 2^53`), `theta = 10000` (finite >= 1), `scale = 1` (finite > 0; overflowing `pos / scale` produces `NaN`), `interleaved = false` (HF half-split; `true` for GPT-J adjacent pairs). `pos = 0` copies `x` verbatim. `out` may equal `x` (partial overlap throws `RangeError`); SAB/detached/immutable throw `TypeError`. Returns `out`; interrupts leave `out` partially written. */
    function rope(out: WritableBufferSource & Float32Array, x: Float32Array, seqLen: number, nHeads: number, headDim: number, opts?: { posOffset?: number; theta?: number; scale?: number; interleaved?: boolean } | null): Float32Array;
}
