// covers: contract dyna:compress.* -- function-level spec for all codecs, tar/zip archives, WebStreams, Compressor, and Dictionary
import { describeModule, gen, verify } from "dyna:test";
import * as C from "dyna:compress";
import { offload } from "dyna:async";
import { makeTempDir, readBytes, removeAll } from "dyna:file";

const m = describeModule("dyna:compress");

const encoder = new TextEncoder();
const decoder = new TextDecoder();

function bytesFrom(arr) {
    return new Uint8Array(arr);
}

function concatBytes(chunks) {
    let total = 0;
    for (const c of chunks) total += c.length;
    const out = new Uint8Array(total);
    let off = 0;
    for (const c of chunks) {
        out.set(c, off);
        off += c.length;
    }
    return out;
}

function appendTrailingByte(buf) {
    const out = new Uint8Array(buf.length + 1);
    out.set(buf, 0);
    out[buf.length] = 0x5a;
    return out;
}

function flipLastByte(buf) {
    const out = new Uint8Array(buf);
    if (out.length > 0) out[out.length - 1] ^= 0xff;
    return out;
}

function streamFromBytes(bytes, chunkSize = 17) {
    return new ReadableStream({
        start(controller) {
            for (let i = 0; i < bytes.length; i += chunkSize) {
                controller.enqueue(bytes.subarray(i, Math.min(bytes.length, i + chunkSize)));
            }
            controller.close();
        },
    });
}

async function readStreamAll(rs) {
    const reader = rs.getReader();
    const chunks = [];
    while (true) {
        const { value, done } = await reader.read();
        if (done) break;
        chunks.push(value);
    }
    return concatBytes(chunks);
}

const compressiblePayload = encoder.encode("dyna:compress repeatable payload! ".repeat(64));

// ---- One-shot codecs -------------------------------------------------------

m.fn("zstd", (t) => {
    t.it("roundtrips arbitrary byte arrays and strings across levels and checksum modes", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.zstd(b),
            decode: (c) => C.unzstd(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4101,
        });

        const cDefault = C.zstd(compressiblePayload);
        const cNoCsum = C.zstd(compressiblePayload, { level: 3, checksum: false });
        a.expect(cDefault).toStartWithBytes(bytesFrom([0x28, 0xb5, 0x2f, 0xfd]));
        a.expect(cDefault.length).toBeLessThan(compressiblePayload.length);
        a.expect(C.unzstd(cDefault)).toEqual(compressiblePayload);
        a.expect(C.unzstd(cNoCsum)).toEqual(compressiblePayload);
        a.expect(C.unzstd(C.zstd("hello zstd"), { asString: true })).toBe("hello zstd");
    });

    t.it("rejects invalid levels, unknown options, and hostile arguments", (a) => {
        a.expect(() => C.zstd("abc", { level: 0 })).toThrow(RangeError);
        a.expect(() => C.zstd("abc", { level: 23 })).toThrow(RangeError);
        a.expect(() => C.zstd("abc", { bogus: 1 })).toThrow(TypeError);
        a.expect(() => C.zstd("abc", null)).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.zstd(x));
    });
});

m.fn("unzstd", (t) => {
    t.it("enforces maxOutputBytes, rejects truncated/corrupted/trailing-byte frames, and checks hostile args", (a) => {
        const compressed = C.zstd(compressiblePayload);
        a.expect(C.unzstd(compressed, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.unzstd(compressed, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.unzstd(bad), [
            new Uint8Array(0),
            compressed.subarray(0, 4),
            compressed.subarray(0, compressed.length - 2),
            flipLastByte(compressed),
            appendTrailingByte(compressed),
            bytesFrom([0x00, 0x01, 0x02, 0x03]),
        ]);
        verify.hostileArgs(a, (x) => C.unzstd(x));
    });
});

m.fn("brotli", (t) => {
    t.it("roundtrips arbitrary bytes and strings and validates level 0..11", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.brotli(b),
            decode: (c) => C.unbrotli(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4102,
        });

        for (const level of [0, 4, 11]) {
            const c = C.brotli(compressiblePayload, { level });
            a.expect(C.unbrotli(c)).toEqual(compressiblePayload);
        }
        a.expect(C.unbrotli(C.brotli("hello brotli"), { asString: true })).toBe("hello brotli");
        a.expect(() => C.brotli("abc", { level: -1 })).toThrow(RangeError);
        a.expect(() => C.brotli("abc", { level: 12 })).toThrow(RangeError);
        a.expect(() => C.brotli("abc", { bad: true })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.brotli(x));
    });
});

m.fn("unbrotli", (t) => {
    t.it("enforces maxOutputBytes and rejects truncated, trailing, and garbage inputs", (a) => {
        const compressed = C.brotli(compressiblePayload);
        a.expect(C.unbrotli(compressed, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.unbrotli(compressed, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.unbrotli(bad), [
            new Uint8Array(0),
            compressed.subarray(0, Math.max(1, compressed.length - 3)),
            appendTrailingByte(compressed),
            bytesFrom([0xff, 0xff, 0xff, 0xff]),
        ]);
        verify.hostileArgs(a, (x) => C.unbrotli(x));
    });
});

m.fn("snappy", (t) => {
    t.it("roundtrips arbitrary bytes and strings", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.snappy(b),
            decode: (c) => C.unsnappy(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4103,
        });
        a.expect(C.unsnappy(C.snappy("hello snappy"), { asString: true })).toBe("hello snappy");
        verify.hostileArgs(a, (x) => C.snappy(x));
    });
});

m.fn("unsnappy", (t) => {
    t.it("enforces maxOutputBytes and rejects truncated, trailing, and malformed blocks", (a) => {
        const compressed = C.snappy(compressiblePayload);
        a.expect(C.unsnappy(compressed, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.unsnappy(compressed, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.unsnappy(bad), [
            new Uint8Array(0),
            compressed.subarray(0, Math.max(1, compressed.length - 2)),
            appendTrailingByte(compressed),
            bytesFrom([0xff, 0xff, 0xff, 0xff, 0xff]),
        ]);
        verify.hostileArgs(a, (x) => C.unsnappy(x));
    });
});

m.fn("lz4Compress", (t) => {
    t.it("roundtrips raw LZ4 blocks with and without dictionary and across levels", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.lz4Compress(b),
            decode: (c) => C.lz4Decompress(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4104,
        });

        const dict = encoder.encode("common dictionary prefix phrase ".repeat(8));
        const msg = encoder.encode("common dictionary prefix phrase custom tail 12345");
        const cDict = C.lz4Compress(msg, { level: 9, dict });
        a.expect(C.lz4Decompress(cDict, { dict })).toEqual(msg);

        a.expect(() => C.lz4Compress("abc", { bad: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.lz4Compress(x));
    });
});

m.fn("lz4Decompress", (t) => {
    t.it("enforces maxOutputBytes and rejects truncated, trailing, and garbage blocks", (a) => {
        const compressed = C.lz4Compress(compressiblePayload);
        a.expect(C.lz4Decompress(compressed, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.lz4Decompress(compressed, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        a.expect(C.lz4Decompress(new Uint8Array(0))).toHaveByteLength(0);
        verify.rejectsAll(a, (bad) => C.lz4Decompress(bad), [
            compressed.subarray(0, Math.max(1, compressed.length - 3)),
            appendTrailingByte(compressed),
        ]);
        verify.hostileArgs(a, (x) => C.lz4Decompress(x));
    });
});

m.fn("lz4Frame", (t) => {
    t.it("roundtrips LZ4 frames with checksum enabled/disabled and starts with LZ4 magic", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.lz4Frame(b),
            decode: (c) => C.lz4Unframe(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4105,
        });

        const f1 = C.lz4Frame(compressiblePayload, { level: 6, checksum: true });
        const f2 = C.lz4Frame(compressiblePayload, { level: 1, checksum: false });
        a.expect(f1).toStartWithBytes(bytesFrom([0x04, 0x22, 0x4d, 0x18]));
        a.expect(C.lz4Unframe(f1)).toEqual(compressiblePayload);
        a.expect(C.lz4Unframe(f2)).toEqual(compressiblePayload);
        a.expect(C.lz4Unframe(C.lz4Frame("hello lz4frame"), { asString: true })).toBe("hello lz4frame");
        verify.hostileArgs(a, (x) => C.lz4Frame(x));
    });
});

m.fn("lz4Unframe", (t) => {
    t.it("enforces maxOutputBytes and rejects bad checksum, truncation, and trailing bytes", (a) => {
        const frame = C.lz4Frame(compressiblePayload, { checksum: true });
        a.expect(C.lz4Unframe(frame, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.lz4Unframe(frame, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.lz4Unframe(bad), [
            new Uint8Array(0),
            frame.subarray(0, 6),
            flipLastByte(frame),
            appendTrailingByte(frame),
            bytesFrom([0x00, 0x00, 0x00, 0x00]),
        ]);
        verify.hostileArgs(a, (x) => C.lz4Unframe(x));
    });
});

m.fn("gzip", (t) => {
    t.it("roundtrips RFC 1952 gzip across positional and option-bag levels and starts with 0x1f 0x8b", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.gzip(b),
            decode: (c) => C.gunzip(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4106,
        });

        for (const lvl of [1, 5, 6, 9, 0, -3, 99]) {
            const gPos = C.gzip(compressiblePayload, lvl);
            a.expect(gPos).toStartWithBytes(bytesFrom([0x1f, 0x8b]));
            a.expect(C.gunzip(gPos)).toEqual(compressiblePayload);
        }
        a.expect(() => C.gzip(compressiblePayload, NaN)).toThrow(RangeError);
        const gOpt = C.gzip(compressiblePayload, { level: 9 });
        a.expect(C.gunzip(gOpt)).toEqual(compressiblePayload);
        a.expect(C.gunzip(C.gzip("hello gzip"), { asString: true })).toBe("hello gzip");

        a.expect(() => C.gzip("abc", { level: "fast" })).toThrow(TypeError);
        a.expect(() => C.gzip("abc", { bad: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.gzip(x));
    });
});

m.fn("gunzip", (t) => {
    t.it("enforces maxOutputBytes and rejects CRC/ISIZE corruption, truncation, and trailing bytes", (a) => {
        const gz = C.gzip(compressiblePayload);
        a.expect(C.gunzip(gz, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.gunzip(gz, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.gunzip(bad), [
            new Uint8Array(0),
            gz.subarray(0, 10),
            gz.subarray(0, gz.length - 1),
            flipLastByte(gz),
            appendTrailingByte(gz),
        ]);
        verify.hostileArgs(a, (x) => C.gunzip(x));
    });
});

m.fn("deflate", (t) => {
    t.it("roundtrips both raw RFC 1951 and zlib RFC 1950 formats across levels 1..12", (a) => {
        verify.roundtrip(a, {
            encode: (b) => C.deflate(b),
            decode: (c) => C.inflate(c),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 40,
            seed: 4107,
        });
        verify.roundtrip(a, {
            encode: (b) => C.deflate(b, { format: "zlib", level: 6 }),
            decode: (c) => C.inflate(c, { format: "zlib" }),
            gen: gen.bytes({ min: 0, max: 2048 }),
            trials: 30,
            seed: 4108,
        });

        const z1 = C.deflate(compressiblePayload, { format: "zlib", level: 1 });
        const z6 = C.deflate(compressiblePayload, { format: "zlib", level: 6 });
        const z9 = C.deflate(compressiblePayload, { format: "zlib", level: 9 });
        a.expect(z1).toStartWithBytes(bytesFrom([0x78, 0x01]));
        a.expect(z6).toStartWithBytes(bytesFrom([0x78, 0x9c]));
        a.expect(z9).toStartWithBytes(bytesFrom([0x78, 0xda]));
        a.expect(C.inflate(z6, { format: "zlib", asString: true })).toBe(decoder.decode(compressiblePayload));

        a.expect(() => C.deflate("abc", { level: 0 })).toThrow(RangeError);
        a.expect(() => C.deflate("abc", { level: 13 })).toThrow(RangeError);
        a.expect(() => C.deflate("abc", { format: "gzip" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.deflate(x));
    });
});

m.fn("inflate", (t) => {
    t.it("enforces maxOutputBytes and rejects trailing bytes, bad Adler-32, and malformed streams", (a) => {
        const raw = C.deflate(compressiblePayload);
        const zlib = C.deflate(compressiblePayload, { format: "zlib" });
        a.expect(C.inflate(raw, { maxOutputBytes: compressiblePayload.length })).toEqual(compressiblePayload);
        a.expect(() => C.inflate(raw, { maxOutputBytes: compressiblePayload.length - 1 })).toThrow(RangeError);

        verify.rejectsAll(a, (bad) => C.inflate(bad), [
            new Uint8Array(0),
            raw.subarray(0, Math.max(1, raw.length - 2)),
            appendTrailingByte(raw),
        ]);
        verify.rejectsAll(a, (bad) => C.inflate(bad, { format: "zlib" }), [
            new Uint8Array(0),
            zlib.subarray(0, zlib.length - 1),
            flipLastByte(zlib),
            appendTrailingByte(zlib),
            bytesFrom([0x78, 0xbb, 0x00, 0x00, 0x00, 0x01]), // FDICT set -> unsupported
        ]);
        a.expect(() => C.inflate(raw, { format: "bogus" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.inflate(x));
    });
});

m.fn("compressBound", (t) => {
    t.it("returns an upper bound >= actual compressed length for every supported algo", (a) => {
        const algos = ["gzip", "lz4", "lz4frame", "zstd", "brotli", "snappy"];
        const sizes = [0, 1, 16, 255, 4096];
        for (const algo of algos) {
            const comp = new C.Compressor({ algo });
            try {
                for (const n of sizes) {
                    const bound = C.compressBound(n, { algo });
                    a.expect(bound).toBeTypeOf("number");
                    a.ok(Number.isInteger(bound) && bound >= 0, `${algo} bound non-negative int`);
                    const input = new Uint8Array(n);
                    for (let i = 0; i < n; i++) input[i] = (i * 131 + 17) & 0xff;
                    const out = comp.compress(input);
                    a.ok(out.length <= bound, `${algo} n=${n}: ${out.length} <= ${bound}`);
                }
            } finally {
                comp.close();
            }
        }
        a.expect(() => C.compressBound(-1, { algo: "gzip" })).toThrow(RangeError);
        a.expect(() => C.compressBound(10, { algo: "unknown" })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => C.compressBound(x, { algo: "gzip" }));
    });
});

// ---- Tar archives ----------------------------------------------------------

m.fn("tarPack", (t) => {
    t.it("packs files and directories into ustar format and rejects unsafe names", (a) => {
        const archive = C.tarPack([
            { name: "dir/", type: "directory", mode: 0o755, mtime: 1700000000 },
            { name: "dir/hello.txt", data: "hello tar", mode: 0o644, mtime: 1700000001 },
            { name: "dir/bin.dat", data: bytesFrom([0, 1, 2, 255]) },
        ]);
        a.expect(archive).toBeInstanceOf(Uint8Array);
        a.expect(archive.length % 512).toBe(0);

        verify.rejectsAll(a, (name) => C.tarPack([{ name, data: "x" }]), [
            "/etc/passwd",
            "../escape.txt",
            "a/../b.txt",
            "bad\0name.txt",
        ]);
        a.expect(() => C.tarPack([{ name: "lnk", type: "symlink", data: "x" }])).toThrow(RangeError);
        verify.hostileArgs(a, (x) => C.tarPack(x));
    });
});

m.fn("tarList", (t) => {
    t.it("lists metadata records without data payload and rejects truncated archives", (a) => {
        const archive = C.tarPack([
            { name: "sub/", type: "directory", mode: 0o755, mtime: 1700000010 },
            { name: "sub/a.txt", data: "alpha", mode: 0o640, mtime: 1700000011 },
        ]);
        const list = C.tarList(archive);
        a.expect(list).toHaveLength(2);
        a.expect(list[0]).toMatchObject({ name: "sub/", type: "directory", size: 0, mode: 0o755, mtime: 1700000010 });
        a.expect(list[1]).toMatchObject({ name: "sub/a.txt", type: "file", size: 5, mode: 0o640, mtime: 1700000011 });
        a.expect(list[1].data).toBeUndefined();

        verify.rejectsAll(a, (bad) => C.tarList(bad), [
            archive.subarray(0, 100),
            flipLastByte(archive.subarray(0, 512)),
        ]);
        verify.hostileArgs(a, (x) => C.tarList(x));
    });
});

m.fn("tarExtract", (t) => {
    t.it("extracts full file bytes matching packed entries", (a) => {
        const payload = bytesFrom([10, 20, 30, 40, 50]);
        const archive = C.tarPack([
            { name: "d/", type: "directory" },
            { name: "d/file.bin", data: payload },
        ]);
        const extracted = C.tarExtract(archive);
        a.expect(extracted).toHaveLength(2);
        a.expect(extracted[0].type).toBe("directory");
        a.expect(extracted[1].name).toBe("d/file.bin");
        a.expect(extracted[1].data).toEqual(payload);
        verify.hostileArgs(a, (x) => C.tarExtract(x));
    });
});

m.fn("tarPackStream", (t) => {
    t.it("streams ustar/PAX archives from buffered and ReadableStream entries", async (a) => {
        const streamedBody = encoder.encode("streamed tar body content");
        const longName = "nested/" + "segment_".repeat(20) + "file.txt";
        const rs = C.tarPackStream([
            { name: "folder/", type: "directory", mode: 0o755 },
            { name: "a.txt", data: "buffered text" },
            { name: "s.bin", size: streamedBody.length, data: streamFromBytes(streamedBody, 5) },
            { name: longName, data: "pax long path" },
        ]);
        const packed = await readStreamAll(rs);
        const extracted = C.tarExtract(packed);
        a.expect(extracted).toHaveLength(4);
        a.expect(extracted[0].type).toBe("directory");
        a.expect(decoder.decode(extracted[1].data)).toBe("buffered text");
        a.expect(extracted[2].data).toEqual(streamedBody);
        a.expect(extracted[3].name).toBe(longName);
        a.expect(decoder.decode(extracted[3].data)).toBe("pax long path");
    });
});

m.fn("tarUnpackStream", (t) => {
    t.it("streams entries with body, bytes(), text(), drain(), auto-drain, and enforces maxEntryBytes", async (a) => {
        const archive = C.tarPack([
            { name: "first.txt", data: "hello stream" },
            { name: "second.bin", data: bytesFrom([1, 2, 3, 4, 5, 6]) },
            { name: "third.txt", data: "drained explicitly" },
            { name: "fourth.txt", data: "auto drained" },
            { name: "fifth.txt", data: "read via body stream" },
        ]);

        const seen = [];
        for await (const entry of C.tarUnpackStream(streamFromBytes(archive, 13))) {
            if (entry.name === "first.txt") {
                seen.push([entry.name, await entry.text()]);
            } else if (entry.name === "second.bin") {
                seen.push([entry.name, await entry.bytes()]);
            } else if (entry.name === "third.txt") {
                await entry.drain();
                seen.push([entry.name, "drained"]);
            } else if (entry.name === "fourth.txt") {
                // Intentionally unread to exercise auto-drain on next iteration
                seen.push([entry.name, "skipped"]);
            } else if (entry.name === "fifth.txt") {
                const raw = await readStreamAll(entry.body);
                seen.push([entry.name, decoder.decode(raw)]);
            }
        }
        a.expect(seen).toEqual([
            ["first.txt", "hello stream"],
            ["second.bin", bytesFrom([1, 2, 3, 4, 5, 6])],
            ["third.txt", "drained"],
            ["fourth.txt", "skipped"],
            ["fifth.txt", "read via body stream"],
        ]);

        // maxEntryBytes refusal
        await a.rejects(async () => {
            for await (const entry of C.tarUnpackStream(streamFromBytes(archive, 64), { maxEntryBytes: 4 })) {
                await entry.bytes();
            }
        }, RangeError);

        // Truncated stream refusal
        await a.rejects(async () => {
            for await (const entry of C.tarUnpackStream(streamFromBytes(archive.subarray(0, 600), 64))) {
                await entry.bytes();
            }
        });
    });
});

// ---- Zip archives ----------------------------------------------------------

m.fn("zipPack", (t) => {
    t.it("packs zip archives with deflate and store methods and rejects unsafe names", (a) => {
        const z = C.zipPack([
            { name: "a.txt", data: "hello zip ".repeat(30), method: "deflate", mtime: 1700000100, mode: 0o644, comment: "note" },
            { name: "b.bin", data: bytesFrom([9, 8, 7, 6]), method: "store" },
        ]);
        a.expect(z).toStartWithBytes(bytesFrom([0x50, 0x4b, 0x03, 0x04]));

        const zStore = C.zipPack([{ name: "s.txt", data: "stored" }], { method: "store" });
        a.expect(C.zipRead(zStore, "s.txt")).toEqual(encoder.encode("stored"));

        verify.rejectsAll(a, (name) => C.zipPack([{ name, data: "x" }]), [
            "/abs.txt",
            "../up.txt",
            "a\\b.txt",
            "nul\0.txt",
        ]);
        a.expect(() => C.zipPack([{ name: "a.txt", data: "x" }], { method: "lzma" })).toThrow(RangeError);
        verify.hostileArgs(a, (x) => C.zipPack(x));
    });
});

m.fn("zipList", (t) => {
    t.it("returns central-directory records with sizes, crc32, method, and comment", (a) => {
        const z = C.zipPack([
            { name: "one.txt", data: "alpha ".repeat(40), method: "deflate", comment: "c1" },
            { name: "two.bin", data: bytesFrom([1, 2, 3]), method: "store" },
        ]);
        const list = C.zipList(z);
        a.expect(list).toHaveLength(2);
        a.expect(list[0]).toMatchObject({ name: "one.txt", size: 240, comment: "c1", method: "deflate" });
        a.expect(list[0].compressedSize).toBeLessThan(240);
        a.expect(list[1]).toMatchObject({ name: "two.bin", size: 3, method: "store" });

        verify.rejectsAll(a, (bad) => C.zipList(bad), [new Uint8Array(0), z.subarray(0, 20)]);
        verify.hostileArgs(a, (x) => C.zipList(x));
    });
});

m.fn("zipRead", (t) => {
    t.it("reads a single member by exact name and rejects missing or corrupted entries", (a) => {
        const z = C.zipPack([
            { name: "dir/k.txt", data: "value-k" },
            { name: "other.txt", data: "value-o" },
        ]);
        a.expect(decoder.decode(C.zipRead(z, "dir/k.txt"))).toBe("value-k");
        a.expect(() => C.zipRead(z, "missing.txt")).toThrow();
        verify.hostileArgs(a, (x) => C.zipRead(x, "dir/k.txt"));
    });
});

m.fn("zipReadAt", (t) => {
    t.it("reads members by central-directory index and throws RangeError out of range", (a) => {
        const z = C.zipPack([
            { name: "first.txt", data: "111" },
            { name: "second.txt", data: "222" },
        ]);
        const m0 = C.zipReadAt(z, 0);
        const m1 = C.zipReadAt(z, 1);
        a.expect(m0.name).toBe("first.txt");
        a.expect(decoder.decode(m0.data)).toBe("111");
        a.expect(m1.name).toBe("second.txt");
        a.expect(decoder.decode(m1.data)).toBe("222");

        a.expect(() => C.zipReadAt(z, -1)).toThrow(RangeError);
        a.expect(() => C.zipReadAt(z, 2)).toThrow(RangeError);
        verify.hostileArgs(a, (x) => C.zipReadAt(x, 0));
    });
});

m.fn("zipExtractAll", (t) => {
    t.it("extracts all members in memory and writes atomically to a destination directory", (a) => {
        const z = C.zipPack([
            { name: "a.txt", data: "hello A" },
            { name: "sub/b.bin", data: bytesFrom([0xde, 0xad, 0xbe, 0xef]) },
        ]);
        const mem = C.zipExtractAll(z);
        a.expect(mem).toHaveLength(2);
        a.expect(decoder.decode(mem[0].data)).toBe("hello A");
        a.expect(mem[1].data).toEqual(bytesFrom([0xde, 0xad, 0xbe, 0xef]));

        const tmp = makeTempDir("compress-fn-spec-");
        try {
            const written = C.zipExtractAll(z, tmp);
            a.expect(written).toHaveLength(2);
            a.expect(decoder.decode(readBytes(`${tmp}/a.txt`))).toBe("hello A");
            a.expect(readBytes(`${tmp}/sub/b.bin`)).toEqual(bytesFrom([0xde, 0xad, 0xbe, 0xef]));
        } finally {
            removeAll(tmp);
        }
        verify.hostileArgs(a, (x) => C.zipExtractAll(x));
    });
});

// ---- Compressor class ------------------------------------------------------

m.cls("Compressor", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs reusable codecs for all CompressorAlgo values and exposes algo/dictId", (a) => {
            for (const algo of ["gzip", "lz4", "lz4frame", "zstd", "brotli", "snappy"]) {
                const inst = new C.Compressor({ algo });
                try {
                    a.expect(inst.algo).toBe(algo);
                    a.expect(inst.dictId).toBeNull();
                    a.expect(inst.closed).toBe(false);
                } finally {
                    inst.close();
                }
            }

            const lz4WithDict = new C.Compressor({ algo: "lz4", dict: "shared dictionary bytes" });
            try {
                a.expect(lz4WithDict.algo).toBe("lz4");
                a.expect(lz4WithDict.dictId).toBeTypeOf("number");
            } finally {
                lz4WithDict.close();
            }

            a.expect(() => new C.Compressor({ algo: "invalid" })).toThrow(TypeError);
            a.expect(() => new C.Compressor({ algo: "gzip", dict: "x" })).toThrow(TypeError);
            a.expect(() => new C.Compressor({ algo: "gzip", checksum: true })).toThrow(TypeError);
            a.expect(() => new C.Compressor({ algo: "zstd", checksum: false })).toThrow(TypeError);
            verify.hostileArgs(a, (x) => new C.Compressor(x));
        });
    });

    c.fn("compress", (t) => {
        t.it("roundtrips across repeated buffers for every CompressorAlgo", (a) => {
            for (const algo of ["gzip", "lz4", "lz4frame", "zstd", "brotli", "snappy"]) {
                const inst = new C.Compressor({ algo });
                try {
                    verify.roundtrip(a, {
                        encode: (b) => inst.compress(b),
                        decode: (d) => inst.decompress(d),
                        gen: gen.bytes({ min: 0, max: 512 }),
                        trials: 15,
                        seed: 4200 + algo.length,
                    });
                } finally {
                    inst.close();
                }
            }
        });
    });

    c.fn("decompress", (t) => {
        t.it("supports asString and enforces maxOutputBytes", (a) => {
            const inst = new C.Compressor({ algo: "zstd", level: 3 });
            try {
                const cBuf = inst.compress("reusable zstd string");
                a.expect(inst.decompress(cBuf, { asString: true })).toBe("reusable zstd string");
                a.expect(() => inst.decompress(cBuf, { maxOutputBytes: 5 })).toThrow(RangeError);
                verify.hostileArgs(a, (x) => inst.decompress(x));
            } finally {
                inst.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent, supports dispose/Symbol.dispose, poisons post-close calls, and preserves prototype integrity", (a) => {
            const inst = new C.Compressor({ algo: "gzip" });
            a.expect(inst.closed).toBe(false);
            inst.close();
            a.expect(inst.closed).toBe(true);
            inst.close();
            inst.dispose();
            a.expect(() => inst.compress("x")).toThrow(TypeError);
            a.expect(() => inst.decompress(new Uint8Array(0))).toThrow(TypeError);

            const inst2 = new C.Compressor({ algo: "snappy" });
            inst2[Symbol.dispose]();
            a.expect(inst2.closed).toBe(true);

            verify.prototypeIntegrity(a, () => {
                const tmp = new C.Compressor({ algo: "lz4frame", checksum: true });
                const out = tmp.compress("proto check");
                tmp.decompress(out);
                tmp.close();
            });
        });
    });
});

// ---- Dictionary class ------------------------------------------------------

m.cls("Dictionary", (c) => {
    c.fn("constructor", (t) => {
        t.it("compiles non-empty phrases, exposes deterministic id and size, and rejects bad inputs", (a) => {
            const d1 = new C.Dictionary(["application/json", "Content-Type", "Authorization"]);
            const d2 = new C.Dictionary(["application/json", "Content-Type", "Authorization"]);
            try {
                a.expect(d1.size).toBe(3);
                a.expect(d1.id).toBeTypeOf("number");
                a.expect(d1.id).toBe(d2.id);
                a.expect(d1.closed).toBe(false);
            } finally {
                d1.close();
                d2.close();
            }

            a.expect(() => new C.Dictionary([])).toThrow(RangeError);
            a.expect(() => new C.Dictionary([""])).toThrow();
            verify.hostileArgs(a, (x) => new C.Dictionary(x));
        });
    });

    c.fn("compress", (t) => {
        t.it("roundtrips arbitrary bytes and shrinks phrase-heavy payloads", (a) => {
            const phrases = ["Content-Type: application/json", "Authorization: Bearer ", "HTTP/1.1 200 OK"];
            const d = new C.Dictionary(phrases);
            try {
                const heavy = encoder.encode("HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nAuthorization: Bearer tok\r\n".repeat(10));
                const packed = d.compress(heavy);
                a.expect(packed.length).toBeLessThan(heavy.length);
                a.expect(d.decompress(packed)).toEqual(heavy);

                verify.roundtrip(a, {
                    encode: (b) => d.compress(b),
                    decode: (p) => d.decompress(p),
                    gen: gen.bytes({ min: 0, max: 1024 }),
                    trials: 30,
                    seed: 4301,
                });
            } finally {
                d.close();
            }
        });
    });

    c.fn("decompress", (t) => {
        t.it("enforces maxOutputBytes and rejects truncated or corrupted payloads", (a) => {
            const d = new C.Dictionary(["alpha-beta-gamma", "delta-epsilon"]);
            try {
                const src = encoder.encode("alpha-beta-gamma delta-epsilon ".repeat(20));
                const packed = d.compress(src);
                a.expect(d.decompress(packed, { maxOutputBytes: src.length })).toEqual(src);
                a.expect(() => d.decompress(packed, { maxOutputBytes: src.length - 1 })).toThrow(RangeError);
                a.expect(() => d.decompress(packed, { badOpt: 1 })).toThrow(TypeError);
                const other = new C.Dictionary(["completely-different"]);
                const wrongDictRec = other.compress("completely-different");
                other.close();
                verify.rejectsAll(a, (bad) => d.decompress(bad), [
                    new Uint8Array(0),
                    packed.subarray(0, 4),
                    wrongDictRec,
                ]);
                verify.hostileArgs(a, (x) => d.decompress(x));
            } finally {
                d.close();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("is idempotent, supports dispose/Symbol.dispose, and poisons post-close calls", (a) => {
            const d = new C.Dictionary(["token-one", "token-two"]);
            a.expect(d.closed).toBe(false);
            d.close();
            a.expect(d.closed).toBe(true);
            d.close();
            d.dispose();
            a.expect(() => d.compress("token-one")).toThrow(TypeError);
            a.expect(() => d.decompress(new Uint8Array(0))).toThrow(TypeError);

            const d2 = new C.Dictionary(["abc"]);
            d2[Symbol.dispose]();
            a.expect(d2.closed).toBe(true);
        });
    });
});

m.fn("offloadReadLock", (t) => {
    t.it("read-locks input buffers zero-copy during offloaded compression and unlocks after await", async (a) => {
        const buf = new Uint8Array(1024 * 1024);
        for (let i = 0; i < buf.length; i++) buf[i] = (i * 17 + (i >> 9)) & 255;
        const p1 = offload(C.zstd, buf, { level: 3 });
        const p2 = offload(C.gzip, buf, { level: 1 });
        a.expect(buf[0]).toBe(0);
        a.expect(() => { buf[0] = 1; }).toThrow(TypeError);
        a.expect(() => buf.buffer.transfer()).toThrow(TypeError);
        const [z, g] = await Promise.all([p1, p2]);
        a.expect(C.unzstd(z)).toEqual(buf);
        a.expect(C.gunzip(g)).toEqual(buf);
        buf[0] = 42;
        a.expect(buf[0]).toBe(42);
    });
});

await m.run();
