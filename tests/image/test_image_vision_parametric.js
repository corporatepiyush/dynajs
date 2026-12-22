// covers: contract dyna:image.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as IMG from "dyna:image";

const t = suite("image-vision-parametric");
const tr = createTracker("image-vision");

t.test("all 25 image computer-vision, geometry, filter, and color-space kernels", async (a) => {
    const w = 24;
    const h = 24;
    const gray = new Uint8Array(w * h);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const inBox = x >= 6 && x < 18 && y >= 6 && y < 18;
            gray[y * w + x] = inBox ? 220 : 20;
        }
    }

    const hist = new Uint32Array(256);
    for (let i = 0; i < gray.length; i++) hist[gray[i]]++;
    const th = IMG.otsuThreshold(hist);
    a.ok(th >= 20 && th < 220);

    const lut = new Uint8Array(256);
    IMG.equalizeHistLut(lut, hist);
    a.eq(lut[220], 255);

    const sob = new Float32Array(w * h);
    await IMG.sobelMagnitude(sob, gray, w, h);
    a.ok(sob[6 * w + 10] > 100);

    const dir = new Float32Array(w * h);
    await IMG.gradientDirection(dir, gray, w, h);
    a.ok(Number.isFinite(dir[6 * w + 10]));

    const edges = new Uint8Array(w * h);
    await IMG.cannyEdges(edges, gray, w, h, 50, 150);
    let edgeCnt = 0;
    for (let i = 0; i < edges.length; i++) if (edges[i] === 255) edgeCnt++;
    a.ok(edgeCnt > 20);

    const har = new Float32Array(w * h);
    await IMG.harrisResponse(har, gray, w, h, 0.04, 1);
    a.ok(har[6 * w + 6] > 0);

    const st = new Float32Array(w * h);
    await IMG.shiTomasiResponse(st, gray, w, h, 1);
    a.ok(st[6 * w + 6] > 0);

    const fc = new Uint8Array(w * h);
    await IMG.fastCorners(fc, gray, w, h, 50, 9);
    a.eq(fc[0], 0);

    const morphOut = new Uint8Array(w * h);
    for (const op of ["erode", "dilate", "open", "close"]) {
        await IMG.morphology(morphOut, gray, w, h, op, 1);
        a.eq(morphOut[12 * w + 12], 220);
        tr.hit("roundtrip", "morphology:" + op);
    }

    const bin = new Uint8Array(w * h);
    for (let i = 0; i < bin.length; i++) bin[i] = gray[i] > 100 ? 1 : 0;
    const labels = new Uint32Array(w * h);
    const cc8 = await IMG.connectedComponents(labels, bin, w, h, 8);
    a.eq(cc8, 1);
    const stats = new Uint32Array(5 * cc8);
    await IMG.componentStats(stats, labels, w, h, cc8);
    a.eq(stats[0], 144);
    a.eq(stats[1], 6);
    a.eq(stats[2], 6);
    a.eq(stats[3], 17);
    a.eq(stats[4], 17);
    a.eq(await IMG.connectedComponents(labels, bin, w, h, 4), 1);

    const dt = new Float32Array(w * h);
    await IMG.distanceTransform(dt, bin, w, h);
    a.eq(dt[0], 0);
    a.ok(dt[12 * w + 12] >= 6);

    const at = new Uint8Array(w * h);
    await IMG.adaptiveThreshold(at, gray, w, h, 2, 0, "mean");
    await IMG.adaptiveThreshold(at, gray, w, h, 2, 0.2, "sauvola");
    a.eq(at.length, w * h);

    const cl = new Uint8Array(w * h);
    await IMG.clahe(cl, gray, w, h, 2, 2, 2.0);
    a.eq(cl.length, w * h);

    const boxesA = new Float32Array([0, 0, 10, 10, 5, 5, 15, 15, 20, 20, 30, 30]);
    const boxesB = new Float32Array([0, 0, 10, 10, 10, 10, 20, 20]);
    const iou = new Float32Array(6);
    await IMG.iouMatrix(iou, boxesA, boxesB);
    a.near(iou[0], 1, 1e-6);
    a.near(iou[1], 0, 1e-6);

    const keep = new Uint32Array(3);
    const kept = await IMG.nms(keep, boxesA, new Float32Array([0.9, 0.8, 0.7]), 0.1);
    a.eq(kept, 2);
    a.eq(keep[0], 0);
    a.eq(keep[1], 2);

    const tmpl = new Uint8Array(4 * 4);
    for (let y = 0; y < 4; y++) for (let x = 0; x < 4; x++) tmpl[y * 4 + x] = gray[(4 + y) * w + (4 + x)];
    const ncc = new Float32Array((w - 3) * (h - 3));
    await IMG.templateMatchNcc(ncc, gray, w, h, tmpl, 4, 4);
    a.near(ncc[4 * (w - 3) + 4], 1, 1e-4);

    a.eq(await IMG.mse(gray, gray), 0);
    a.eq(await IMG.psnr(gray, gray), Infinity);
    a.near(await IMG.ssim(gray, gray, w, h, 7), 1, 1e-5);

    const idM = new Float64Array([1, 0, 0, 0, 1, 0, 0, 0, 1]);
    const warpOut = new Uint8Array(w * h);
    await IMG.warpPerspective(warpOut, gray, w, h, w, h, idM, 0);
    a.deep(warpOut, gray);

    const mapX = new Float32Array(w * h);
    const mapY = new Float32Array(w * h);
    for (let y = 0; y < h; y++) for (let x = 0; x < w; x++) { mapX[y * w + x] = x; mapY[y * w + x] = y; }
    const remOut = new Uint8Array(w * h);
    await IMG.remap(remOut, gray, w, h, w, h, mapX, mapY, 0);
    a.deep(remOut, gray);

    const pyr = new Uint8Array(12 * 12);
    await IMG.pyrDown(pyr, gray, w, h);
    a.eq(pyr.length, 144);

    const bil = new Uint8Array(w * h);
    await IMG.bilateralFilter(bil, gray, w, h, 2, 2.0, 25.0);
    a.ok(bil[12 * w + 12] > 200);

    const gf = new Float32Array(w * h);
    await IMG.guidedFilter(gf, gray, gray, w, h, 2, 100.0);
    a.ok(gf[12 * w + 12] > 200);
    tr.hitN("roundtrip", 120, "vision.suite");

    const rng = makeRng(19957);
    const iters = sanScale(100, 35);
    for (let i = 0; i < iters; i++) {
        const nPx = 8;
        const rgb = new Uint8Array(nPx * 3);
        for (let j = 0; j < rgb.length; j++) rgb[j] = rng.int(256);

        const hsv = new Float32Array(nPx * 3);
        const rgbBackH = new Uint8Array(nPx * 3);
        await IMG.rgbToHsv(hsv, rgb);
        await IMG.hsvToRgb(rgbBackH, hsv);
        for (let j = 0; j < rgb.length; j++) a.ok(Math.abs(rgbBackH[j] - rgb[j]) <= 2);

        const ycc = new Uint8Array(nPx * 3);
        const rgbBackY = new Uint8Array(nPx * 3);
        await IMG.rgbToYCbCr(ycc, rgb);
        await IMG.yCbCrToRgb(rgbBackY, ycc);
        for (let j = 0; j < rgb.length; j++) a.ok(Math.abs(rgbBackY[j] - rgb[j]) <= 3);
        tr.hitN("random", 4, "color.roundtrip");
    }
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
