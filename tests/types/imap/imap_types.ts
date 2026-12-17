// tests/types/imap: compile-time contract of src/modules/imap/imap.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors, each one a runtime TypeError/RangeError/SyntaxError proven by tests/types/test_types_runtime_probe.js.
import { ImapClient } from "dyna:imap";
import type { ImapMessage, ImapValue, ImapBodyPart } from "dyna:imap";
type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const c = new ImapClient({ host: "h", tls: "none" });
c.append("INBOX", "From: a\r\n\r\nx");
c.append("INBOX", new Uint8Array(4), { flags: ["\\Seen"], binary: true });
c.append("INBOX", new Int16Array(2));
c.append("INBOX", new ArrayBuffer(4));
c.append("INBOX", new SharedArrayBuffer(4));
// @ts-expect-error a DataView is TypeError
c.append("INBOX", new DataView(new ArrayBuffer(4)));
// @ts-expect-error a number is TypeError
c.append("INBOX", 5);
// @ts-expect-error an Array is TypeError
c.append("INBOX", [1]);
declare const m: ImapMessage;
const x = m.extra?.["X-GM-LABELS"];
assert<Eq<typeof x, ImapValue | undefined>>();
if (Array.isArray(x)) x.length.toFixed();
else if (x instanceof Uint8Array) x.byteLength.toFixed();
else if (typeof x === "string") x.toUpperCase();
// @ts-expect-error an extra value is never a boolean or a plain object
const bad: ImapValue = true;
declare const part: ImapBodyPart;
assert<Eq<typeof part.params, Record<string, string>>>();
void bad;
