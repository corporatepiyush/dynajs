// covers: contract dyna:canvas.* -- async pool offload for convertToBlob, createImageBitmap, loadImage
import { describeModule } from "dyna:test";
import * as canvas from "dyna:canvas";
import { makeTempDir, removeAll, writeFile } from "dyna:file";

const PENDING = Symbol("pending");
const m = describeModule("dyna:canvas-async");
let tmpDir = null;

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-canvas-async");
});

m.afterAll(() => {
    if (tmpDir) removeAll(tmpDir.toString());
});

function makeGradientCanvas(w, h) {
    const oc = new canvas.OffscreenCanvas(w, h);
    const ctx = oc.getContext("2d");
    const grad = ctx.createLinearGradient(0, 0, w, h);
    grad.addColorStop(0, "#ff3300");
    grad.addColorStop(0.5, "#00aa55");
    grad.addColorStop(1, "#0044ff");
    ctx.fillStyle = grad;
    ctx.fillRect(0, 0, w, h);
    return oc;
}

m.fn("convertToBlob", (t) => {
    t.it("runs off JS thread and snapshots canvas before subsequent draws", async (a) => {
        const oc = makeGradientCanvas(1280, 720);
        const ctx = oc.getContext("2d");

        const p = oc.convertToBlob({ type: "image/png" });
        const race0 = await Promise.race([p, Promise.resolve(PENDING)]);
        a.eq(race0, PENDING, "convertToBlob must leave the JS thread before settling");

        ctx.fillStyle = "#0000ff";
        ctx.fillRect(0, 0, 1280, 720);

        const blob = await p;
        a.ok(blob.size > 1000);
        a.eq(blob.type, "image/png");

        const bytes = new Uint8Array(await blob.arrayBuffer());
        const bm = await canvas.createImageBitmap(bytes);
        try {
            a.eq(bm.width, 1280);
            a.eq(bm.height, 720);
            const check = new canvas.OffscreenCanvas(4, 4);
            const c2 = check.getContext("2d");
            c2.drawImage(bm, 0, 0, 4, 4, 0, 0, 4, 4);
            const d = c2.getImageData(0, 0, 1, 1).data;
            a.ok(d[0] > 200 && d[2] < 50, `snapshot pixel expected red-ish, got rgba(${d[0]},${d[1]},${d[2]},${d[3]})`);
        } finally {
            bm.close();
        }
    });
});

m.fn("createImageBitmap", (t) => {
    t.it("decodes and resizes off JS thread", async (a) => {
        const oc = makeGradientCanvas(640, 360);
        const png = oc.toBuffer("image/png");
        const p = canvas.createImageBitmap(png, { resizeWidth: 320, resizeHeight: 180 });
        const race0 = await Promise.race([p, Promise.resolve(PENDING)]);
        a.eq(race0, PENDING, "createImageBitmap must leave the JS thread before settling");
        const bm = await p;
        try {
            a.eq(bm.width, 320);
            a.eq(bm.height, 180);
        } finally {
            bm.close();
        }
    });
});

m.fn("loadImage", (t) => {
    t.it("reads file and decodes off JS thread", async (a) => {
        const oc = makeGradientCanvas(640, 360);
        const png = oc.toBuffer("image/png");
        const pngPath = tmpDir.join("big.png").toString();
        writeFile(pngPath, png);

        const p = canvas.loadImage(pngPath);
        const race0 = await Promise.race([p, Promise.resolve(PENDING)]);
        a.eq(race0, PENDING, "loadImage(path) must leave the JS thread before settling");
        const bm = await p;
        try {
            a.eq(bm.width, 640);
            a.eq(bm.height, 360);
        } finally {
            bm.close();
        }
    });
});

await m.run();
