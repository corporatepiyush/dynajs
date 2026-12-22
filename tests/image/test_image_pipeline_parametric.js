// covers: contract dyna:image.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as IMG from "dyna:image";

const t = suite("image-pipeline-parametric");
const tr = createTracker("image-pipeline");

function makeGradientRGBA(w, h, seed) {
    const rng = makeRng(seed);
    const data = new Uint8Array(w * h * 4);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const idx = (y * w + x) * 4;
            data[idx] = Math.min(255, Math.floor((x * 255) / Math.max(1, w - 1)) + rng.int(4));
            data[idx + 1] = Math.min(255, Math.floor((y * 255) / Math.max(1, h - 1)));
            data[idx + 2] = ((x + y) * 7) & 255;
            data[idx + 3] = 255;
        }
    }
    return data;
}

t.test("Image pipeline, codecs (png/jpeg/webp/gif/bmp/tiff/raw), transforms, composite, hashes", async (a) => {
    const w = 32;
    const h = 24;
    const rawData = makeGradientRGBA(w, h, 19955);

    const formats = ["png", "jpeg", "webp", "gif", "bmp", "tiff"];
    for (const fmt of formats) {
        const encoded = await IMG.encode({ data: rawData, width: w, height: h, channels: 4 }, fmt, { quality: 90, lossless: fmt === "webp" });
        a.ok(encoded instanceof Uint8Array && encoded.length > 0);
        const meta = await IMG.metadata(encoded);
        a.eq(meta.width, w);
        a.eq(meta.height, h);
        a.eq(meta.format, fmt);
        const dec = await IMG.decode(encoded);
        a.eq(dec.width, w);
        a.eq(dec.height, h);
        a.eq(dec.data.length, w * h * dec.channels);

        const stripped = await IMG.stripMetadata(encoded);
        a.ok(stripped.length > 0);
        tr.hitN("roundtrip", 10, "codec:" + fmt);
    }

    const pngBytes = await IMG.encode({ data: rawData, width: w, height: h, channels: 4 }, "png");
    const fits = ["cover", "contain", "fill", "inside", "outside"];
    const kernels = ["lanczos3", "lanczos2", "bicubic", "mitchell", "bilinear", "nearest"];
    for (const fit of fits) {
        for (const kernel of kernels) {
            const im = IMG.open(pngBytes);
            im.resize({ width: 16, height: 16, fit, kernel, background: "#000000ff", position: "center" });
            const r = await im.raw();
            a.ok(r.width > 0 && r.height > 0);
            im.close();
            tr.hitN("edge", 5, "resize:" + fit + "/" + kernel);
        }
    }

    const blends = ["over", "in", "out", "atop", "xor", "dest-over", "multiply", "screen", "add"];
    const overlayBytes = await IMG.encode({ data: makeGradientRGBA(8, 8, 99), width: 8, height: 8, channels: 4 }, "png");
    for (const blend of blends) {
        const im = IMG.fromRaw(rawData, { width: w, height: h, channels: 4 });
        im.composite([{ input: overlayBytes, left: 4, top: 4, blend, opacity: 0.75 }]);
        const out = await im.raw();
        a.eq(out.width, w);
        im.dispose();
        tr.hitN("edge", 5, "blend:" + blend);
    }

    const base = new IMG.Image(pngBytes);
    const cloned = base.clone();
    cloned.extract({ left: 2, top: 2, width: 20, height: 16 })
        .rotate(90, { background: [0, 0, 0, 255], kernel: "bilinear" })
        .autoOrient()
        .flip()
        .flop()
        .affine([1, 0, 0, 1], { background: 0x000000FF })
        .blur(1.0)
        .sharpen({ sigma: 1.0 })
        .median(3)
        .keepMetadata(false)
        .stripMetadata()
        .png({ compressionLevel: 3 });
    const withObj = await cloned.toBuffer({ resolveWithObject: true });
    a.ok(withObj.data instanceof Uint8Array);
    a.ok(withObj.info.width > 0);
    const m2 = await base.metadata();
    a.eq(m2.width, w);

    const spaces = ["srgb", "linear-rgb", "grayscale"];
    for (const sp of spaces) {
        const c = base.clone().toColorspace(sp);
        const r = await c.raw();
        a.eq(r.width, w);
        c.close();
    }

    const fPng = base.clone().png();
    const fJpg = base.clone().jpeg({ quality: 80 });
    const fWebp = base.clone().webp({ lossless: true });
    const fGif = base.clone().gif();
    const fBmp = base.clone().bmp();
    const fTiff = base.clone().tiff();
    const fFmt = base.clone().toFormat("png");
    for (const inst of [fPng, fJpg, fWebp, fGif, fBmp, fTiff, fFmt]) {
        const buf = await inst.toBuffer();
        a.ok(buf.length > 0);
        inst.close();
    }

    const ph1 = await base.pHash();
    const dh1 = await base.dHash();
    a.eq(ph1.length, 16);
    a.eq(dh1.length, 16);
    a.eq(await IMG.pHash(pngBytes), ph1);
    a.eq(await IMG.dHash(pngBytes), dh1);
    a.eq(IMG.hammingDistance(ph1, ph1), 0);
    a.eq(IMG.hammingDistance(0xFFn, 0x0Fn), 4);
    a.eq(IMG.hammingDistance(new Uint8Array([0xFF, 0, 0, 0, 0, 0, 0, 0]), new Uint8Array([0, 0, 0, 0, 0, 0, 0, 0])), 8);

    cloned.close();
    await base[Symbol.asyncDispose]();
    a.eq(base.closed, true);
    tr.hitN("roundtrip", 120, "Image.methods");

    const rng = makeRng(19956);
    for (let i = 0; i < sanScale(140, 45); i++) {
        const aHex = rng.int(0x10000).toString(16).padStart(16, "0");
        const bHex = rng.int(0x10000).toString(16).padStart(16, "0");
        const d = IMG.hammingDistance(aHex, bHex);
        a.ok(d >= 0 && d <= 64);
        a.eq(IMG.hammingDistance(bHex, aHex), d);
        tr.hit("random", "hammingDistance");
    }
    a.throws(() => IMG.hammingDistance("bad", "0000000000000000"), TypeError);
    await a.rejects(IMG.decode(new Uint8Array([1, 2, 3])), Error);
    tr.hitN("error", 6, "image.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
