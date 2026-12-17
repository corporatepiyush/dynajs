// tests/types/smtp: compile-time contract of src/modules/smtp/smtp.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { SmtpClient } from "dyna:smtp";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const c = new SmtpClient({ host: "h", tls: "none" });
c.send({ from: "a@b.c", to: "d@e.f", data: "Subject: x\r\n\r\ny" });
c.send({ from: "a@b.c", to: ["d@e.f"], data: new Uint8Array(4), bdat: true });
c.send({ from: "a@b.c", to: "d@e.f", data: new Int16Array(2) });
c.send({ from: "a@b.c", to: "d@e.f", data: new SharedArrayBuffer(4) });
// @ts-expect-error a DataView is TypeError
c.send({ from: "a@b.c", to: "d@e.f", data: new DataView(new ArrayBuffer(4)) });
// @ts-expect-error a number is TypeError
c.send({ from: "a@b.c", to: "d@e.f", data: 5 });
