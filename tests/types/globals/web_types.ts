// tests/types/globals: compile-time contract of the web globals, Lens, timers and transfer lists in src/types/globals.d.ts (tsc --strict --noEmit against dynajs.d.ts); @ts-expect-error lines must stay errors.
export {};

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

interface User { name: string; age: number }
declare const user: User;

const nameLens = Lens.prop<User, "name">("name");
assert<Eq<typeof nameLens, Lens<User, string>>>();
const viewed = Lens.view(nameLens, user);
assert<Eq<typeof viewed, string | undefined>>();
const renamed = Lens.set(nameLens, "z", user);
assert<Eq<typeof renamed, User>>();
const olded = nameLens.over((n) => n + "!", user);
assert<Eq<typeof olded, User>>();
const ctx: Lens<User, number> = Lens.prop("age");
void ctx;
const untyped = Lens.prop("whatever");
assert<Eq<typeof untyped, Lens<unknown, unknown>>>();
const idx = Lens.index<number[]>(1);
assert<Eq<typeof idx, Lens<number[], number>>>();
const deep = Lens.path<User, string>("a.b.c");
const deep2 = Lens.path(["a", 0, "c"]);
void deep; void deep2;
const custom = new Lens((s: User) => s.age, (v: number, s: User) => ({ ...s, age: v }));
assert<Eq<typeof custom, Lens<User, number>>>();
// @ts-expect-error the setter value must be the focus type (string), not a number
Lens.set(nameLens, 1, user);
// @ts-expect-error "nope" is not a key of User when S is given
Lens.prop<User, "nope">("nope");
Lens.path([Symbol.iterator]);

setTimeout((a: number, b: string) => void (a + b.length), 10, 1, "x");
setTimeout(() => {});
setInterval((tag: string) => void tag, 5, "t");
clearTimeout(setTimeout(() => {}, 1));
clearTimeout(undefined);
clearInterval(null);
clearTimeout({});
clearInterval("not an id");
// @ts-expect-error the extra arguments must match the callback parameters
setTimeout((a: number) => void a, 10, "not a number");
// @ts-expect-error missing callback argument
setTimeout((a: number) => void a, 10);
// @ts-expect-error the callback must be a function (TypeError at run time)
setTimeout("code()", 10);

const ab = new ArrayBuffer(8);
structuredClone({ ab }, { transfer: [ab] });
structuredClone(1, { transfer: new Set([ab]) });
structuredClone(new ReadableStream(), { transfer: [new ReadableStream()] });
// @ts-expect-error a view is not transferable here (DataCloneError): transfer its buffer
structuredClone(new Uint8Array(4), { transfer: [new Uint8Array(4)] });
// @ts-expect-error a plain object is not transferable
structuredClone(1, { transfer: [{}] });

declare const worker: Worker;
worker.postMessage({ any: "thing" });
worker.postMessage(ab, [ab]);
worker.postMessage(new Uint8Array(2), [new Uint8Array(2)]);
worker.postMessage(1, [new ReadableStream(), new WritableStream(), new TransformStream()]);
// @ts-expect-error the transfer list is an array, not an options bag (TypeError)
worker.postMessage(1, { transfer: [ab] });
// @ts-expect-error a plain object is not transferable
worker.postMessage(1, [{}]);
new Worker("./w.js");
new Worker("./w.js", { anything: 1 });

const td = new TextDecoder();
td.decode(new Uint8Array(1));
td.decode(new DataView(new ArrayBuffer(1)));
td.decode(new Uint16Array(1));
td.decode(new SharedArrayBuffer(1));
td.decode(ab);
td.decode();
// @ts-expect-error a string is not a BufferSource (TypeError)
td.decode("text");

new Blob([new Uint16Array(1), "s", new Blob([]), ab, new DataView(ab)]);
new File([new Uint8Array(1), "s"], "n.txt");
new File(undefined, "n.txt");
// @ts-expect-error fileBits is a sequence of parts, a string is a TypeError
new File("abc", "n.txt");
new Blob(new Set(["a"]));
// @ts-expect-error blobParts is a sequence, not a string
new Blob("abc");
const fd = new FormData();
fd.append("a", "x");
fd.append("a", new Uint8Array(1), "n.bin");
fd.append("a", new Blob([]));
fd.set("a", ab);
fd.append("a", new Uint16Array(1));
fd.append("a", new DataView(ab));
fd.append("a", new SharedArrayBuffer(1));
const entry = fd.get("a");
assert<Eq<typeof entry, string | File | ArrayBufferView | ArrayBuffer | SharedArrayBuffer | null>>();

const sig = new AbortController().signal;
sig.addEventListener("abort", () => {});
sig.addEventListener("abort", { handleEvent(ev) { void ev.target.aborted; } }, { once: true, signal: sig });
sig.removeEventListener("abort", null, { capture: true });
// @ts-expect-error a listener is a function or an object with handleEvent
sig.addEventListener("abort", 5);
declare const reader: FileReader;
reader.addEventListener("load", (ev) => void ev.loaded, { once: true });
reader.addEventListener("load", { handleEvent(ev) { void ev.target.readyState; } });

new CompressionStream("gzip").writable.getWriter().write(new Uint8Array(1));
new TextDecoderStream().writable.getWriter().write(new DataView(ab));
// @ts-expect-error a string is not a BufferSource chunk
new CompressionStream("gzip").writable.getWriter().write("text");

const settled = Promise.allKeyed({ a: Promise.resolve(1), b: "x" });
assert<Eq<typeof settled, Promise<{ a: number; b: string }>>>();
// @ts-expect-error a primitive rejects at run time
Promise.allKeyed(5);

const se = new SuppressedError(1, 2, "m");
const seErr: unknown = se.error;
void seErr;
