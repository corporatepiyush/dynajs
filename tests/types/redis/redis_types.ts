// tests/types/redis: compile-time contract of src/modules/redis/redis.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_redis_probe.js.
import { Redis } from "dyna:redis";
import type { RedisArg } from "dyna:redis";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const r = new Redis({ host: "127.0.0.1" });
r.command("SET", "k", "v", 5, 7n, new Uint8Array(2), new Int16Array(1), new DataView(new ArrayBuffer(2)), new ArrayBuffer(2), new SharedArrayBuffer(2));
r.pipeline([["SET", "k", new Uint8Array(1)], ["GET", "k"]]);
// @ts-expect-error a Symbol cannot be converted to text (TypeError)
r.command("SET", "k", Symbol("s"));
// @ts-expect-error a Symbol cannot be converted to text (TypeError)
r.pipeline([["SET", "k", Symbol("s")]]);
assert<Eq<RedisArg, string | number | bigint | AllowSharedBufferSource>>();
