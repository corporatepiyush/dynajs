/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:async
/** dyna:async — promise combinators and bounded handoff structures, all on the event-loop thread (concurrency, not parallelism); bad arguments throw synchronously.
 *  Counts (Semaphore/Pool n, Queue/Channel cap, pmap concurrency) must fit int32 1..2147483647 (cap may be Infinity): TypeError, or RangeError for a cap; never wrapped. */
declare module "dyna:async" {

    /** Runs native dyna:* `fn(...args)` with its pure stretch on the io pool (--io-threads; 0 runs it inline), the result built on the loop; inputs are copied at the call; a JS fn is a TypeError, errors reject.
     *  Offloadable: compress one-shot codecs, hash digests, file readFile/readBytes/writeFile, csv parseDataFrame, crypto KDFs, HMAC, JWT and public-key ops. Hop, one op in flight (M1): 16 B SHA-256 p50 1 us, p99 3 us, ~2.5 us CPU; work past ~8 us parks both threads: 2 context switches, ~8 us CPU. */
    function offload<A extends unknown[], R>(fn: (...args: A) => R, ...args: A): Promise<R>;

    /** Resolves after `ms` milliseconds (setTimeout); finite and >= 0 (else TypeError), above 2147483647 clamped. */
    function sleep(ms: number): Promise<void>;

    /** Rejects if `p` does not settle within `ms` (finite, >= 0, else TypeError; `reason` replaces the message); p's late rejection never surfaces as unhandled. */
    function withTimeout<T>(p: PromiseLike<T>, ms: number, reason?: string): Promise<T>;

    interface RetryOptions {
        /** 0..2147483647, default 3. */
        retries?: number;
        /** Finite, >= 0 (else TypeError). */
        backoffMs?: number;
        factor?: number;
        onRetry?: (err: unknown, attempt: number) => void;
    }
    /** Calls `fn` until it resolves: 1 attempt + `retries`, waiting backoffMs * factor^attempt; the LAST error surfaces. */
    function retry<T>(fn: () => T | PromiseLike<T>, opts?: RetryOptions): Promise<T>;

    /** Counting semaphore with direct hand-off (no queue jumping); acquire() resolves a release function, run(fn) wraps acquire/release. */
    class Semaphore {
        constructor(n: number);
        get available(): number;
        get waiting(): number;
        acquire(): Promise<() => void>;
        run<T, A extends unknown[] = unknown[]>(fn: (...args: A) => T | PromiseLike<T>, ...args: A): Promise<T>;
    }

    /** The synchronous bounded FIFO (Channel is the async MPSC); close() freezes it. */
    class Queue<T = unknown> {
        constructor(cap?: number);
        get length(): number;
        get closed(): boolean;
        /** Throws when closed or full (no silent drop). */
        push(v: T): this;
        /** False when closed or full. */
        tryPush(v: T): boolean;
        /** The next value, or undefined when empty (any state). */
        shift(): T | undefined;
        close(): void;
    }

    /** MPSC channel: send() backpressures at capacity; recv() gives {value, done: false}, then {done: true} after close() and a full drain.
     *  SINGLE consumer: a second concurrent for-await throws a TypeError at the loop. */
    class Channel<T = unknown> {
        constructor(cap?: number);
        get length(): number;
        get closed(): boolean;
        send(v: T): Promise<void>;
        recv(): Promise<{ value: T; done: false } | { done: true }>;
        close(): void;
        [Symbol.asyncIterator](): AsyncIterator<T>;
    }

    /** Maps `fn` over `items` with at most `concurrency` (default 8) in flight, results in ITEM order; the FIRST rejection rejects the whole pmap. */
    function pmap<T, R>(items: T[], fn: (item: T, index: number, items: T[]) => R | PromiseLike<R>,
                        opts?: { concurrency?: number }): Promise<R[]>;

    /** A long-lived scheduler with `n` submit slots (interleaving, not worker parallelism); a throwing job rejects its submit and frees its slot. */
    class Pool {
        constructor(n: number);
        get size(): number;
        get active(): number;
        get pending(): number;
        /** Queues a job; settles with its result once a slot ran it. */
        submit<T>(fn: () => T | PromiseLike<T>): Promise<T>;
    }

    /** A rate-limited wrapper: callable (call/apply/bind work), cancel() drops a pending call, pending() reports one. */
    type RateLimited<A extends unknown[]> = ((...args: A) => void) & { cancel(): void; pending(): boolean };

    /** Trailing debounce: the last call inside the `ms` window (finite, >= 0, else TypeError) runs once at its edge. */
    function debounce<A extends unknown[]>(fn: (...args: A) => void, ms: number): RateLimited<A>;

    /** Leading throttle with a trailing call: the first call runs now, the last call in the `ms` window runs at its edge. */
    function throttle<A extends unknown[]>(fn: (...args: A) => void, ms: number): RateLimited<A>;
}
