// tests/types/otp: compile-time contract of src/modules/otp/otp.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { HOTPGenerate, TOTPGenerate, TOTPVerify, HOTPMatch, TOTPMatch, KeyURIBuild, KeyURIParse } from "dyna:otp";
import type { OTPKey, OTPAlgorithm } from "dyna:otp";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

HOTPGenerate(new Uint8Array(20), 0, { digits: 8, algo: "sha256" });
HOTPGenerate("secret", 0);
HOTPGenerate(new ArrayBuffer(20), 0);
HOTPGenerate(new DataView(new ArrayBuffer(20)), 0);
// @ts-expect-error a secret is text or bytes (TypeError)
HOTPGenerate(5, 0);
// @ts-expect-error a secret is text or bytes, never an Array (TypeError)
HOTPGenerate([1], 0);
// @ts-expect-error md5 is refused (TypeError)
HOTPGenerate(new Uint8Array(20), 0, { algo: "md5" });
// @ts-expect-error unknown option keys are TypeError
HOTPGenerate(new Uint8Array(20), 0, { x: 1 });
const a: OTPAlgorithm = "sha512";
TOTPGenerate(new Uint8Array(20), { atSec: 59, period: 30, digits: 6, algo: a });
TOTPVerify(new Uint8Array(20), "123456", { atSec: 59, window: 1 });
const m = HOTPMatch(new Uint8Array(20), 0, "000000", { lookAhead: 2 });
assert<Eq<typeof m, { counter: number; next: number } | null>>();
TOTPMatch(new Uint8Array(20), "000000", { window: 1, drift: 0, lastCounter: 0 });
const uri: string = KeyURIBuild({ secret: new Uint8Array(20), account: "a@b", issuer: "I" });
KeyURIBuild({ type: "hotp", secret: "s", account: "a", counter: 3 });
// @ts-expect-error account is required (TypeError)
KeyURIBuild({ secret: new Uint8Array(20) });
const k: OTPKey = KeyURIParse(uri);
assert<Eq<typeof k.secret, Uint8Array>>();
void k;
