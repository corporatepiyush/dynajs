/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:jobqueue
/** dyna:jobqueue — a persistent job queue on SQLite, shared by several processes through one database file (tables dyn_jobs_v1, dyn_jobs_repeat_v1).
 *  Disk queues run on the worker pool with microtask-coalesced batched transactions; :memory: runs inline. Delivery is at least once. Absent without SQLite. */
declare module "dyna:jobqueue" {
    /** Options of new JobQueue; wrong types throw TypeError, values out of range RangeError. */
    interface JobQueueOptions {
        /** Queue name in the database, 1..128 bytes, default "default". */
        queue?: string;
        /** Leases a job gets before it is dead-lettered, 1..1000, default 5. */
        maxAttempts?: number;
        /** First retry delay, 0..86400000 ms, default 1000; it doubles with each attempt up to backoffMaxMs. */
        backoffMs?: number;
        /** Upper bound on retry delay, 0..315360000000 ms (10 years), default 3600000. */
        backoffMaxMs?: number;
        /** 0..1, default 0.5: each retry delay is uniform in [d * (1 - jitter), d]. */
        jitter?: number;
        /** Visibility timeout of a lease, 1..86400000 ms, default 30000. */
        leaseMs?: number;
        /** Longest wait for another process's write lock, 0..60000 ms, default 5000; then the operation rejects. */
        busyTimeoutMs?: number;
        /** Default false (WAL, synchronous=NORMAL: a killed process loses nothing, power loss can drop the last commits); true syncs each. */
        durable?: boolean;
        /** Default false; when true, expired leases cannot complete, extend, fail or release (wall-clock fenced), and requeuing rotates the token. */
        strictLease?: boolean;
    }
    /** At most 1 MiB; bytes come back as Uint8Array, views over a SharedArrayBuffer are refused. A lone surrogate in a string (payload or
     *  error text) is stored as U+FFFD; in a key, queue name or path it is a RangeError. */
    type JobPayload = string | Uint8Array | ArrayBuffer | DataView | Int8Array | Uint8ClampedArray;
    /** Input element for addMany(); pass either a raw JobPayload or an object with per-job options. */
    interface AddManyItem {
        payload: JobPayload;
        delayMs?: number;
        priority?: number;
        key?: string;
        maxAttempts?: number;
    }
    /** Lease reference for completeMany() and extendMany(). */
    interface LeaseToken {
        id: number;
        token: number;
    }
    /** Lease extension item for extendMany(). */
    interface ExtendManyItem extends LeaseToken {
        leaseMs?: number;
    }
    /** Failure item for failMany(). */
    interface FailManyItem extends LeaseToken {
        error?: string;
        retry?: boolean;
        delayMs?: number;
    }
    /** A job as stored. `token` names one lease; complete, extend and fail need it. */
    interface Job {
        readonly id: number;
        readonly token: number;
        readonly payload: string | Uint8Array;
        readonly attempts: number;
        readonly maxAttempts: number;
        readonly priority: number;
        readonly key: string | null;
    }
    interface LeasedJob extends Job {
        /** Epoch ms; after it the job may be leased again, or dead-lettered when no attempt is left. */
        readonly leaseUntil: number;
    }
    interface DeadJob extends Job {
        /** The text given to fail(), "lease expired", or null. */
        readonly error: string | null;
        readonly diedAt: number;
    }
    interface JobInfo {
        readonly id: number;
        /** A delayed job whose time has come reads "waiting"; an expired lease reads "active" until the next lease(). */
        readonly state: "waiting" | "delayed" | "active" | "dead";
        readonly payload: string | Uint8Array;
        readonly attempts: number;
        readonly maxAttempts: number;
        readonly priority: number;
        readonly key: string | null;
        /** Epoch ms: due (waiting, delayed), lease end (active) or death (dead). */
        readonly at: number;
        readonly error: string | null;
    }
    /** Stored repeat schedule returned by listRepeats(). */
    interface RepeatInfo {
        readonly name: string;
        readonly schedule: string;
        readonly timeZone: string;
        readonly next: number;
        readonly priority: number;
        readonly maxAttempts: number;
        readonly payload: string | Uint8Array;
    }
    /** Integrity result returned by verify(). */
    interface VerifyResult {
        readonly ok: boolean;
        readonly detail: string;
    }
    /** WAL checkpoint result returned by checkpoint(). */
    interface CheckpointResult {
        readonly busy: boolean;
        readonly log: number;
        readonly checkpointed: number;
    }
    /** Options of process(); wrong types throw TypeError, values out of range RangeError. */
    interface ProcessOptions {
        /** Handlers in flight at most, 1..1000, default 1. */
        concurrency?: number;
        /** Lease length, default the queue's leaseMs; running handlers are extended in one batch every third of it. */
        leaseMs?: number;
        /** 1..3600000, default 1000: the longest wait before jobs added by another process or JobQueue object are seen. */
        pollMs?: number;
        /** Token bucket of this worker (not shared between processes): integer tokensPerSec 1..1e9, integer burst 1..1e9 (default tokensPerSec). */
        rate?: { tokensPerSec: number; burst?: number };
        /** Database errors of this worker's own operations; it keeps running and tries again. */
        onError?: (error: Error) => void;
    }
    /** A running worker; it keeps the program alive until stop(). */
    interface JobWorker {
        /** Leases nothing more, returns unstarted jobs with their attempt, resolves when running handlers are recorded.
         *  A handler must not await it. Idempotent. */
        stop(): Promise<void>;
        /** Handlers in flight. */
        readonly active: number;
        /** True once stop(), close() or dispose() was called. */
        readonly stopped: boolean;
    }
    /** Methods check arguments synchronously and reject on database errors, leaving the database unchanged. Times are wall-clock epoch ms. */
    class JobQueue implements AsyncDynResource {
        /** Opens nothing yet: the first operation creates the database and its table. Path: 1..4096 bytes, ":memory:" for a private one. */
        constructor(path: string | import("dyna:file").Path, options?: JobQueueOptions);
        /** delayMs 0..315360000000; priority is a 32-bit integer, higher first, FIFO among equals. key (1..512 bytes, not "repeat:...")
         *  is unique per queue until its job completes, is removed or purged: adding it again returns that id with added false. */
        add(payload: JobPayload, options?: { delayMs?: number; priority?: number; key?: string; maxAttempts?: number }): Promise<{ id: number; added: boolean }>;
        /** Atomically adds 0..10000 jobs (<= 64 MiB total payload + key bytes) in one transaction; validates all items before writing anything. */
        addMany(jobs: ReadonlyArray<JobPayload | AddManyItem>): Promise<Array<{ id: number; added: boolean }>>;
        /** Takes up to max (1..1000, default 1) due jobs, counting an attempt on each; two callers never hold the same lease. */
        lease(options?: { max?: number; leaseMs?: number }): Promise<LeasedJob[]>;
        /** Removes a finished job; false when the lease is stale (leased again, failed, dead or gone; under strictLease also if expired). */
        complete(id: number, token: number): Promise<boolean>;
        /** Atomically completes 0..10000 leased jobs in one transaction; returns per-item success flags. */
        completeMany(items: ReadonlyArray<LeaseToken>): Promise<boolean[]>;
        /** Restarts the visibility timeout of an active lease; false when stale (or expired under strictLease). */
        extend(id: number, token: number, leaseMs?: number): Promise<boolean>;
        /** Atomically extends 0..10000 active leases in one transaction; returns per-item success flags. */
        extendMany(items: ReadonlyArray<ExtendManyItem>): Promise<boolean[]>;
        /** Records a failed attempt (error: cut to 4096 bytes): "retry" after the backoff (or delayMs), "dead" when no attempt is left
         *  or retry is false, null when the lease is stale (under strictLease also if expired). */
        fail(id: number, token: number, error?: string, options?: { retry?: boolean; delayMs?: number }): Promise<"retry" | "dead" | null>;
        /** Atomically fails 0..10000 leases in one transaction; returns per-item "retry", "dead" or null. */
        failMany(items: ReadonlyArray<FailManyItem>): Promise<Array<"retry" | "dead" | null>>;
        /** Puts a dead job back with its attempts reset; false when id is not a dead job of this queue. */
        retry(id: number): Promise<boolean>;
        /** Atomically retries 0..10000 dead job ids in one transaction; returns per-item success flags. */
        retryMany(ids: ReadonlyArray<number>): Promise<boolean[]>;
        /** Puts up to limit (1..10000, default 100) dead jobs with id > after back to waiting; returns how many moved. */
        retryDead(options?: { limit?: number; after?: number }): Promise<number>;
        /** Dead-lettered jobs by id: at most limit (1..1000, default 100) with id > after. */
        dead(options?: { limit?: number; after?: number }): Promise<DeadJob[]>;
        /** Deletes dead jobs that died at least olderThanMs (integer 0..Number.MAX_SAFE_INTEGER, default 0) ago; returns how many. */
        purge(options?: { olderThanMs?: number }): Promise<number>;
        /** Runs handler(job) for due jobs until stop(): fulfilment completes the job, a throw or rejection fails it with the
         *  error text. Delivery is at least once: make effects idempotent (job.id, or job.key). */
        process(handler: (job: LeasedJob) => unknown, options?: ProcessOptions): JobWorker;
        /** The job, or null when this queue has no job with that id (completed jobs are deleted). */
        get(id: number): Promise<JobInfo | null>;
        /** Reads 0..10000 jobs by id in one consistent snapshot; missing ids map to null. */
        getMany(ids: ReadonlyArray<number>): Promise<Array<JobInfo | null>>;
        /** Deletes the job in any state (a worker holding it cannot complete it); false when there is none. */
        remove(id: number): Promise<boolean>;
        /** Atomically deletes 0..10000 jobs by id in one transaction; returns per-item success flags. */
        removeMany(ids: ReadonlyArray<number>): Promise<boolean[]>;
        /** Creates or replaces the repeat `name` (1..128 bytes): schedule (1..512 bytes, SyntaxError on bad syntax or @every < 100ms) is a
         *  CronSchedule expression or "@every 500ms|30s|1h30m|2d"; timeZone (1..255 bytes, default "UTC") and cron fireability are validated
         *  synchronously (RangeError). Each due time adds one job (key "repeat:name:dueMs") on lease; unchanged schedules keep next. */
        repeat(name: string, schedule: string, payload: JobPayload, options?: { timeZone?: string; priority?: number; maxAttempts?: number }): Promise<{ next: number }>;
        /** Stops the repeat (jobs already made stay); false when there is none. */
        unrepeat(name: string): Promise<boolean>;
        /** Lists all repeat schedules of this queue ordered by name. */
        listRepeats(): Promise<RepeatInfo[]>;
        /** An expired lease counts as active until the next lease() moves it. */
        counts(): Promise<{ waiting: number; delayed: number; active: number; dead: number }>;
        /** Runs SQLite PRAGMA integrity_check(1) on tables, indexes and constraints and reports structural integrity. */
        verify(): Promise<VerifyResult>;
        /** Runs a WAL checkpoint ("passive" | "full" | "restart" | "truncate", default "passive"); no-op on :memory:. */
        checkpoint(mode?: "passive" | "full" | "restart" | "truncate"): Promise<CheckpointResult>;
        /** Stops the workers, resolves after their handlers, the operations already called and the database close; later calls
         *  throw TypeError. A handler must not await it. Idempotent; after dispose() it resolves at once. */
        close(): Promise<void>;
        /** As close() without a promise; an idle queue without workers closes on the calling thread (a WAL checkpoint, ms): prefer close(). */
        dispose(): void;
        readonly closed: boolean;
        readonly [Symbol.dispose]: () => void;
        [Symbol.asyncDispose](): Promise<void>;
    }
}
