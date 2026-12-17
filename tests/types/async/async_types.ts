// tests/types/async: compile-time contract of src/modules/async/async.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Queue, Channel, Semaphore, debounce, throttle, retry, RetryOptions, RateLimited, offload, pmap } from "dyna:async";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

async function main() {
    const q = new Queue<number>(4);
    q.push(1).push(2);
    // @ts-expect-error Queue<number> takes numbers
    q.push("x");
    const head = q.shift();
    assert<Eq<typeof head, number | undefined>>();
    const loose = new Queue();
    assert<Eq<ReturnType<typeof loose.shift>, unknown>>();

    const ch = new Channel<string>();
    const r = await ch.recv();
    if (!r.done) r.value.toUpperCase();
    for await (const s of ch) s.toUpperCase();

    const sem = new Semaphore(2);
    const n = await sem.run((a: number, b: string) => a + b.length, 1, "xy");
    assert<Eq<typeof n, number>>();
    // @ts-expect-error run's arguments follow fn's parameters
    sem.run((a: number) => a, "no");

    const d = debounce((x: number, y: string) => {}, 10);
    d(1, "a"); d.cancel(); d.pending();
    assert<Eq<typeof d, RateLimited<[x: number, y: string]>>>();
    // @ts-expect-error debounced keeps fn's parameters
    d("a", 1);
    throttle(() => {}, 5)();

    const o: RetryOptions = { retries: 2, backoffMs: 10, factor: 2, onRetry: (e, i) => {} };
    const v = await retry(async () => 5, o);
    assert<Eq<typeof v, number>>();
    // @ts-expect-error unknown retry option
    retry(() => 1, { tries: 2 });
    const out = await pmap([1, 2], async (x) => String(x), { concurrency: 2 });
    assert<Eq<typeof out, string[]>>();
    const len = await offload((s: string) => s.length, "abc");
    assert<Eq<typeof len, number>>();
}
void main;
