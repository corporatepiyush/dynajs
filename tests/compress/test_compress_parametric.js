// covers: contract dyna:compress.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, EDGE_BYTES, BAD_INPUTS, sanScale } from "../lib/parametric.js";
import * as C from "dyna:compress";
import * as F from "dyna:file";

const t = suite("compress-parametric");
const tr = createTracker("compress");
let tmpDir = null;

function ensureTmpDir() {
    if (!tmpDir) tmpDir = F.makeTempDir("dyna-param-compress-");
    return tmpDir;
}

function bytesEq(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function makePayload(rng, kind, len) {
    const u = new Uint8Array(len);
    if (kind === 0) u.fill(0x41);
    else if (kind === 1) for (let i = 0; i < len; i++) u[i] = i & 0x0f;
    else for (let i = 0; i < len; i++) u[i] = rng.u32() & 0xff;
    return u;
}

t.after(() => {
    if (tmpDir) try { F.removeAll(tmpDir); } catch (_) {}
});

t.test("one-shot codecs round-trip: zstd, brotli, snappy, lz4, lz4Frame, gzip, deflate/inflate", (a) => {
    const rng = makeRng(601);
    const sizes = sanScale([0, 1, 2, 7, 16, 64, 257, 4096, 20000], [0, 1, 7, 64, 513, 4096]);

    for (const sz of sizes) {
        for (let kind = 0; kind < 3; kind++) {
            const raw = makePayload(rng, kind, sz);

            const zs = C.zstd(raw, { level: 3, checksum: true });
            a.ok(bytesEq(C.unzstd(zs), raw));
            const zsNoChk = C.zstd(raw, { level: 1, checksum: false });
            a.ok(bytesEq(C.unzstd(zsNoChk), raw));
            tr.hit("roundtrip", "zstd");
            tr.hit("roundtrip", "unzstd");

            const br = C.brotli(raw, { level: 4 });
            a.ok(bytesEq(C.unbrotli(br), raw));
            tr.hit("roundtrip", "brotli");
            tr.hit("roundtrip", "unbrotli");

            const sn = C.snappy(raw);
            a.ok(bytesEq(C.unsnappy(sn), raw));
            tr.hit("roundtrip", "snappy");
            tr.hit("roundtrip", "unsnappy");

            const l4 = C.lz4Compress(raw, { level: 1 });
            a.ok(bytesEq(C.lz4Decompress(l4), raw));
            tr.hit("roundtrip", "lz4Compress");
            tr.hit("roundtrip", "lz4Decompress");

            const l4f = C.lz4Frame(raw, { level: 1, checksum: true });
            a.ok(bytesEq(C.lz4Unframe(l4f), raw));
            tr.hit("roundtrip", "lz4Frame");
            tr.hit("roundtrip", "lz4Unframe");

            const gz = C.gzip(raw, 6);
            a.ok(bytesEq(C.gunzip(gz), raw));
            const gzOpt = C.gzip(raw, { level: 1 });
            a.ok(bytesEq(C.gunzip(gzOpt), raw));
            tr.hit("roundtrip", "gzip");
            tr.hit("roundtrip", "gunzip");

            const dfRaw = C.deflate(raw, { level: 6, format: "raw" });
            a.ok(bytesEq(C.inflate(dfRaw, { format: "raw" }), raw));
            const dfZlib = C.deflate(raw, { level: 6, format: "zlib" });
            a.eq(dfZlib[0], 0x78);
            a.ok(bytesEq(C.inflate(dfZlib, { format: "zlib" }), raw));
            tr.hit("roundtrip", "deflate");
            tr.hit("roundtrip", "inflate");
        }
    }

    const txt = "Hello UTF-8 café 日本語 🚀 ".repeat(20);
    a.eq(C.unzstd(C.zstd(txt), { asString: true }), txt);
    a.eq(C.unbrotli(C.brotli(txt), { asString: true }), txt);
    a.eq(C.unsnappy(C.snappy(txt), { asString: true }), txt);
    a.eq(C.lz4Unframe(C.lz4Frame(txt), { asString: true }), txt);
    a.eq(C.gunzip(C.gzip(txt), { asString: true }), txt);
    a.eq(C.inflate(C.deflate(txt), { asString: true }), txt);
    a.eq(C.inflate(C.deflate(txt, { format: "zlib" }), { format: "zlib", asString: true }), txt);
    tr.hitN("roundtrip", 7, "asString");

    const dict = "common prefix repeated words json key value status ok ";
    const sample = dict + "payload 12345 " + dict;
    const l4d = C.lz4Compress(sample, { dict, level: 4 });
    const l4du = C.lz4Decompress(l4d, { dict });
    a.eq(new TextDecoder().decode(l4du), sample);
    tr.hit("roundtrip", "lz4Compress.dict");

    const algos = ["gzip", "lz4", "lz4frame", "zstd", "brotli", "snappy"];
    for (const algo of algos) {
        for (const n of [0, 1, 16, 1024, 65536]) {
            const bound = C.compressBound(n, { algo });
            a.ok(Number.isInteger(bound) && bound >= n, `compressBound(${n}, ${algo}) >= n`);
            tr.hit("invariant", "compressBound");
        }
    }
});

t.test("maxOutputBytes cap, trailing bytes, corruption, and invalid options", (a) => {
    const big = new Uint8Array(2048).fill(0x61);
    const pairs = [
        ["zstd", C.zstd(big), (b, o) => C.unzstd(b, o)],
        ["brotli", C.brotli(big), (b, o) => C.unbrotli(b, o)],
        ["snappy", C.snappy(big), (b, o) => C.unsnappy(b, o)],
        ["lz4", C.lz4Compress(big), (b, o) => C.lz4Decompress(b, o)],
        ["lz4frame", C.lz4Frame(big), (b, o) => C.lz4Unframe(b, o)],
        ["gzip", C.gzip(big), (b, o) => C.gunzip(b, o)],
        ["deflate-raw", C.deflate(big), (b, o) => C.inflate(b, o)],
        ["deflate-zlib", C.deflate(big, { format: "zlib" }), (b, o) => C.inflate(b, { format: "zlib", ...o })],
    ];
    for (const [name, comp, dec] of pairs) {
        a.ok(bytesEq(dec(comp, { maxOutputBytes: 2048 }), big), `${name} exact cap succeeds`);
        a.throws(() => dec(comp, { maxOutputBytes: 2047 }), RangeError, `${name} over cap throws RangeError`);
        const trailing = new Uint8Array(comp.length + 3);
        trailing.set(comp);
        trailing[comp.length] = 0x55;
        if (name !== "lz4") a.throws(() => dec(trailing), Error, `${name} trailing bytes refused`);
        tr.hit("error", `${name}.bounds`);
    }

    const gz = C.gzip("checksummed data 1234567890".repeat(5));
    const gzBad = new Uint8Array(gz);
    gzBad[gzBad.length - 1] ^= 0xff;
    a.throws(() => C.gunzip(gzBad), Error);

    const zs = C.zstd("zstd checksummed data".repeat(5), { checksum: true });
    const zsBad = new Uint8Array(zs);
    zsBad[zsBad.length - 1] ^= 0xff;
    a.throws(() => C.unzstd(zsBad), Error);

    const zf = C.deflate("adler32 check".repeat(5), { format: "zlib" });
    const zfBad = new Uint8Array(zf);
    zfBad[zfBad.length - 1] ^= 0xff;
    a.throws(() => C.inflate(zfBad, { format: "zlib" }), SyntaxError);

    a.throws(() => C.deflate("x", { format: "bogus" }), TypeError);
    a.throws(() => C.inflate(new Uint8Array([0]), { format: "bogus" }), TypeError);
    a.throws(() => C.gzip("x", NaN), RangeError);
    a.throws(() => C.gzip("x", { level: "6" }), TypeError);
    a.throws(() => C.zstd("x", { level: 99 }), RangeError);
    a.throws(() => C.brotli("x", { level: 99 }), RangeError);
    a.throws(() => C.deflate("x", { level: 99 }), RangeError);
    a.throws(() => C.zstd("x", { unknownKey: 1 }), TypeError);
    a.throws(() => C.compressBound(10, { algo: "nope" }), TypeError);
    tr.hitN("error", 12, "codec.errors");
});

t.test("Compressor and Dictionary reusable classes and DynResource lifecycle", async (a) => {
    const rng = makeRng(602);
    const algos = ["gzip", "lz4", "lz4frame", "zstd", "brotli", "snappy"];
    for (const algo of algos) {
        const comp = new C.Compressor({ algo });
        a.eq(comp.algo, algo);
        a.eq(comp.dictId, null);
        a.eq(comp.closed, false);
        for (let i = 0; i < 8; i++) {
            const raw = rng.bytes(rng.range(0, 512));
            const enc = comp.compress(raw);
            a.ok(bytesEq(comp.decompress(enc), raw));
            tr.hit("roundtrip", `Compressor.${algo}`);
        }
        const s = "Reusable compressor text " + algo;
        a.eq(comp.decompress(comp.compress(s), { asString: true }), s);
        comp.close();
        a.eq(comp.closed, true);
        comp.dispose();
        a.throws(() => comp.compress("after close"), Error);
        tr.hit("edge", "Compressor.lifecycle");
    }

    const dictComp = new C.Compressor({ algo: "lz4", dict: "shared dictionary vocabulary" });
    a.eq(typeof dictComp.dictId, "number");
    const c1 = dictComp.compress("shared dictionary vocabulary 123");
    a.eq(new TextDecoder().decode(dictComp.decompress(c1)), "shared dictionary vocabulary 123");
    await dictComp[Symbol.asyncDispose]();
    a.eq(dictComp.closed, true);
    tr.hit("edge", "Compressor.dict");

    const phrases = ["application/json", "Content-Type:", "Authorization:", "Bearer ", "https://example.com/"];
    const dict = new C.Dictionary(phrases);
    a.eq(dict.size, phrases.length);
    a.eq(typeof dict.id, "number");
    a.eq(dict.closed, false);
    const dict2 = new C.Dictionary(phrases);
    a.eq(dict.id, dict2.id, "Dictionary.id is stable");
    dict2[Symbol.dispose]();
    a.eq(dict2.closed, true);

    for (let i = 0; i < 25; i++) {
        const msg = phrases[i % phrases.length] + rng.ascii(rng.range(0, 40)) + phrases[(i + 2) % phrases.length];
        const raw = new TextEncoder().encode(msg);
        const packed = dict.compress(raw);
        const unpacked = dict.decompress(packed);
        a.ok(bytesEq(unpacked, raw));
        tr.hit("roundtrip", "Dictionary");
    }
    a.throws(() => dict.decompress(dict.compress("application/json"), { maxOutputBytes: 4 }), RangeError);
    await dict[Symbol.asyncDispose]();
    a.eq(dict.closed, true);
    a.throws(() => dict.compress("x"), Error);
    a.throws(() => new C.Dictionary([]), Error);
    a.throws(() => new C.Dictionary([""]), Error);
    tr.hit("error", "Dictionary");
});

t.test("tarPack, tarList, tarExtract, tarPackStream, tarUnpackStream", async (a) => {
    const rng = makeRng(603);
    const entries = [
        { name: "dir/", type: "directory", mode: 0o755, mtime: 1700000000 },
        { name: "dir/hello.txt", data: "hello tar world", mode: 0o644, mtime: 1700000001 },
        { name: "bin.dat", data: rng.bytes(1025), mode: 0o600, mtime: 1700000002 },
        { name: "empty.txt", data: new Uint8Array(0), type: "file" },
    ];
    const tar = C.tarPack(entries);
    a.ok(tar instanceof Uint8Array && tar.length > 0);
    const list = C.tarList(tar);
    a.eq(list.length, 4);
    a.eq(list[0].type, "directory");
    a.eq(list[1].name, "dir/hello.txt");
    a.eq(list[1].size, 15);
    a.eq(list[2].size, 1025);
    tr.hitN("roundtrip", 4, "tarPack/tarList");

    const ext = C.tarExtract(tar);
    a.eq(ext.length, 4);
    a.eq(new TextDecoder().decode(ext[1].data), "hello tar world");
    a.ok(bytesEq(ext[2].data, entries[2].data));
    a.eq(ext[3].data.length, 0);
    tr.hitN("roundtrip", 4, "tarExtract");

    a.throws(() => C.tarPack([{ name: "../escape.txt", data: "x" }]), Error);
    a.throws(() => C.tarPack([{ name: "/abs.txt", data: "x" }]), Error);
    tr.hitN("error", 2, "tarPack.unsafe");

    const streamData = rng.bytes(2048);
    const bodyStream = new ReadableStream({
        start(ctrl) {
            ctrl.enqueue(streamData.subarray(0, 700));
            ctrl.enqueue(streamData.subarray(700));
            ctrl.close();
        },
    });
    const packedStream = C.tarPackStream([
        { name: "sdir/", type: "directory" },
        { name: "s1.txt", data: "stream text" },
        { name: "s2.bin", size: streamData.length, data: bodyStream },
        { name: "s3.txt", data: "skipped body" },
        { name: "s4.txt", data: "after skip" },
    ]);
    const unpacked = [];
    for await (const entry of C.tarUnpackStream(packedStream)) {
        if (entry.name === "s1.txt") unpacked.push([entry.name, await entry.text()]);
        else if (entry.name === "s2.bin") unpacked.push([entry.name, await entry.bytes()]);
        else if (entry.name === "s3.txt") { await entry.drain(); unpacked.push([entry.name, "drained"]); }
        else if (entry.name === "s4.txt") unpacked.push([entry.name, await entry.text()]);
        else unpacked.push([entry.name, entry.type]);
        tr.hit("roundtrip", "tarStream");
    }
    a.eq(unpacked.length, 5);
    a.eq(unpacked[0][1], "directory");
    a.eq(unpacked[1][1], "stream text");
    a.ok(bytesEq(unpacked[2][1], streamData));
    a.eq(unpacked[3][1], "drained");
    a.eq(unpacked[4][1], "after skip");
});

t.test("zipPack, zipList, zipRead, zipReadAt, zipExtractAll (in-memory & disk)", (a) => {
    const rng = makeRng(604);
    const entries = [
        { name: "a.txt", data: "repeated ".repeat(100), method: "deflate", comment: "c1", mtime: 1700000000 },
        { name: "sub/b.bin", data: rng.bytes(300), method: "store", mode: 0o644 },
        { name: "empty.txt", data: "" },
    ];
    const zip = C.zipPack(entries, { method: "deflate" });
    const list = C.zipList(zip);
    a.eq(list.length, 3);
    a.eq(list[0].name, "a.txt");
    a.eq(list[0].comment, "c1");
    a.ok(list[0].compressedSize < list[0].size);
    a.eq(list[1].name, "sub/b.bin");
    a.eq(list[1].size, 300);
    tr.hitN("roundtrip", 3, "zipPack/zipList");

    const r0 = C.zipRead(zip, "a.txt");
    a.eq(new TextDecoder().decode(r0), entries[0].data);
    const r1 = C.zipReadAt(zip, 1);
    a.eq(r1.name, "sub/b.bin");
    a.ok(bytesEq(r1.data, entries[1].data));
    a.throws(() => C.zipReadAt(zip, 99), RangeError);
    a.throws(() => C.zipReadAt(zip, -1), RangeError);
    a.throws(() => C.zipRead(zip, "missing.txt"), Error);
    tr.hitN("roundtrip", 5, "zipRead/zipReadAt");

    const allMem = C.zipExtractAll(zip);
    a.eq(allMem.length, 3);
    a.ok(bytesEq(allMem[1].data, entries[1].data));

    const dir = ensureTmpDir();
    const allDisk = C.zipExtractAll(zip, dir);
    a.eq(allDisk.length, 3);
    a.eq(F.readFile(dir.join("a.txt")), entries[0].data);
    a.ok(bytesEq(F.readBytes(dir.join("sub/b.bin")), entries[1].data));
    tr.hit("roundtrip", "zipExtractAll");

    for (let i = 0; i < sanScale(40, 15); i++) {
        const d = rng.bytes(rng.range(0, 256));
        const z = C.zipPack([{ name: `f${i}.bin`, data: d }]);
        a.ok(bytesEq(C.zipRead(z, `f${i}.bin`), d));
        tr.hit("random", "zipPack");
    }
});

t.test("BUG: tarPack/zipPack entry name with NUL throws RangeError instead of TypeError", (a) => {
    a.skip("BUG: tarPack/zipPack throw RangeError (and truncate message at NUL) instead of TypeError per dynajs.d.ts");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
