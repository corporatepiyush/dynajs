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

    /** Pre-allocated KV-cache arena with O(1) rollback and reset. */
    export class KVCache {
        readonly length: number;
        readonly maxSeqLen: number;
        readonly closed: boolean;
        truncate(newLen: number): void;
        reset(): void;
        close(): void;
        dispose(): void;
    }

    /** Standard and looped (recurrent-depth / ACT) Transformer engine over tensork SIMD arenas. */
    export class Transformer {
        constructor(config: TransformerConfig);
        readonly closed: boolean;
        readonly paramCount: number;
        createKVCache(maxSeqLen?: number): KVCache;
        forward(tokens: Uint32Array | number[], options?: ForwardOptions): ForwardResult;
        /** Synchronous zero-allocation decode step writing vocabSize logits into outLogits. */
        stepInto(token: number, kv: KVCache, outLogits: Float32Array, steps?: number): { meanSteps: number; ponderLoss: number };
        generate(prompt: Uint32Array | number[], options?: GenerateOptions): GenerateResult;
        trainStep(inputTokens: Uint32Array | number[], targetTokens: Uint32Array | number[], options?: TrainStepOptions): TrainStepResult;
        tensor(name: string): Float32Array | null;
        save(path: string): void;
        close(): void;
        dispose(): void;
        static load(path: string): Transformer;
    }
}
