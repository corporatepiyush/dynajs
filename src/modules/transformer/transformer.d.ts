//@dts-block dyna:transformer
declare module "dyna:transformer" {
    export interface TransformerConfig {
        vocabSize?: number;
        dim?: number;
        hiddenDim?: number;
        nLayers?: number;
        nHeads?: number;
        nKvHeads?: number;
        maxSeqLen?: number;
        ropeTheta?: number;
        normEps?: number;
        tieEmbeddings?: boolean;
        looped?: boolean;
        defaultSteps?: number;
        maxSteps?: number;
        hasPrelude?: boolean;
        hasCoda?: boolean;
        inputInject?: "none" | "add" | "gated";
        stepEmbed?: boolean;
        haltMode?: "none" | "convergence" | "act";
        haltThreshold?: number;
        ponderWeight?: number;
        kvMode?: "per-step" | "shared" | "window";
        windowSize?: number;
        seed?: number;
    }

    export interface ForwardOptions {
        kv?: KVCache;
        steps?: number;
        fullLogits?: boolean;
    }

    export interface ForwardResult {
        logits: Float32Array;
        meanSteps: number;
        ponderLoss: number;
    }

    export interface GenerateOptions {
        temperature?: number;
        topK?: number;
        topP?: number;
        minP?: number;
        repeatPenalty?: number;
        maxTokens?: number;
        eosToken?: number;
        steps?: number;
        seed?: number;
        kv?: KVCache;
    }

    export interface GenerateResult {
        tokens: Uint32Array;
        meanSteps: number;
    }

    export interface GenerateStreamOptions extends GenerateOptions {
        signal?: AbortSignal;
    }

    export interface TrainStepOptions {
        lr?: number;
        weightDecay?: number;
        beta1?: number;
        beta2?: number;
        eps?: number;
        gradClip?: number;
        steps?: number;
        bpttSteps?: number;
        optimizer?: "adamw" | "muon";
    }

    export interface TrainStepResult {
        loss: number;
        ponderLoss: number;
        gradNorm: number;
        meanSteps: number;
    }

    export interface SafetensorsLoadOptions {
        strict?: boolean;
        rejectExtra?: boolean;
        rejectNonFinite?: boolean;
    }

    /** Pre-allocated KV-cache arena with O(1) rollback and reset. */
    export class KVCache implements DynResource {
        readonly length: number;
        readonly maxSeqLen: number;
        readonly closed: boolean;
        truncate(newLen: number): void;
        reset(): void;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Standard and looped (recurrent-depth / ACT) Transformer engine over tensork SIMD arenas. */
    export class Transformer implements DynResource {
        constructor(config: TransformerConfig);
        readonly closed: boolean;
        readonly paramCount: number;
        createKVCache(maxSeqLen?: number): KVCache;
        forward(tokens: Uint32Array | number[], options?: ForwardOptions): ForwardResult;
        /** Synchronous zero-allocation decode step writing vocabSize logits into outLogits. */
        stepInto(token: number, kv: KVCache, outLogits: WritableBufferSource & Float32Array, steps?: number): { meanSteps: number; ponderLoss: number };
        generate(prompt: Uint32Array | number[], options?: GenerateOptions): GenerateResult;
        /** Off-thread async token stream yielding generated token IDs matching `generate()`. Holds the model (and any supplied `kv`) busy until exhaustion, `eosToken`, `return()`, `throw()`, abort, or error; `return()`/`throw()` wait for any in-flight step before releasing. `signal.aborted` must be boolean at creation and rejects lazily with `AbortError` on `next()`. `maxTokens` outside `[1, maxSeqLen]` throws `RangeError` synchronously; decode/vocab/KV-full errors reject from `next()`. Do not mutate a `tensorView()` while streaming. */
        generateStream(prompt: Uint32Array | number[], options?: GenerateStreamOptions): AsyncIterableIterator<number>;
        trainStep(inputTokens: Uint32Array | number[], targetTokens: Uint32Array | number[], options?: TrainStepOptions): TrainStepResult;
        tensor(name: string): Float32Array | null;
        /** Zero-copy Float32Array view over live parameter memory (refcounted; remains valid after close() until GC), or `null` if `name` is unknown. Mutations, `loadSafetensors()`, and `trainStep()` share the backing storage in place. @throws {RangeError} if the tensor exceeds `INT32_MAX` bytes. */
        tensorView(name: string): Float32Array | null;
        save(path: string): void;
        /** Atomically validate and load matching f32/f16/bf16 safetensors weights from a path or byte view. */
        loadSafetensors(source: string | ByteSource, options?: SafetensorsLoadOptions): number;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
        static load(path: string): Transformer;
        /** Atomically construct a Transformer and load validated safetensors weights from a path or byte view. */
        static fromSafetensors(config: TransformerConfig, source: string | ByteSource, options?: SafetensorsLoadOptions): Transformer;
    }
}
