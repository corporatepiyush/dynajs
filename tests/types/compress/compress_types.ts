// tests/types/compress: compile-time contract of src/modules/compress/compress.d.ts (tsc --strict --noEmit); @ts-expect-error lines must stay errors.
import { gunzip, unzstd, inflate, gzip, Compressor, DecompressOptions, InflateOptions } from "dyna:compress";

type Eq<A, B> = (<X>() => X extends A ? 1 : 2) extends (<X>() => X extends B ? 1 : 2) ? true : false;
declare function assert<T extends true>(): void;

const z = gzip("abc", 6);
const s = gunzip(z, { asString: true });
assert<Eq<typeof s, string>>();
const b = gunzip(z);
assert<Eq<typeof b, Uint8Array>>();
const b2 = unzstd(z, { maxOutputBytes: 1024 });
assert<Eq<typeof b2, Uint8Array>>();
const flag: DecompressOptions = { asString: Math.random() > 0.5 };
const either = unzstd(z, flag);
assert<Eq<typeof either, Uint8Array | string>>();
const io: InflateOptions = { format: "zlib", asString: true };
const t = inflate(z, { format: "zlib", asString: true });
assert<Eq<typeof t, string>>();
// @ts-expect-error format is "raw" | "zlib"
inflate(z, { format: "gzip" });
const c = new Compressor({ algo: "zstd", level: 3 });
const d = c.decompress(c.compress("x"), { asString: true });
assert<Eq<typeof d, string>>();
// @ts-expect-error unknown codec
new Compressor({ algo: "lzma" });
void io;
