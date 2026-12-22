// tests/types/otp: compile-time contract of src/modules/otp/otp.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_otp_probe.js.
import { hotpGenerate, totpGenerate, totpVerify, hotpMatch, totpMatch, keyURIBuild, keyURIParse } from "dyna:otp";
import type { OTPKey, OTPAlgorithm } from "dyna:otp";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

hotpGenerate(new Uint8Array(20), 0, { digits: 8, algo: "sha256" });
hotpGenerate("secret", 0);
hotpGenerate(new ArrayBuffer(20), 0);
hotpGenerate(new DataView(new ArrayBuffer(20)), 0);
// @ts-expect-error a secret is text or bytes (TypeError)
hotpGenerate(5, 0);
// @ts-expect-error a secret is text or bytes, never an Array (TypeError)
hotpGenerate([1], 0);
// @ts-expect-error md5 is refused (TypeError)
hotpGenerate(new Uint8Array(20), 0, { algo: "md5" });
// @ts-expect-error unknown option keys are TypeError
hotpGenerate(new Uint8Array(20), 0, { x: 1 });
const a: OTPAlgorithm = "sha512";
totpGenerate(new Uint8Array(20), { atSec: 59, period: 30, digits: 6, algo: a });
totpVerify(new Uint8Array(20), "123456", { atSec: 59, window: 1 });
const m = hotpMatch(new Uint8Array(20), 0, "000000", { lookAhead: 2 });
assert<Eq<typeof m, { counter: number; next: number } | null>>();
totpMatch(new Uint8Array(20), "000000", { window: 1, drift: 0, lastCounter: 0 });
const uri: string = keyURIBuild({ secret: new Uint8Array(20), account: "a@b", issuer: "I" });
keyURIBuild({ type: "hotp", secret: "s", account: "a", counter: 3 });
// @ts-expect-error account is required (TypeError)
keyURIBuild({ secret: new Uint8Array(20) });
const k: OTPKey = keyURIParse(uri);
assert<Eq<typeof k.secret, Uint8Array>>();
void k;
