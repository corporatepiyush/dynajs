// covers: contract dyna:compress.lz4Unframe -- parsers on generated valid, damaged and unstructured input, built in batches
import { suite } from "../lib/kit.js";
import { sanScale } from "../lib/parametric.js";
import { parserCase, cat, enc, json, le, len, rbytes } from "../lib/grammar.js";
import * as Z from "dyna:compress";
import * as H from "dyna:hash";

const t = suite("compress-parsers-worst-case-lz4Unframe");

// input grammars
const payload = (r) => (r.bool(3) ? new Uint8Array(r.pick([0, 1, 1000, 65536])).fill(r.int(256)) : r.bool() ? rbytes(r, r.int(200)) : enc(json(r).repeat(1 + r.int(20))));
const lz4block = (r) => cat(...r.times(1 + r.int(4), () => { const lit = r.int(14), m = r.int(14); return cat([(lit << 4) | m], rbytes(r, lit), le(r.pick([0, 1, lit, 65535]), 2)); }), [0x50], rbytes(r, 5));
const snappy = (r) => { const lit = 1 + r.int(50); return cat([r.pick([lit, lit + 4, 0, 255]) & 127], [(lit - 1) << 2], rbytes(r, lit), r.bool() ? [1 | (r.int(8) << 2), r.int(lit + 2)] : []); };
const tarEntry = (r) => { const data = rbytes(r, r.pick([0, 1, 511, 512, 513])), h = new Uint8Array(512), put = (s, at) => h.set(enc(s), at); put(r.pick(["a", "dir/b", "../x", "/abs", "é", "a".repeat(99)]), 0); put("0000644\0", 100); put("0000000\0", 108); put("0000000\0", 116); put(data.length.toString(8).padStart(11, "0") + "\0", 124); put("00000000000\0", 136); h[156] = r.pick([48, 48, 48, 53, 50, 49, 120, 103, 76, 0]); put("ustar\0" + "00", 257); h.fill(32, 148, 156); put(h.reduce((a, b) => a + b, 0).toString(8).padStart(6, "0") + "\0 ", 148); return cat(h, data, new Uint8Array((512 - (data.length % 512)) % 512)); };
const tar = (r) => cat(...r.times(r.int(3), () => tarEntry(r)), new Uint8Array(r.pick([0, 512, 1024, 1024])));
const zip = (r) => { const files = r.times(r.int(3), () => { const name = enc(r.pick(["a", "b/c", "../x", "/y", "é", ""])), data = payload(r).subarray(0, 100), method = r.pick([0, 8]), packed = method ? Z.deflate(data) : data, crc = H.crc32(data); return { name, data, method, packed, crc }; }); let at = 0; const local = [], central = []; for (const f of files) { const head = cat(le(0x04034b50, 4), le(20, 2), le(0x800, 2), le(f.method, 2), le(0, 4), le(f.crc, 4), le(f.packed.length, 4), le(f.data.length, 4), le(f.name.length, 2), le(0, 2), f.name, f.packed); central.push(cat(le(0x02014b50, 4), le(20, 2), le(20, 2), le(0x800, 2), le(f.method, 2), le(0, 4), le(f.crc, 4), le(f.packed.length, 4), le(f.data.length, 4), le(f.name.length, 2), le(0, 8), le(0, 4), le(at, 4), f.name)); local.push(head); at += head.length; } const dir = cat(...central); return cat(...local, dir, le(0x06054b50, 4), le(0, 4), le(files.length, 2), le(files.length, 2), le(dir.length, 4), le(at, 4), le(0, 2)); };
const z = (f) => (r) => f(payload(r));

parserCase(t, "compress.lz4Unframe", "bytes", sanScale(10000, 1000), 1000, (r) => cat([0x04, 0x22, 0x4d, 0x18, r.pick([0x40, 0x60, 0x70, 0]), r.pick([0x40, 0x70, 0]), r.int(256)], le(len(r), 4), lz4block(r), le(0, 4)), (v) => Z.lz4Unframe(v, { maxOutputBytes: 1 << 20 }));

await t.run();
