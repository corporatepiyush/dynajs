/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:vm
/** dyna:vm — isolated JavaScript realms with memory, stack, fuel and wall-clock limits, plus signed bytecode. */
declare module "dyna:vm" {
    type VMErrorCode =
        | "VM_TIMEOUT"
        | "VM_OP_LIMIT"
        | "VM_MEMORY_LIMIT"
        | "VM_STACK_OVERFLOW"
        | "VM_BRIDGE_LIMIT"
        | "VM_HOST_CALL_LIMIT"
        | "VM_SYNTAX"
        | "VM_MODULE_DENIED"
        | "VM_GUEST_ERROR"
        | "VM_CLOSED"
        | "VM_BYTECODE_INVALID"
        | "VM_BYTECODE_SIGNATURE"
        | "VM_SANDBOX_UNSUPPORTED"
        | "VM_SANDBOX_FAILED";

    /** Every failure of a realm or a script; `code` says which limit or check fired. */
    class VMError extends Error {
        readonly code: VMErrorCode;
        constructor(code: VMErrorCode, message?: string);
    }

    /** Realm options; an option that is not implemented yet is a TypeError, never silently ignored. */
    interface RealmOptions {
        /** Max guest heap in bytes above the empty realm (262144..4 GiB, default 64 MiB; 0 = uncapped). */
        memoryLimitBytes?: number;
        /** Max C/JS call stack in bytes (65536..64 MiB, default 1 MiB), further capped by the host stack left. */
        maxStackBytes?: number;
        /** Default wall-clock deadline in ms for eval() (1..86400000, default 5000; 0 = none). */
        timeoutMs?: number;
        /** Fuel in interpreter polls of 10000 events each (0 = unlimited, default). */
        maxOps?: number;
        /** Max serialized bytes per host<->guest transfer (1024..256 MiB, default 16 MiB). */
        maxBridgeBytes?: number;
        /** Max host functions the guest may call per eval or call (0 = unlimited, default 10000). */
        maxHostCalls?: number;
        /** Allow SharedArrayBuffer and Atomics in the realm (default false). */
        sharedMemory?: boolean;
        /** Round Date.now() and new Date() down to a multiple of this many ms (1..86400000, default 1), or "frozen" for the epoch. */
        clockResolutionMs?: number | "frozen";
        /** Accepted for contract compatibility; a realm never has the DynaJS prototype extensions, so only false is allowed. */
        prototypes?: false;
        /** Native-module memory ledger cap in bytes (0..4 GiB, default 16 MiB); a realm loads no native modules, so nothing counts yet. */
        nativeMemoryLimitBytes?: number;
        /** Import policy: a specifier -> source map, or a resolver returning source text, a module Script or null to deny. Default denies. */
        modules?: Readonly<Record<string, string>> | ((specifier: string, referrer: string | null) => string | Script | false | null) | readonly [];
        /** Initial global data copied into the realm (structured clone, no shared references). */
        globals?: Record<string, unknown>;
        /** Receives guest console.* output; null silences it; omitted writes to host stdout/stderr. */
        onConsole?: ((level: "log" | "info" | "debug" | "warn" | "error", text: string) => void) | null;
    }

    interface CompileOptions {
        filename?: string;
        /** Compile as an ES module, for evalModule() or a modules resolver. */
        module?: boolean;
        /** Raw 32-byte ML-DSA-65 seed that signs the bytecode image. */
        signKey?: ByteSource;
    }

    interface BytecodeLoadOptions {
        /** Required true to load unsigned bytecode (TRUSTED INPUT ONLY). Mutually exclusive with `verifyKey`. */
        trusted?: true;
        /** Raw 1952-byte ML-DSA-65 public key; the signature is verified before the bytecode is ever decoded. */
        verifyKey?: ByteSource;
    }

    interface EvalOptions {
        filename?: string;
        timeoutMs?: number;
        maxOps?: number;
    }

    interface AsyncEvalOptions extends EvalOptions {
        /** Evaluate as an ES module and return its exports. */
        module?: boolean;
        /** Stops the run at the guest's next poll and rejects with the signal's reason. */
        signal?: AbortSignal;
    }

    interface EvalStats {
        wallMs: number;
        cpuMs: number;
        peakMemoryBytes: number;
        hostCalls: number;
    }

    interface RealmMemoryUsage {
        usedBytes: number;
        peakBytes: number;
        limitBytes: number;
    }

    /** Compiled script bytecode; immutable and reusable across realms. */
    class Script implements DynResource {
        private constructor();
        static compile(source: string, opts?: CompileOptions): Script;
        /** A fresh ML-DSA-65 key pair: `seed` (32 bytes) is the signKey, `publicKey` (1952 bytes) the verifyKey. */
        static generateKeyPair(): { seed: Uint8Array; publicKey: Uint8Array };
        /** Needs `{ trusted: true }` or `{ verifyKey }`; checks header, CRC32C and signature before any decoding. */
        static fromBytecode(bytes: BufferSource, opts: BytecodeLoadOptions): Script;
        readonly filename: string;
        readonly signed: boolean;
        readonly isModule: boolean;
        toBytecode(): Uint8Array;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** An isolated JS runtime and heap; no object reference ever crosses the boundary. */
    class Realm implements DynResource {
        constructor(opts?: RealmOptions);
        /** Runs code on the calling thread under the realm's limits; the result is cloned out. */
        eval<T = unknown>(code: string | Script, opts?: EvalOptions): T;
        /** Defines a guest global that calls `fn` on the host; arguments and result are cloned and bounded by maxBridgeBytes.
         *  A host error reaches the guest as a plain Error; at most 4096 names, and a repeated name replaces the function. */
        expose(name: string, fn: (...args: unknown[]) => unknown): void;
        /** Runs a guest global function with cloned arguments under the realm's default limits, on the calling thread. */
        callSync<T = unknown>(fnName: string, ...args: unknown[]): T;
        /** callSync() off the JS thread under the same condition as evalAsync; rejects with the VMError. */
        call<T = unknown>(fnName: string, ...args: unknown[]): Promise<T>;
        /** Like eval(), off the JS thread when the realm has no exposed function, onConsole function or module resolver. */
        evalAsync<T = unknown>(code: string | Script, opts?: AsyncEvalOptions): Promise<T>;
        /** Evaluates an ES module (a Script compiled with module: true works too) and resolves with a plain object of its exports. */
        evalModule<T extends Record<string, unknown> = Record<string, unknown>>(code: string | Script, opts?: Omit<AsyncEvalOptions, "module">): Promise<T>;
        /** evalAsync with wall time, thread CPU time, peak heap above the empty realm and host-call count. */
        evalWithStats<T = unknown>(code: string | Script, opts?: AsyncEvalOptions): Promise<{ value: T; stats: EvalStats }>;
        /** A host function or onConsole cannot eval, call, expose or close this realm while it runs: that is a TypeError. */
        memoryUsage(): RealmMemoryUsage;
        gc(): void;
        close(): void;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Bounded pool of warm Realms for repeated untrusted scripts; a run waits for a free realm in arrival order. */
    class RealmPool implements DynResource {
        constructor(opts: {
            /** Realms running at once (1..256, default 4). */
            size?: number;
            /** Retire a realm after this many runs (default 100; 1 = a fresh realm per run); a failed run retires its realm too. */
            maxUsesPerRealm?: number;
            /** Retire a realm whose heap is above this many bytes after a collection (0 = never, default). */
            recycleAboveBytes?: number;
            /** Options for each realm. */
            realm?: RealmOptions;
            /** Runs once on each new realm, before its first script; a returned promise is awaited. */
            onInit?: (realm: Realm) => void | Promise<void>;
        });
        run<T = unknown>(code: string | Script, opts?: AsyncEvalOptions): Promise<T>;
        runWithStats<T = unknown>(code: string | Script, opts?: AsyncEvalOptions): Promise<{ value: T; stats: EvalStats }>;
        readonly stats: { size: number; busy: number; queued: number; completed: number; recycled: number };
        /** Refuses new runs, resolves when the queued and running ones finish, then frees every realm. */
        close(): Promise<void>;
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Network policy for sandbox.restrict(); Landlock (Linux 6.7+) restricts TCP ports, Seatbelt (macOS) also loopback. */
    type SandboxNetPolicy = "all" | "loopback" | "none" | { connectPorts?: readonly number[]; bindPorts?: readonly number[] };

    /** Process-wide, irreversible OS sandbox: Landlock + seccomp-bpf on Linux, Seatbelt on macOS. Default is fail-closed. */
    interface SandboxPolicy {
        /** Absolute paths (strings or Paths, must exist, symlinks resolved) readable by the process. */
        read?: readonly (string | import("dyna:file").Path)[];
        /** Absolute paths that are readable and writable. */
        write?: readonly (string | import("dyna:file").Path)[];
        /** Absolute paths that may be read and executed. */
        exec?: readonly (string | import("dyna:file").Path)[];
        /** Default "none". */
        net?: SandboxNetPolicy;
        /** Refuse fork, exec and posix_spawn (default true). */
        noSubprocess?: boolean;
        /** Set close-on-exec on every inherited descriptor above 2 (default true); the runtime's own descriptors stay open. */
        closeExtraFds?: boolean;
        /** PR_SET_NO_NEW_PRIVS on Linux (default true). */
        noNewPrivs?: boolean;
        /** Apply what the platform supports instead of throwing VM_SANDBOX_UNSUPPORTED (default false). */
        bestEffort?: boolean;
    }

    namespace sandbox {
        /** What this platform can enforce; landlockAbi is 0 when Landlock is off. */
        function supported(): { landlock: boolean; landlockAbi: number; seccomp: boolean; seatbelt: boolean; rlimit: boolean };
        /** Irreversibly restricts THIS process; main thread only (TypeError elsewhere). Linux needs every thread covered:
         *  before ABI 8 Landlock covers only the calling thread, so call it before any worker starts. */
        function restrict(policy: SandboxPolicy): void;
        /** Sets a POSIX resource limit via setrlimit(2) (Infinity = RLIM_INFINITY); hard defaults to soft. */
        function setRlimit(resource: "nofile" | "as" | "cpu" | "fsize" | "nproc" | "core", soft: number, hard?: number): void;
    }
}
