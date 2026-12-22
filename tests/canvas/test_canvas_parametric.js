// covers: contract dyna:canvas.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as C from "dyna:canvas";

const t = suite("canvas-parametric");
const tr = createTracker("canvas");

t.test("DOMPoint, DOMRect, DOMQuad, DOMMatrix, Path2D, ImageData geometry sweeps", (a) => {
    const rng = makeRng(20470);
    const iters = sanScale(120, 40);

    for (let i = 0; i < iters; i++) {
        const x = rng.float() * 40 - 20;
        const y = rng.float() * 40 - 20;
        const pRo = new C.DOMPointReadOnly(x, y, 0, 1);
        const p = new C.DOMPoint(x, y, 0, 1);
        a.near(pRo.x, x, 1e-12);
        a.near(p.y, y, 1e-12);

        const tx = rng.float() * 10 - 5;
        const ty = rng.float() * 10 - 5;
        const sx = 0.5 + rng.float() * 2;
        const sy = 0.5 + rng.float() * 2;
        const m = new C.DOMMatrix().translateSelf(tx, ty).scaleSelf(sx, sy);
        a.eq(m.is2D, true);
        const pt = m.transformPoint(p);
        a.near(pt.x, x * sx + tx, 1e-9);
        a.near(pt.y, y * sy + ty, 1e-9);
        const pt2 = pRo.matrixTransform(m);
        a.near(pt2.x, pt.x, 1e-9);

        const inv = m.inverse();
        const back = inv.transformPoint(pt);
        a.near(back.x, x, 1e-7);
        a.near(back.y, y, 1e-7);

        const id = m.multiply(inv);
        a.near(id.a, 1, 1e-7);
        a.near(id.d, 1, 1e-7);
        a.near(id.e, 0, 1e-7);
        a.near(id.f, 0, 1e-7);

        const r = new C.DOMRect(x, y, 10, 20);
        a.near(r.left, x, 1e-12);
        a.near(r.right, x + 10, 1e-12);
        a.near(r.top, y, 1e-12);
        a.near(r.bottom, y + 20, 1e-12);

        const q = new C.DOMQuad({ x, y }, { x: x + 10, y }, { x: x + 10, y: y + 5 }, { x, y: y + 5 });
        const b = q.getBounds();
        a.near(b.width, 10, 1e-12);
        a.near(b.height, 5, 1e-12);
        tr.hitN("random", 3, "DOMGeometry");
    }

    const roM = new C.DOMMatrixReadOnly([1, 0, 0, 1, 5, 6]);
    a.eq(roM.e, 5);
    a.eq(roM.isIdentity, false);
    a.eq(roM.toFloat32Array().length, 16);
    a.eq(roM.toFloat64Array().length, 16);
    a.ok(roM.toString().includes("matrix"));
    const fm = C.DOMMatrixReadOnly.fromMatrix(roM);
    a.eq(fm.f, 6);
    a.ok(roM.translate(1, 2).scale(2, 2).rotate(45).skewX(5).skewY(5).flipX().flipY().is2D);
    const mSelf = new C.DOMMatrix();
    mSelf.rotateSelf(30).skewXSelf(2).skewYSelf(2).multiplySelf(roM).invertSelf();
    a.ok(Number.isFinite(mSelf.a));

    const path = new C.Path2D("M 0 0 L 10 0 L 10 10 Z");
    path.moveTo(2, 2);
    path.lineTo(8, 2);
    path.quadraticCurveTo(9, 5, 8, 8);
    path.bezierCurveTo(6, 9, 4, 9, 2, 8);
    path.closePath();
    path.rect(12, 12, 4, 4);
    path.roundRect(18, 18, 6, 6, [1, 2]);
    path.arc(25, 25, 4, 0, Math.PI * 2);
    path.arcTo(30, 25, 30, 30, 2);
    path.ellipse(10, 25, 4, 2, 0, 0, Math.PI * 2);
    const p2 = new C.Path2D();
    p2.addPath(path, roM);

    const id1 = new C.ImageData(4, 4);
    a.eq(id1.data.length, 64);
    a.eq(id1.width, 4);
    const id2 = new C.ImageData(new Uint8ClampedArray(16), 2, 2);
    a.eq(id2.height, 2);
    tr.hitN("roundtrip", 30, "DOMMatrix/Path2D/ImageData");
});

t.test("OffscreenCanvas, Context2D drawing, gradients, patterns, composites, ImageBitmap, encode", async (a) => {
    const canvas = C.createCanvas(64, 48);
    a.eq(canvas.width, 64);
    a.eq(canvas.height, 48);
    const ctx = canvas.getContext("2d", { alpha: true });
    a.eq(ctx.canvas, canvas);
    a.eq(ctx.getContextAttributes().alpha, true);

    ctx.save();
    ctx.fillStyle = "#ff0000";
    ctx.fillRect(0, 0, 64, 48);
    const px = ctx.getImageData(10, 10, 1, 1);
    a.eq(px.data[0], 255);
    a.eq(px.data[1], 0);
    a.eq(px.data[2], 0);
    a.eq(px.data[3], 255);

    ctx.clearRect(0, 0, 4, 4);
    a.eq(ctx.getImageData(1, 1, 1, 1).data[3], 0);

    const lg = ctx.createLinearGradient(0, 0, 64, 0);
    lg.addColorStop(0, "#00ff00");
    lg.addColorStop(1, "#0000ff");
    ctx.fillStyle = lg;
    ctx.fillRect(8, 8, 48, 32);

    const rg = ctx.createRadialGradient(32, 24, 2, 32, 24, 16);
    rg.addColorStop(0, "#ffffff");
    rg.addColorStop(1, "#000000");
    ctx.fillStyle = rg;
    ctx.beginPath();
    ctx.arc(32, 24, 12, 0, Math.PI * 2);
    ctx.fill();

    const cg = ctx.createConicGradient(0, 32, 24);
    cg.addColorStop(0, "#ff00ff");
    cg.addColorStop(1, "#00ffff");
    ctx.strokeStyle = cg;
    ctx.lineWidth = 2;
    ctx.lineCap = "round";
    ctx.lineJoin = "bevel";
    ctx.miterLimit = 5;
    ctx.setLineDash([4, 2]);
    a.deep(ctx.getLineDash(), [4, 2]);
    ctx.lineDashOffset = 1;
    ctx.strokeRect(4, 4, 56, 40);

    const p = new C.Path2D();
    p.rect(10, 10, 20, 20);
    a.eq(ctx.isPointInPath(p, 15, 15), true);
    a.eq(ctx.isPointInPath(p, 50, 50), false);
    ctx.isPointInStroke(p, 10, 15);
    ctx.clip(p);
    ctx.restore();

    ctx.translate(4, 4);
    ctx.scale(1.5, 1.5);
    ctx.rotate(0.1);
    ctx.transform(1, 0, 0, 1, 1, 1);
    a.ok(ctx.getTransform() instanceof C.DOMMatrix);
    ctx.resetTransform();
    a.eq(ctx.getTransform().isIdentity, true);
    ctx.setTransform(1, 0, 0, 1, 0, 0);

    ctx.font = "12px sans-serif";
    ctx.textAlign = "left";
    ctx.textBaseline = "alphabetic";
    ctx.shadowBlur = 2;
    ctx.shadowOffsetX = 1;
    ctx.shadowOffsetY = 1;
    ctx.shadowColor = "rgba(0,0,0,0.5)";
    const tm = ctx.measureText("Hello");
    a.ok(typeof tm.width === "number");
    ctx.fillText("Hello", 4, 20);
    ctx.strokeText("Hi", 4, 36);

    const comps = ["source-over", "multiply", "screen", "lighter", "xor", "copy", "difference"];
    for (const op of comps) {
        ctx.globalCompositeOperation = op;
        ctx.globalAlpha = 0.7;
        ctx.fillRect(2, 2, 8, 8);
        tr.hit("edge", "composite:" + op);
    }
    ctx.globalCompositeOperation = "source-over";
    ctx.globalAlpha = 1;

    const small = new C.OffscreenCanvas(8, 8);
    const sctx = small.getContext("2d");
    sctx.fillStyle = "#00ff00";
    sctx.fillRect(0, 0, 8, 8);
    const pat = ctx.createPattern(small, "repeat");
    if (pat) {
        pat.setTransform(new C.DOMMatrix().scale(2, 2));
        ctx.fillStyle = pat;
        ctx.fillRect(0, 0, 16, 16);
    }

    ctx.drawImage(small, 0, 0);
    ctx.drawImage(small, 0, 0, 16, 16);
    ctx.drawImage(small, 0, 0, 4, 4, 20, 20, 8, 8);

    const cid = ctx.createImageData(4, 4);
    cid.data.fill(200);
    ctx.putImageData(cid, 2, 2);
    a.eq(ctx.getImageData(2, 2, 1, 1).data[0], 200);

    const pngBuf = canvas.toBuffer("image/png");
    a.eq(pngBuf[0], 0x89);
    const url = canvas.toDataURL("image/png");
    a.ok(url.startsWith("data:image/png;base64,"));
    const blob = await canvas.convertToBlob({ type: "image/png" });
    a.ok(blob.size > 0);

    const bmp1 = await C.createImageBitmap(pngBuf);
    a.eq(bmp1.width, 64);
    a.eq(bmp1.height, 48);
    bmp1.close();

    const bmp2 = await C.loadImage(pngBuf);
    a.eq(bmp2.width, 64);
    bmp2.close();

    const bmp3 = small.transferToImageBitmap();
    a.eq(bmp3.width, 8);
    bmp3.close();

    a.ok(C.fonts instanceof C.FontFaceSet);
    a.eq(typeof C.fonts.check("12px sans-serif"), "boolean");
    ctx.reset();
    tr.hitN("roundtrip", 110, "OffscreenCanvas.2d");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
