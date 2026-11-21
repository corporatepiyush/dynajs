// tests/types/file: compile-time contract of src/modules/file/file.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { Path, PathLike, readFile, writeFile, WriteFileOptions, Watcher, WatchEvent, WatchEventKind, async as fa } from "dyna:file";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

async function main() {
    const p: PathLike = "a.txt";
    const q: PathLike = new Path("/tmp", "x");
    const s = readFile(p);
    assert<Eq<typeof s, string>>();
    const b = readFile(q, { bytes: true });
    assert<Eq<typeof b, Uint8Array>>();
    const either = readFile(p, { bytes: Math.random() > 0.5 });
    assert<Eq<typeof either, string | Uint8Array>>();
    const as = await fa.readFile(p, { bytes: true });
    assert<Eq<typeof as, Uint8Array>>();
    const o: WriteFileOptions = { atomic: true };
    writeFile(p, "x", o);
    // @ts-expect-error a path is a Path or a string
    readFile(42);
    // @ts-expect-error unknown writeFile option
    writeFile(p, "x", { sync: true });
    const w = new Watcher(".", { recursive: true, ignore: ["*.tmp"] });
    w.start((ev: WatchEvent) => { const k: WatchEventKind = ev.kind; void k; });
    for await (const ev of w) assert<Eq<typeof ev.kind, WatchEventKind>>();
    // @ts-expect-error watcher kinds are a closed set
    const bad: WatchEventKind = "rename";
    void bad;
}
void main;
