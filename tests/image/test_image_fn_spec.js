// covers: contract dyna:image.* -- Image, open, fromRaw, metadata, decode, encode, pHash, dHash, hammingDistance
import { describeModule, TestRng, verify } from "dyna:test";
import * as img from "dyna:image";

const m = describeModule("dyna:image");

function swallow(p) {
    if (p && typeof p.catch === "function") p.catch(() => {});
    return p;
}

function makeGradient(w, h) {
    const data = new Uint8Array(w * h * 4);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const o = (y * w + x) * 4;
            data[o] = w > 1 ? ((x * 255) / (w - 1)) | 0 : 128;
            data[o + 1] = h > 1 ? ((y * 255) / (h - 1)) | 0 : 128;
            data[o + 2] = ((x * 7 + y * 13) & 0xff);
            data[o + 3] = 255;
        }
    }
    return { data, width: w, height: h, channels: 4, colorspace: "srgb" };
}

function makeSolid(w, h, r, g, b, a = 255) {
    const data = new Uint8Array(w * h * 4);
    for (let i = 0; i < w * h; i++) {
        data[i * 4] = r;
        data[i * 4 + 1] = g;
        data[i * 4 + 2] = b;
        data[i * 4 + 3] = a;
    }
    return { data, width: w, height: h, channels: 4, colorspace: "srgb" };
}

function makeQuadrants(w, h) {
    const data = new Uint8Array(w * h * 4);
    const hw = w >> 1;
    const hh = h >> 1;
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const o = (y * w + x) * 4;
            if (y < hh && x < hw) {
                data[o] = 255; data[o + 1] = 0; data[o + 2] = 0; data[o + 3] = 255;
            } else if (y < hh && x >= hw) {
                data[o] = 0; data[o + 1] = 255; data[o + 2] = 0; data[o + 3] = 255;
            } else if (y >= hh && x < hw) {
                data[o] = 0; data[o + 1] = 0; data[o + 2] = 255; data[o + 3] = 255;
            } else {
                data[o] = 255; data[o + 1] = 255; data[o + 2] = 0; data[o + 3] = 255;
            }
        }
    }
    return { data, width: w, height: h, channels: 4, colorspace: "srgb" };
}

function pxAt(raw, x, y) {
    const ch = raw.channels || 4;
    const o = (y * raw.width + x) * ch;
    return Array.from(raw.data.subarray(o, o + ch));
}

function makeRandomPixels(rng, w, h) {
    const data = new Uint8Array(w * h * 4);
    for (let i = 0; i < w * h; i++) {
        data[i * 4] = rng.int(0, 255);
        data[i * 4 + 1] = rng.int(0, 255);
        data[i * 4 + 2] = rng.int(0, 255);
        data[i * 4 + 3] = 255;
    }
    return { data, width: w, height: h, channels: 4, colorspace: "srgb" };
}

// Minimal valid AVIF container header (ftyp + meta/iprp/ipco/ispe 320x240)
const AVIF_HEADER = Uint8Array.from([
    0, 0, 0, 20, 102, 116, 121, 112, 97, 118, 105, 102, 0, 0, 0, 0, 109, 105, 102, 49,
    0, 0, 0, 48, 109, 101, 116, 97, 0, 0, 0, 0,
    0, 0, 0, 36, 105, 112, 114, 112,
    0, 0, 0, 28, 105, 112, 99, 111,
    0, 0, 0, 20, 105, 115, 112, 101, 0, 0, 0, 0, 0, 0, 1, 64, 0, 0, 0, 240,
]);

// ============================================================================
// Top-level functions
// ============================================================================

m.fn("open", (t) => {
    t.it("opens encoded bytes and raw pixel buffers with OpenOptions.raw", async (a) => {
        const solid = makeSolid(8, 6, 40, 120, 200, 255);
        const png = await img.encode(solid, "png");

        const imEnc = img.open(png);
        const imRaw = img.open(solid.data, { raw: { width: 8, height: 6, channels: 4, colorspace: "srgb" } });
        try {
            a.expect(imEnc).toBeInstanceOf(img.Image);
            a.expect(imRaw).toBeInstanceOf(img.Image);
            const r1 = await imEnc.raw();
            const r2 = await imRaw.raw();
            a.eq(r1.width, 8);
            a.eq(r1.height, 6);
            a.deep(pxAt(r1, 3, 2), [40, 120, 200, 255]);
            a.deep(pxAt(r2, 3, 2), [40, 120, 200, 255]);
        } finally {
            imEnc.dispose();
            imRaw.dispose();
        }
    });

    t.it("rejects empty, invalid, unknown options, and hostile arguments", (a) => {
        verify.rejectsAll(a, (bad) => img.open(bad), [
            undefined,
            null,
            42,
            "not-bytes",
            {},
            new Uint8Array(0),
        ]);
        a.expect(() => img.open(new Uint8Array([1, 2, 3, 4]), { bogus: 1 })).toThrow(TypeError);
        verify.hostileArgs(a, (x) => img.open(x));
    });
});

m.fn("fromRaw", (t) => {
    t.it("accepts 1, 2, 3, and 4 channel raw buffers and preserves pixel values", async (a) => {
        const ch1 = new Uint8Array([10, 50, 100, 200]);
        const ch2 = new Uint8Array([10, 255, 50, 128, 100, 64, 200, 0]);
        const ch3 = new Uint8Array([255, 0, 0, 0, 255, 0, 0, 0, 255, 12, 34, 56]);
        const ch4 = new Uint8Array([255, 0, 0, 255, 0, 255, 0, 128, 0, 0, 255, 64, 12, 34, 56, 255]);

        const i1 = img.fromRaw(ch1, { width: 2, height: 2, channels: 1, colorspace: "grayscale" });
        const i2 = img.fromRaw(ch2, { width: 2, height: 2, channels: 2 });
        const i3 = img.fromRaw(ch3, { width: 2, height: 2, channels: 3, colorspace: "srgb" });
        const i4 = img.fromRaw(ch4, { width: 2, height: 2, channels: 4, colorspace: "srgb" });
        try {
            const r1 = await i1.raw();
            const r2 = await i2.raw();
            const r3 = await i3.raw();
            const r4 = await i4.raw();
            a.eq(r1.width, 2);
            a.eq(r1.height, 2);
            a.eq(r2.width, 2);
            a.eq(r3.width, 2);
            a.eq(r3.channels, 3);
            a.deep(pxAt(r3, 1, 1), [12, 34, 56]);
            a.deep(pxAt(r4, 0, 0), [255, 0, 0, 255]);
            a.deep(pxAt(r4, 1, 0), [0, 255, 0, 128]);
            a.deep(pxAt(r4, 1, 1), [12, 34, 56, 255]);
        } finally {
            i1.dispose();
            i2.dispose();
            i3.dispose();
            i4.dispose();
        }
    });

    t.it("rejects undersized buffers, out-of-range dimensions, unknown keys, and hostile getters", (a) => {
        const tiny = new Uint8Array(4);
        verify.rejectsAll(a, (opts) => img.fromRaw(tiny, opts), [
            undefined,
            null,
            { width: 0, height: 1, channels: 4 },
            { width: 1, height: 0, channels: 4 },
            { width: 4, height: 4, channels: 4 },
            { width: 999999, height: 1, channels: 4 },
            { width: 1, height: 1, channels: 5 },
            { width: 1, height: 1, channels: 4, bogus: true },
        ]);
        const boom = new Error("fromRaw-getter-boom");
        a.throws(() => img.fromRaw(tiny, { get width() { throw boom; } }), { type: Error, message: "fromRaw-getter-boom" });
        verify.hostileArgs(a, (x) => img.fromRaw(x, { width: 1, height: 1, channels: 4 }));
    });
});

m.fn("encode", (t) => {
    t.it("encodes PNG, JPEG, WebP, GIF, BMP, TIFF, and raw with format options and magic bytes", async (a) => {
        const base = makeGradient(24, 16);

        const png = await img.encode(base, "png", { compressionLevel: 6, stripMetadata: true });
        a.expect(png).toStartWithBytes(new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]));

        const jpg444 = await img.encode(base, "jpeg", { quality: 92, chromaSubsampling: "4:4:4" });
        const jpg420 = await img.encode(base, "jpeg", { quality: 75, chromaSubsampling: "4:2:0" });
        a.expect(jpg444).toStartWithBytes(new Uint8Array([0xff, 0xd8]));
        a.expect(jpg420).toStartWithBytes(new Uint8Array([0xff, 0xd8]));

        const webpLossless = await img.encode(base, "webp", { lossless: true, effort: 2 });
        const webpNear = await img.encode(base, "webp", { lossless: true, nearLossless: 60, quality: 85 });
        a.expect(webpLossless).toStartWithBytes(new TextEncoder().encode("RIFF"));
        a.expect(webpNear).toStartWithBytes(new TextEncoder().encode("RIFF"));

        const gif = await img.encode(base, "gif");
        a.expect(gif).toStartWithBytes(new TextEncoder().encode("GIF8"));

        const bmp = await img.encode(base, "bmp");
        a.expect(bmp).toStartWithBytes(new TextEncoder().encode("BM"));

        const tiff = await img.encode(base, "tiff", { compressionLevel: 4 });
        a.ok((tiff[0] === 0x49 && tiff[1] === 0x49) || (tiff[0] === 0x4d && tiff[1] === 0x4d));

        const raw = await img.encode(base, "raw");
        a.eq(raw.length, 24 * 16 * 4);
        a.deep(Array.from(raw.subarray(0, 8)), Array.from(base.data.subarray(0, 8)));
    });

    t.it("roundtrips distinct RNG-generated pixel buffers losslessly through PNG, WebP, BMP, and TIFF", async (a) => {
        const rng = new TestRng(9101);
        for (const fmt of ["png", "webp", "bmp", "tiff"]) {
            for (let trial = 0; trial < 4; trial++) {
                const w = rng.int(4, 16);
                const h = rng.int(4, 16);
                const src = makeRandomPixels(rng, w, h);
                const opts = fmt === "webp" ? { lossless: true } : undefined;
                const encoded = await img.encode(src, fmt, opts);
                const decoded = await img.decode(encoded);
                a.eq(decoded.width, w);
                a.eq(decoded.height, h);
                a.eq(decoded.channels, 4);
                a.expect(decoded.data).toEqual(src.data);
            }
        }
    });

    t.it("rejects invalid formats, options, hostile getters, and hostile args", async (a) => {
        const base = makeSolid(4, 4, 10, 20, 30, 255);
        await a.rejects(img.encode(base, "not-a-format"), TypeError);
        await a.rejects(img.encode(base, "png", { compressionLevel: 10 }), RangeError);
        await a.rejects(img.encode(base, "jpeg", { quality: 0 }), RangeError);
        await a.rejects(img.encode(base, "jpeg", { chromaSubsampling: "4:1:1" }), TypeError);
        await a.rejects(img.encode(base, "png", { bogus: 1 }), TypeError);
        const boom = new Error("encode-getter-boom");
        await a.rejects(img.encode({ get data() { throw boom; } }, "png"), { type: Error, message: "encode-getter-boom" });
        verify.hostileArgs(a, (x) => swallow(img.encode(x, "png")));
    });
});

m.fn("decode", (t) => {
    t.it("decodes PNG, JPEG, WebP, GIF, BMP, and TIFF into expected pixel values", async (a) => {
        const solid = makeSolid(12, 8, 220, 60, 30, 255);
        for (const fmt of ["png", "webp", "bmp", "tiff", "gif", "jpeg"]) {
            const enc = await img.encode(solid, fmt, fmt === "webp" ? { lossless: true } : { quality: 95 });
            const padded = new Uint8Array(enc.length + 12);
            padded.set(enc, 6);
            const dec = await img.decode(padded.subarray(6, 6 + enc.length));
            a.eq(dec.width, 12);
            a.eq(dec.height, 8);
            a.eq(dec.channels, 4);
            a.eq(dec.colorspace, "srgb");
            a.eq(dec.data.length, 12 * 8 * 4);
            const center = pxAt(dec, 6, 4);
            if (fmt === "jpeg") {
                a.ok(Math.abs(center[0] - 220) <= 6);
                a.ok(Math.abs(center[1] - 60) <= 6);
                a.ok(Math.abs(center[2] - 30) <= 6);
            } else if (fmt === "gif") {
                a.ok(Math.abs(center[0] - 220) <= 8);
                a.ok(Math.abs(center[1] - 60) <= 8);
                a.ok(Math.abs(center[2] - 30) <= 8);
            } else {
                a.deep(center, [220, 60, 30, 255]);
            }
        }
    });

    t.it("rejects empty, truncated, malformed headers, AVIF decode, and hostile args", async (a) => {
        await a.rejects(img.decode(new Uint8Array(0)), RangeError);
        const badBuffers = [
            new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]),
            new Uint8Array([0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10]),
            new TextEncoder().encode("RIFF\x10\x00\x00\x00WEBP"),
            new TextEncoder().encode("GIF89a\x04\x00"),
            new TextEncoder().encode("BM\x0e\x00\x00\x00"),
            new Uint8Array([0x49, 0x49, 0x2a, 0x00, 0x08, 0x00]),
            AVIF_HEADER,
            new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]),
        ];
        for (const buf of badBuffers) {
            await a.rejects(img.decode(buf), TypeError);
        }
        verify.hostileArgs(a, (x) => swallow(img.decode(x)));
    });
});

m.fn("metadata", (t) => {
    t.it("inspects container headers across formats including AVIF without full decode", async (a) => {
        const raw = makeGradient(20, 14);
        const png = await img.encode(raw, "png");
        const pm = await img.metadata(png);
        a.eq(pm.format, "png");
        a.eq(pm.width, 20);
        a.eq(pm.height, 14);
        a.ok(pm.channels >= 3 && pm.channels <= 4);
        a.eq(pm.depth, 8);
        a.ok(pm.pages >= 1);
        a.ok(pm.orientation >= 1);
        a.eq(typeof pm.density, "number");
        a.eq(typeof pm.hasAlpha, "boolean");
        a.eq(pm.isLossless, true);
        a.eq(pm.space, "srgb");

        const am = await img.metadata(AVIF_HEADER);
        a.eq(am.format, "avif");
        a.eq(am.width, 320);
        a.eq(am.height, 240);
    });

    t.it("rejects garbage, empty bytes, and hostile args", async (a) => {
        await a.rejects(img.metadata(new Uint8Array(0)), RangeError);
        await a.rejects(img.metadata(new Uint8Array([1, 2, 3, 4, 5, 6])), TypeError);
        await a.rejects(img.metadata(new Uint8Array([0x89, 0x50, 0x4e, 0x47])), TypeError);
        verify.hostileArgs(a, (x) => swallow(img.metadata(x)));
    });
});

m.fn("pHash", (t) => {
    t.it("computes 16-char lowercase hex perceptual hash invariant to mild resize", async (a) => {
        const base = makeGradient(32, 32);
        const png = await img.encode(base, "png");
        const im = img.open(png).resize(64, 64, { fit: "fill", kernel: "mitchell" }).png();
        let resized;
        try {
            resized = await im.toBuffer();
        } finally {
            im.dispose();
        }

        const hRaw = await img.pHash(base);
        const hPng = await img.pHash(png);
        const hResized = await img.pHash(resized);
        a.match(hRaw, /^[0-9a-f]{16}$/);
        a.eq(hRaw, hPng);
        a.lte(img.hammingDistance(hRaw, hResized), 10);
        verify.hostileArgs(a, (x) => swallow(img.pHash(x)));
    });
});

m.fn("dHash", (t) => {
    t.it("computes 16-char lowercase hex difference hash invariant to mild resize", async (a) => {
        const base = makeGradient(32, 32);
        const png = await img.encode(base, "png");
        const im = img.open(png).resize(64, 64, { fit: "fill", kernel: "bilinear" }).png();
        let resized;
        try {
            resized = await im.toBuffer();
        } finally {
            im.dispose();
        }

        const dRaw = await img.dHash(base);
        const dPng = await img.dHash(png);
        const dResized = await img.dHash(resized);
        a.match(dRaw, /^[0-9a-f]{16}$/);
        a.eq(dRaw, dPng);
        a.lte(img.hammingDistance(dRaw, dResized), 10);
        verify.hostileArgs(a, (x) => swallow(img.dHash(x)));
    });
});

m.fn("hammingDistance", (t) => {
    t.it("computes exact bit Hamming distance across hex strings, bigints, and 8-byte Uint8Arrays", (a) => {
        a.eq(img.hammingDistance("0000000000000000", "0000000000000000"), 0);
        a.eq(img.hammingDistance("0000000000000000", "ffffffffffffffff"), 64);
        a.eq(img.hammingDistance(0xf0f0f0f0f0f0f0f0n, "f0f0f0f0f0f0f0ff"), 4);
        a.eq(
            img.hammingDistance(
                new Uint8Array([0xff, 0x0f, 0, 0, 0, 0, 0, 0]),
                new Uint8Array([0x00, 0x00, 0, 0, 0, 0, 0, 0]),
            ),
            12,
        );

        const rng = new TestRng(9102);
        for (let i = 0; i < 16; i++) {
            const b1 = rng.bytes(8, 8);
            const b2 = rng.bytes(8, 8);
            const d12 = img.hammingDistance(b1, b2);
            const d21 = img.hammingDistance(b2, b1);
            a.eq(d12, d21);
            a.eq(img.hammingDistance(b1, b1), 0);
            a.expect(d12).toBeBetween(0, 64);
        }
    });

    t.it("rejects malformed hex strings, short views, and hostile args", (a) => {
        verify.rejectsAll(a, (bad) => img.hammingDistance(bad, "0000000000000000"), [
            "short",
            "zzzzzzzzzzzzzzzz",
            new Uint8Array(0),
            new Uint8Array(4),
            new Uint8Array(7),
            null,
            undefined,
            123,
        ]);
        verify.hostileArgs(a, (x) => img.hammingDistance(x, "0000000000000000"));
    });
});

m.fn("stripMetadata", (t) => {
    t.it("strips ancillary metadata chunks while preserving decoded pixel values", async (a) => {
        const base = makeQuadrants(8, 8);
        const png = await img.encode(base, "png");
        const stripped = await img.stripMetadata(png);
        const sm = await img.metadata(stripped);
        a.eq(sm.format, "png");
        a.eq(sm.width, 8);
        a.eq(sm.height, 8);
        a.eq(sm.exif, undefined);
        a.eq(sm.icc, undefined);
        const dec = await img.decode(stripped);
        a.expect(dec.data).toEqual(base.data);
        await a.rejects(img.stripMetadata(new Uint8Array(0)), RangeError);
        verify.hostileArgs(a, (x) => swallow(img.stripMetadata(x)));
    });
});

// ============================================================================
// Image class
// ============================================================================

m.cls("Image", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs from encoded bytes or raw options and rejects call without new", async (a) => {
            const solid = makeSolid(6, 4, 10, 20, 30, 255);
            const png = await img.encode(solid, "png");
            a.throws(() => img.Image(png), TypeError);

            const im1 = new img.Image(png);
            const im2 = new img.Image(solid.data, { raw: { width: 6, height: 4, channels: 4 } });
            try {
                a.eq((await im1.metadata()).width, 6);
                a.deep(pxAt(await im2.raw(), 2, 2), [10, 20, 30, 255]);
            } finally {
                im1.dispose();
                im2.dispose();
            }
            verify.hostileArgs(a, (x) => new img.Image(x));
        });
    });

    c.fn("fromRaw", (t) => {
        t.it("creates Image via static Image.fromRaw", async (a) => {
            const solid = makeSolid(4, 4, 77, 88, 99, 255);
            const im = img.Image.fromRaw(solid.data, { width: 4, height: 4, channels: 4, colorspace: "srgb" });
            try {
                const raw = await im.raw();
                a.eq(raw.width, 4);
                a.deep(pxAt(raw, 0, 0), [77, 88, 99, 255]);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("clone", (t) => {
        t.it("forks independent pipeline state without mutating the source", async (a) => {
            const base = makeSolid(16, 12, 100, 150, 200, 255);
            const orig = img.fromRaw(base.data, { width: 16, height: 12, channels: 4 });
            const cloned = orig.clone().resize(8, 6, { fit: "fill" });
            try {
                const rOrig = await orig.raw();
                const rClone = await cloned.raw();
                a.eq(rOrig.width, 16);
                a.eq(rOrig.height, 12);
                a.eq(rClone.width, 8);
                a.eq(rClone.height, 6);
            } finally {
                cloned.dispose();
                orig.dispose();
            }
        });
    });

    c.fn("resize", (t) => {
        t.it("supports both overloads, all 5 fit modes, 6 kernels, 5 positions, linearLight, and ColorSpec", async (a) => {
            const base = makeSolid(20, 10, 200, 40, 20, 255);
            const png = await img.encode(base, "png");

            for (const fit of ["cover", "contain", "fill", "inside", "outside"]) {
                const im = img.open(png).resize(10, 10, { fit, background: "#112233ff" });
                try {
                    const res = await im.raw();
                    if (fit === "inside") {
                        a.eq(res.width, 10);
                        a.eq(res.height, 5);
                    } else if (fit === "outside") {
                        a.eq(res.width, 20);
                        a.eq(res.height, 10);
                    } else {
                        a.eq(res.width, 10);
                        a.eq(res.height, 10);
                        if (fit === "contain") {
                            a.deep(pxAt(res, 0, 0), [0x11, 0x22, 0x33, 0xff]);
                            a.deep(pxAt(res, 5, 5), [200, 40, 20, 255]);
                        }
                    }
                } finally {
                    im.dispose();
                }
            }

            for (const kernel of ["lanczos3", "lanczos2", "bicubic", "mitchell", "bilinear", "nearest"]) {
                const im = img.open(png).resize({ width: 8, height: 6, fit: "fill", kernel, linearLight: kernel === "lanczos3" });
                try {
                    const res = await im.raw();
                    a.eq(res.width, 8);
                    a.eq(res.height, 6);
                } finally {
                    im.dispose();
                }
            }

            for (const position of ["center", "top", "bottom", "left", "right"]) {
                const im = img.open(png).resize(6, 6, { fit: "cover", position });
                try {
                    const res = await im.raw();
                    a.eq(res.width, 6);
                    a.eq(res.height, 6);
                } finally {
                    im.dispose();
                }
            }

            for (const bg of ["#00ff00", "#00ff0080", 0x0000ffff, [10, 20, 30], [10, 20, 30, 128]]) {
                const im = img.open(png).resize(10, 10, { fit: "contain", background: bg });
                try {
                    const res = await im.raw();
                    a.eq(res.width, 10);
                    a.eq(res.height, 10);
                } finally {
                    im.dispose();
                }
            }

            const wOnly = img.open(png).resize(10);
            const hOnly = img.open(png).resize({ height: 5 });
            try {
                const rw = await wOnly.raw();
                const rh = await hOnly.raw();
                a.eq(rw.width, 10);
                a.eq(rw.height, 5);
                a.eq(rh.width, 10);
                a.eq(rh.height, 5);
            } finally {
                wOnly.dispose();
                hOnly.dispose();
            }

            const bad = img.fromRaw(base.data, { width: 20, height: 10, channels: 4 });
            try {
                a.throws(() => bad.resize({}), RangeError);
                a.throws(() => bad.resize(0, 5), RangeError);
                a.throws(() => bad.resize(5, 5, { fit: "bad" }), TypeError);
                a.throws(() => bad.resize(5, 5, { kernel: "bad" }), TypeError);
                a.throws(() => bad.resize(5, 5, { position: "bad" }), TypeError);
                a.throws(() => bad.resize(5, 5, { background: "#xyz" }), TypeError);
                a.throws(() => bad.resize({ width: 5, bogus: 1 }), TypeError);
            } finally {
                bad.dispose();
            }
        });
    });

    c.fn("extract", (t) => {
        t.it("crops exact pixel region from quadrant image and rejects out-of-bounds", async (a) => {
            const q = makeQuadrants(8, 8);
            const im = img.fromRaw(q.data, { width: 8, height: 8, channels: 4 }).extract({ left: 4, top: 4, width: 4, height: 4 });
            try {
                const res = await im.raw();
                a.eq(res.width, 4);
                a.eq(res.height, 4);
                a.deep(pxAt(res, 0, 0), [255, 255, 0, 255]);
                a.deep(pxAt(res, 3, 3), [255, 255, 0, 255]);
                a.throws(() => im.extract({ left: -1, top: 0, width: 2, height: 2 }), RangeError);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("rotate", (t) => {
        t.it("performs orthogonal 90-degree and arbitrary-angle rotations with exact corner checks", async (a) => {
            const q = makeQuadrants(8, 8);
            const im90 = img.fromRaw(q.data, { width: 8, height: 8, channels: 4 }).rotate(90);
            const imArb = img.fromRaw(q.data, { width: 8, height: 8, channels: 4 }).rotate(30, { background: "#102030ff", kernel: "bicubic" });
            try {
                const r90 = await im90.raw();
                a.eq(r90.width, 8);
                a.eq(r90.height, 8);
                a.deep(pxAt(r90, 7, 0), [255, 0, 0, 255]);
                a.deep(pxAt(r90, 0, 0), [0, 0, 255, 255]);

                const rArb = await imArb.raw();
                a.gt(rArb.width, 8);
                a.gt(rArb.height, 8);
                a.deep(pxAt(rArb, 0, 0), [0x10, 0x20, 0x30, 0xff]);

                a.throws(() => im90.rotate(NaN), RangeError);
                a.throws(() => im90.rotate(Infinity), RangeError);
            } finally {
                im90.dispose();
                imArb.dispose();
            }
        });
    });

    c.fn("autoOrient", (t) => {
        t.it("applies EXIF auto-orientation cleanly as a fluent step", async (a) => {
            const q = makeQuadrants(6, 4);
            const im = img.fromRaw(q.data, { width: 6, height: 4, channels: 4 }).autoOrient();
            try {
                const res = await im.raw();
                a.eq(res.width, 6);
                a.eq(res.height, 4);
                a.deep(pxAt(res, 0, 0), [255, 0, 0, 255]);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("flip", (t) => {
        t.it("mirrors pixels vertically (top rows become bottom rows)", async (a) => {
            const q = makeQuadrants(8, 8);
            const im = img.fromRaw(q.data, { width: 8, height: 8, channels: 4 }).flip();
            try {
                const res = await im.raw();
                a.deep(pxAt(res, 0, 0), [0, 0, 255, 255]);
                a.deep(pxAt(res, 7, 0), [255, 255, 0, 255]);
                a.deep(pxAt(res, 0, 7), [255, 0, 0, 255]);
                a.deep(pxAt(res, 7, 7), [0, 255, 0, 255]);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("flop", (t) => {
        t.it("mirrors pixels horizontally (left columns become right columns)", async (a) => {
            const q = makeQuadrants(8, 8);
            const im = img.fromRaw(q.data, { width: 8, height: 8, channels: 4 }).flop();
            try {
                const res = await im.raw();
                a.deep(pxAt(res, 0, 0), [0, 255, 0, 255]);
                a.deep(pxAt(res, 7, 0), [255, 0, 0, 255]);
                a.deep(pxAt(res, 0, 7), [255, 255, 0, 255]);
                a.deep(pxAt(res, 7, 7), [0, 0, 255, 255]);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("affine", (t) => {
        t.it("applies 2D affine matrix with AffineOptions and rejects non-finite matrices", async (a) => {
            const solid = makeSolid(10, 10, 200, 100, 50, 255);
            const im = img.fromRaw(solid.data, { width: 10, height: 10, channels: 4 }).affine([1, 0, 0, 1], {
                background: "#050607ff",
                kernel: "bilinear",
                tx: 4,
                ty: 4,
                width: 16,
                height: 16,
            });
            try {
                const res = await im.raw();
                a.eq(res.width, 16);
                a.eq(res.height, 16);
                a.deep(pxAt(res, 0, 0), [5, 6, 7, 255]);
                a.deep(pxAt(res, 8, 8), [200, 100, 50, 255]);
                a.throws(() => im.affine([NaN, 0, 0, 1]), RangeError);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("toColorspace", (t) => {
        t.it("converts across all 6 ColorSpace values and validates pixel semantics", async (a) => {
            const solid = makeSolid(8, 8, 128, 64, 32, 255);
            for (const cs of ["srgb", "linear-rgb", "grayscale", "cmyk", "lab", "hsl"]) {
                const im = img.fromRaw(solid.data, { width: 8, height: 8, channels: 4 }).toColorspace(cs);
                try {
                    const res = await im.raw();
                    a.eq(res.width, 8);
                    a.eq(res.height, 8);
                    if (cs === "grayscale" && res.channels >= 3) {
                        const p = pxAt(res, 4, 4);
                        a.eq(p[0], p[1]);
                        a.eq(p[1], p[2]);
                    }
                    if (cs === "linear-rgb") {
                        const p = pxAt(res, 4, 4);
                        a.lt(p[0], 128);
                    }
                } finally {
                    im.dispose();
                }
            }
            const bad = img.fromRaw(solid.data, { width: 8, height: 8, channels: 4 });
            try {
                a.throws(() => bad.toColorspace("bogus"), TypeError);
            } finally {
                bad.dispose();
            }
        });
    });

    c.fn("blur", (t) => {
        t.it("smooths sharp step edge and rejects invalid sigma", async (a) => {
            const q = makeQuadrants(16, 16);
            const im = img.fromRaw(q.data, { width: 16, height: 16, channels: 4 }).blur(1.5);
            try {
                const res = await im.raw();
                const edge = pxAt(res, 7, 2);
                a.lt(edge[0], 255);
                a.gt(edge[1], 0);
                a.throws(() => im.blur(NaN), RangeError);
                a.throws(() => im.blur(-1), RangeError);
                a.throws(() => im.blur(101), RangeError);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("sharpen", (t) => {
        t.it("accepts numeric sigma and SharpenOptions object", async (a) => {
            const base = makeGradient(16, 16);
            const im1 = img.fromRaw(base.data, { width: 16, height: 16, channels: 4 }).sharpen(1.0);
            const im2 = img.fromRaw(base.data, { width: 16, height: 16, channels: 4 }).sharpen({ sigma: 1.2, flat: 1.0, jagged: 2.0 });
            try {
                const r1 = await im1.raw();
                const r2 = await im2.raw();
                a.eq(r1.width, 16);
                a.eq(r2.height, 16);
            } finally {
                im1.dispose();
                im2.dispose();
            }
        });
    });

    c.fn("median", (t) => {
        t.it("eliminates isolated impulse noise spike and validates kernel size", async (a) => {
            const noisy = makeSolid(9, 9, 40, 40, 40, 255);
            const mid = (4 * 9 + 4) * 4;
            noisy.data[mid] = 255;
            noisy.data[mid + 1] = 255;
            noisy.data[mid + 2] = 255;

            const im = img.fromRaw(noisy.data, { width: 9, height: 9, channels: 4 }).median(3);
            try {
                const res = await im.raw();
                a.deep(pxAt(res, 4, 4), [40, 40, 40, 255]);
                a.throws(() => im.median(0), RangeError);
                a.throws(() => im.median(66), RangeError);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("composite", (t) => {
        t.it("composites Uint8Array and Image layers across all 9 BlendMode values with opacity and tile", async (a) => {
            const base = makeSolid(16, 16, 100, 100, 100, 255);
            const basePng = await img.encode(base, "png");
            const red = makeSolid(4, 4, 200, 0, 0, 255);
            const redPng = await img.encode(red, "png");
            const redImg = img.fromRaw(red.data, { width: 4, height: 4, channels: 4 });

            try {
                const overIm = img.open(basePng).composite([{ input: redImg, left: 2, top: 2, blend: "over", opacity: 0.5 }]);
                try {
                    const rOver = await overIm.raw();
                    const p = pxAt(rOver, 3, 3);
                    a.ok(p[0] >= 145 && p[0] <= 155);
                    a.ok(p[1] >= 45 && p[1] <= 55);
                    a.deep(pxAt(rOver, 0, 0), [100, 100, 100, 255]);
                } finally {
                    overIm.dispose();
                }

                const modes = ["over", "in", "out", "atop", "xor", "dest-over", "multiply", "screen", "add"];
                for (const blend of modes) {
                    const im = img.open(basePng).composite([{ input: redPng, left: 0, top: 0, blend, tile: blend === "add" }]);
                    try {
                        const res = await im.raw();
                        a.eq(res.width, 16);
                        if (blend === "add") {
                            const p = pxAt(res, 10, 10);
                            a.eq(p[0], 255);
                            a.eq(p[1], 100);
                        }
                    } finally {
                        im.dispose();
                    }
                }

                const bad = img.open(basePng);
                try {
                    a.throws(() => bad.composite("not-array"), TypeError);
                } finally {
                    bad.dispose();
                }
            } finally {
                redImg.dispose();
            }
        });
    });

    c.fn("keepMetadata", (t) => {
        t.it("toggles metadata retention on pipeline output", async (a) => {
            const png = await img.encode(makeSolid(8, 8, 10, 20, 30, 255), "png");
            const im = img.open(png).keepMetadata(true).png();
            try {
                const buf = await im.toBuffer();
                a.eq((await img.metadata(buf)).width, 8);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("stripMetadata", (t) => {
        t.it("strips metadata on pipeline output", async (a) => {
            const png = await img.encode(makeSolid(8, 8, 10, 20, 30, 255), "png");
            const im = img.open(png).stripMetadata().png();
            try {
                const buf = await im.toBuffer();
                const meta = await img.metadata(buf);
                a.eq(meta.exif, undefined);
                a.eq(meta.icc, undefined);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("formats", (t) => {
        t.it("selects png, jpeg, webp, gif, bmp, tiff, and toFormat outputs", async (a) => {
            const png = await img.encode(makeGradient(12, 12), "png");
            const methods = [
                ["png", { compressionLevel: 3 }],
                ["jpeg", { quality: 85, chromaSubsampling: "4:2:0" }],
                ["webp", { lossless: true, effort: 1 }],
                ["gif", undefined],
                ["bmp", undefined],
                ["tiff", { compressionLevel: 4 }],
            ];
            for (const [name, opts] of methods) {
                const im = img.open(png)[name](opts);
                try {
                    const out = await im.toBuffer({ resolveWithObject: true });
                    a.expect(out.data).toBeInstanceOf(Uint8Array);
                    a.eq(out.info.format, name);
                    a.eq(out.info.width, 12);
                    a.eq(out.info.height, 12);
                } finally {
                    im.dispose();
                }
            }

            const viaToFmt = img.open(png).toFormat("bmp");
            try {
                const buf = await viaToFmt.toBuffer();
                a.eq((await img.metadata(buf)).format, "bmp");
                a.throws(() => viaToFmt.toFormat("bad-fmt"), TypeError);
            } finally {
                viaToFmt.dispose();
            }
        });
    });

    c.fn("toBuffer", (t) => {
        t.it("returns Uint8Array by default and { data, info } with resolveWithObject", async (a) => {
            const png = await img.encode(makeSolid(6, 6, 9, 8, 7, 255), "png");
            const im = img.open(png).png();
            try {
                const plain = await im.toBuffer();
                a.expect(plain).toBeInstanceOf(Uint8Array);
                const obj = await im.toBuffer({ resolveWithObject: true });
                a.expect(obj.data).toBeInstanceOf(Uint8Array);
                a.eq(obj.info.width, 6);
                a.eq(obj.info.height, 6);
                a.eq(obj.info.format, "png");
                await a.rejects(im.toBuffer({ bogus: 1 }), TypeError);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("raw", (t) => {
        t.it("returns RawPixels with exact width, height, channels, colorspace, and data", async (a) => {
            const solid = makeSolid(5, 3, 11, 22, 33, 255);
            const im = img.fromRaw(solid.data, { width: 5, height: 3, channels: 4 });
            try {
                const raw = await im.raw();
                a.eq(raw.width, 5);
                a.eq(raw.height, 3);
                a.eq(raw.channels, 4);
                a.eq(raw.colorspace, "srgb");
                a.expect(raw.data).toEqual(solid.data);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("metadata", (t) => {
        t.it("returns ImageMetadata matching the instance", async (a) => {
            const png = await img.encode(makeGradient(10, 8), "png");
            const im = img.open(png);
            try {
                const meta = await im.metadata();
                a.eq(meta.format, "png");
                a.eq(meta.width, 10);
                a.eq(meta.height, 8);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("pHash", (t) => {
        t.it("matches top-level pHash on the same image", async (a) => {
            const base = makeGradient(24, 24);
            const png = await img.encode(base, "png");
            const im = img.open(png);
            try {
                const hInst = await im.pHash();
                const hTop = await img.pHash(png);
                a.eq(hInst, hTop);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("dHash", (t) => {
        t.it("matches top-level dHash on the same image", async (a) => {
            const base = makeGradient(24, 24);
            const png = await img.encode(base, "png");
            const im = img.open(png);
            try {
                const dInst = await im.dHash();
                const dTop = await img.dHash(png);
                a.eq(dInst, dTop);
            } finally {
                im.dispose();
            }
        });
    });

    c.fn("dispose", (t) => {
        t.it("is idempotent and poisons subsequent sync and async operations", async (a) => {
            const solid = makeSolid(4, 4, 1, 2, 3, 255);
            const im = img.fromRaw(solid.data, { width: 4, height: 4, channels: 4 });
            im.dispose();
            im.dispose();
            a.throws(() => im.resize(2, 2), TypeError);
            a.throws(() => im.clone(), TypeError);
            await a.rejects(im.raw(), TypeError);
            await a.rejects(im.toBuffer(), TypeError);
            await a.rejects(im.metadata(), TypeError);
            await a.rejects(im.pHash(), TypeError);
            await a.rejects(im.dHash(), TypeError);
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across dyna:image operations", (a) => {
        const solid = makeSolid(4, 4, 10, 20, 30, 255);
        verify.prototypeIntegrity(a, () => {
            const im = img.fromRaw(solid.data, { width: 4, height: 4, channels: 4 });
            try {
                im.flip().flop().resize(2, 2);
                a.eq(img.hammingDistance("0000000000000000", "000000000000000f"), 4);
            } finally {
                im.dispose();
            }
        });
    });
});

m.run();
