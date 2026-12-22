/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:test
/** dyna:test — native C17 test framework with Mocha/Jasmine BDD, module/class/fn granularity, spies, fake clock, fluent expect(), asymmetric matchers, parallel pool, property shrinking, and verifiers. */
declare module "dyna:test" {
    /** Deterministic Xoshiro256** PRNG for reproducible property and stateful tests. */
    class TestRng {
        constructor(seed?: number | string);
        readonly seed: number;
        u32(): number;
        int(min?: number, max?: number): number;
        float(min?: number, max?: number): number;
        bool(prob?: number): boolean;
        bytes(minLen?: number, maxLen?: number): Uint8Array;
        ascii(minLen?: number, maxLen?: number): string;
        utf8(minLen?: number, maxLen?: number): string;
        pick<T>(items: readonly T[]): T;
        shuffle<T>(items: readonly T[]): T[];
        fork(): TestRng;
    }

    /** Shrinkable value generator for property-based and differential tests. */
    interface TestGenerator<T> {
        generate(rng: TestRng): T;
        shrink(value: T): T[];
    }

    /** Built-in C17 shrinkable generators. */
    namespace gen {
        function int(min?: number, max?: number): TestGenerator<number>;
        function float(min?: number, max?: number): TestGenerator<number>;
        function bool(prob?: number): TestGenerator<boolean>;
        function ascii(opts?: { min?: number; max?: number }): TestGenerator<string>;
        function utf8(opts?: { min?: number; max?: number }): TestGenerator<string>;
        function bytes(opts?: { min?: number; max?: number }): TestGenerator<Uint8Array>;
        function oneOf<T>(values: readonly T[]): TestGenerator<T>;
        function array<T>(elem: TestGenerator<T>, opts?: { min?: number; max?: number }): TestGenerator<T[]>;
        function record<T extends Record<string, TestGenerator<unknown>>>(shape: T): TestGenerator<{ [K in keyof T]: T[K] extends TestGenerator<infer U> ? U : never }>;
        function tuple(...gens: TestGenerator<unknown>[]): TestGenerator<unknown[]>;
        function map<T, U>(g: TestGenerator<T>, fn: (value: T) => U): TestGenerator<U>;
        function filter<T>(g: TestGenerator<T>, pred: (value: T) => boolean): TestGenerator<T>;
        function frequency<T>(entries: readonly (readonly [number, TestGenerator<T>])[]): TestGenerator<T>;
        function option<T>(g: TestGenerator<T>, nullProb?: number): TestGenerator<T | null>;
        function dict<V>(keyGen: TestGenerator<string>, valGen: TestGenerator<V>, opts?: { min?: number; max?: number }): TestGenerator<Record<string, V>>;
        function json(opts?: { maxDepth?: number }): TestGenerator<unknown>;
        function edgeInt(): TestGenerator<number>;
        function edgeFloat(): TestGenerator<number>;
        function edgeString(): TestGenerator<string>;
    }

    /** Opaque asymmetric matcher usable anywhere inside deepEqual(), toEqual(), toMatchObject(), or spy assertions. */
    interface TestMatcher {
        readonly __dynaTestMatcher?: true;
    }

    /** Jasmine-style asymmetric matchers evaluated recursively inside deep structural comparisons. */
    namespace match {
        function anything(): TestMatcher;
        function any(ctor: Function): TestMatcher;
        function stringContaining(sub: string): TestMatcher;
        function stringMatching(re: RegExp): TestMatcher;
        function arrayContaining(subset: readonly unknown[]): TestMatcher;
        function objectContaining(partial: Record<string, unknown>): TestMatcher;
        function closeTo(target: number, tol?: number): TestMatcher;
        function predicate(fn: (value: unknown) => boolean, label?: string): TestMatcher;
    }

    /** Assertion matcher for expected thrown or rejected errors. */
    type ErrorMatcher =
        | (new (...args: never[]) => Error)
        | RegExp
        | string
        | { type?: new (...args: never[]) => Error; message?: RegExp | string };

    /** Chainable Jasmine/Jest-style fluent assertion handle with numerical and spy extensions. */
    interface TestExpect {
        readonly not: TestExpect;
        toBe(expected: unknown): void;
        toEqual(expected: unknown): void;
        toStrictEqual(expected: unknown): void;
        toBeCloseTo(expected: number, precisionOrTol?: number): void;
        toBeAllClose(expected: ArrayLike<number>, rtol?: number, atol?: number): void;
        toCompleteWithin(maxMs: number): void;
        toAllocateLessThan(maxBytes: number): void;
        toHaveByteLength(bytes: number): void;
        toStartWithBytes(prefix: ArrayBufferView | ArrayBuffer): void;
        toEndWithBytes(suffix: ArrayBufferView | ArrayBuffer): void;
        toEqualHex(hex: string): void;
        toBeMonotonic(direction?: "asc" | "desc" | "strict-asc" | "strict-desc"): void;
        toHaveMeanCloseTo(expectedMean: number, tol?: number): void;
        toBeValidJSON(): void;
        toBeNaN(): void;
        toBeFinite(): void;
        toBeNull(): void;
        toBeUndefined(): void;
        toBeDefined(): void;
        toBeTruthy(): void;
        toBeFalsy(): void;
        toBeGreaterThan(bound: number): void;
        toBeGreaterThanOrEqual(bound: number): void;
        toBeLessThan(bound: number): void;
        toBeLessThanOrEqual(bound: number): void;
        toBeBetween(lo: number, hi: number): void;
        toBeInstanceOf(ctor: Function): void;
        toBeTypeOf(type: "undefined" | "boolean" | "number" | "string" | "symbol" | "bigint" | "function" | "object"): void;
        toContain(item: unknown): void;
        toContainEqual(item: unknown): void;
        toHaveLength(length: number): void;
        toMatch(pattern: RegExp | string): void;
        toStartWith(prefix: string): void;
        toEndWith(suffix: string): void;
        toHaveProperty(path: string, value?: unknown): void;
        toMatchObject(subset: Record<string, unknown>): void;
        toHaveKeys(keys: readonly string[]): void;
        toBeSorted(compare?: (a: unknown, b: unknown) => number): void;
        toHaveUniqueElements(): void;
        toSatisfy(predicate: (value: unknown) => boolean, label?: string): void;
        toThrow(want?: ErrorMatcher): void;
        toResolve(expected?: unknown): void;
        toReject(want?: ErrorMatcher): void;
        toHaveBeenCalled(): void;
        toHaveBeenCalledTimes(count: number): void;
        toHaveBeenCalledWith(...args: unknown[]): void;
        toHaveBeenLastCalledWith(...args: unknown[]): void;
        toHaveBeenNthCalledWith(nth: number, ...args: unknown[]): void;
    }

    /** Recorded invocation entry on a TestSpy. */
    interface SpyCallRecord {
        args: unknown[];
        thisArg: unknown;
        threw: boolean;
        returnValue: unknown;
        error: unknown;
    }

    /** Jasmine-style callable spy/stub with call recording and chainable .and strategies. */
    interface TestSpy {
        (...args: unknown[]): unknown;
        readonly calls: SpyCallRecord[];
        readonly callCount: number;
        readonly called: boolean;
        readonly and: TestSpy;
        reset(): TestSpy;
        restore(): void;
        calledWith(...args: unknown[]): boolean;
        calledOnceWith(...args: unknown[]): boolean;
        returnValue(val: unknown): TestSpy;
        returnValues(...vals: unknown[]): TestSpy;
        callFake(fn: (...args: unknown[]) => unknown): TestSpy;
        callThrough(): TestSpy;
        throwError(errOrMsg?: unknown): TestSpy;
    }

    /** Deterministic virtual timer clock intercepting setTimeout/setInterval/Date.now. */
    interface TestClock {
        readonly pendingCount: number;
        install(): TestClock;
        uninstall(): void;
        tick(ms: number): number;
        now(): number;
        setTime(ms: number): void;
    }

    /** Per-case assertion handle passed to test, param, and property callbacks. */
    interface TestAssert {
        readonly checks: number;
        readonly failures: number;
        ok(cond: unknown, msg?: string): boolean;
        must(cond: unknown, msg?: string): void;
        eq<T>(got: T, want: T, msg?: string): boolean;
        ne<T>(got: T, notWant: T, msg?: string): boolean;
        deep<T>(got: T, want: T, msg?: string): boolean;
        near(got: number, want: number, tol?: number, msg?: string): boolean;
        gt(got: number, bound: number, msg?: string): boolean;
        gte(got: number, bound: number, msg?: string): boolean;
        lt(got: number, bound: number, msg?: string): boolean;
        lte(got: number, bound: number, msg?: string): boolean;
        match(str: string, re: RegExp, msg?: string): boolean;
        throws(fn: () => unknown, want?: ErrorMatcher, msg?: string): boolean;
        rejects(promiseOrFn: Promise<unknown> | (() => Promise<unknown>), want?: ErrorMatcher, msg?: string): Promise<boolean>;
        skip(reason?: string): never;
        expect(actual: unknown): TestExpect;
        soft(actual: unknown): TestExpect;
    }

    /** Options for individual test, param, or property cases. */
    interface TestCaseOptions {
        skip?: boolean | string;
        only?: boolean;
        retries?: number;
        slowMs?: number;
        tags?: readonly string[];
        trials?: number;
        seed?: number;
        shrink?: boolean;
    }

    /** Scoped builder targeting a module, class, or function (Mocha/Jasmine + hierarchical API). */
    interface TestScope {
        cls(className: string, define: (c: TestScope) => void): TestScope;
        describe(name: string, define: (c: TestScope) => void): TestScope;
        context(name: string, define: (c: TestScope) => void): TestScope;
        fn(fnName: string, define: (t: TestScope) => void): TestScope;
        test(name: string, fn: (a: TestAssert) => void | Promise<void>, opts?: TestCaseOptions): TestScope;
        it(name: string, fn: (a: TestAssert) => void | Promise<void>, opts?: TestCaseOptions): TestScope;
        only(name: string, fn: (a: TestAssert) => void | Promise<void>, opts?: TestCaseOptions): TestScope;
        fit(name: string, fn: (a: TestAssert) => void | Promise<void>, opts?: TestCaseOptions): TestScope;
        xit(name: string, fn?: (a: TestAssert) => void | Promise<void>): TestScope;
        pending(name: string): TestScope;
        param<T>(name: string, rows: readonly T[], fn: (a: TestAssert, row: T, index: number) => void | Promise<void>, opts?: TestCaseOptions): TestScope;
        property<T>(name: string, opts: TestCaseOptions, gens: readonly TestGenerator<T>[], fn: (a: TestAssert, ...values: T[]) => void | Promise<void>): TestScope;
        before(fn: () => void | Promise<void>): TestScope;
        beforeAll(fn: () => void | Promise<void>): TestScope;
        after(fn: () => void | Promise<void>): TestScope;
        afterAll(fn: () => void | Promise<void>): TestScope;
        beforeEach(fn: () => void | Promise<void>): TestScope;
        afterEach(fn: () => void | Promise<void>): TestScope;
    }

    /** Summary returned by TestSuite.run(). */
    interface TestRunSummary {
        module?: string;
        passed?: number;
        failed?: number;
        skipped?: number;
        checks?: number;
        durationMs?: number;
        listed?: boolean;
    }

    /** Root module-level test suite with hierarchical class/function targeting. */
    interface TestSuite extends TestScope {
        run(): TestRunSummary;
    }

    /** Command definition for stateful model-based verification. */
    interface StateMachineCommand<S, M> {
        name: string;
        run(sut: S, model: M, rng: TestRng, a: TestAssert): void;
    }

    /** Built-in adversarial, boundary, differential, stateful, prototype, and leak verifiers. */
    namespace verify {
        function hostileArgs(a: TestAssert, fn: (arg: unknown) => unknown): void;
        function boundaries<T>(a: TestAssert, edges: readonly T[], fn: (edge: T, index: number) => void): void;
        function differential<T, R>(a: TestAssert, opts: {
            impl: (input: T) => R;
            oracle: (input: T) => R;
            gen: TestGenerator<T>;
            trials?: number;
            seed?: number;
            shrink?: boolean;
            compare?: (got: R, want: R) => boolean;
        }): void;
        function stateMachine<S, M>(a: TestAssert, opts: {
            create: () => S;
            model: () => M;
            commands: readonly StateMachineCommand<S, M>[];
            trials?: number;
            steps?: number;
            seed?: number;
            invariant?: (sut: S, model: M, a: TestAssert) => void;
        }): void;
        function prototypeIntegrity(a: TestAssert, fn: () => void): void;
        function noLeak(a: TestAssert, fn: () => void, opts?: { warmup?: number; iters?: number; maxGrowthBytes?: number }): void;
        function roundtrip<T, E>(a: TestAssert, opts: {
            encode: (value: T) => E;
            decode: (encoded: E) => T;
            gen: TestGenerator<T>;
            trials?: number;
            seed?: number;
            compare?: (got: T, want: T) => boolean;
        }): void;
        function idempotent<T>(a: TestAssert, opts: {
            fn: (value: T) => T;
            gen: TestGenerator<T>;
            trials?: number;
            seed?: number;
        }): void;
        function order<T>(a: TestAssert, opts: {
            compare: (a: T, b: T) => number;
            gen: TestGenerator<T>;
            trials?: number;
            seed?: number;
        }): void;
        function metamorphic<T, R>(a: TestAssert, opts: {
            fn: (input: T) => R;
            transform: (input: T) => T;
            relate: (y1: R, y2: R, x1: T, x2: T) => boolean;
            gen: TestGenerator<T>;
            trials?: number;
            seed?: number;
        }): void;
        function rejectsAll(a: TestAssert, fn: (input: unknown) => unknown, badInputs: readonly unknown[], want?: ErrorMatcher): void;
    }

    /** Task specification for runParallel(). */
    interface ParallelTaskSpec {
        id?: string;
        file: string;
        target?: string;
        flags?: readonly string[];
        args?: readonly string[];
        bin?: string;
        timeoutMs?: number;
        isolation?: "parallel" | "net" | "solo";
        env?: Record<string, string>;
    }

    /** Per-task outcome returned by runParallel(). */
    interface ParallelTaskResult {
        id: string;
        file: string;
        target: string | null;
        ok: boolean;
        code: number;
        signal: number;
        timedOut: boolean;
        durationMs: number;
        cpuMs: number;
        maxRssBytes: number;
        stdout: string;
        stderr: string;
        truncated: boolean;
    }

    /** Aggregate report returned by runParallel(). */
    interface ParallelRunReport {
        total: number;
        passed: number;
        failed: number;
        timedOut: number;
        durationMs: number;
        results: ParallelTaskResult[];
    }

    /** Options for runParallel(). */
    interface ParallelRunOptions {
        jobs?: number;
        timeoutMs?: number;
        bail?: boolean;
        bin?: string;
        onResult?: (result: ParallelTaskResult) => void;
    }

    /** Creates a module-level test suite addressed as module, module#Class.fn, or module.fn. */
    function describeModule(moduleName: string): TestSuite;
    /** Alias for describeModule(). */
    function suite(moduleName: string): TestSuite;
    /** Structural deep equality with cycle detection, asymmetric matchers, and TypedArray fast path. */
    function deepEqual(a: unknown, b: unknown): boolean;
    /** Standalone fluent assertion builder (throws on failure). */
    function expect(actual: unknown): TestExpect;
    /** Creates a callable Jasmine-style spy/stub. */
    function spy(impl?: (...args: unknown[]) => unknown): TestSpy;
    /** Replaces obj[method] with a TestSpy that can be restored via .restore(). */
    function spyOn(obj: Record<string, unknown>, method: string): TestSpy;
    /** Creates a deterministic virtual timer clock. */
    function createClock(startMs?: number): TestClock;
    /** Runs test files or function targets in an isolated C17 parallel process pool with wave scheduling and RSS/CPU accounting. */
    function runParallel(tasks: readonly (string | ParallelTaskSpec)[], opts?: ParallelRunOptions): ParallelRunReport;
}
