// covers: contract dyna:canvas.* -- OffscreenCanvas, Path2D, ImageData, DOMMatrix, DOMPoint, DOMRect, FontFace
import { describeModule, gen, verify } from "dyna:test";
import * as canvas from "dyna:canvas";
import { makeTempDir, removeAll, writeFile } from "dyna:file";

const m = describeModule("dyna:canvas");

let tmpDir = null;

m.beforeAll(() => {
    tmpDir = makeTempDir("dyna-canvas-fn-spec-");
});

m.afterAll(() => {
    if (tmpDir) {
        removeAll(tmpDir);
        tmpDir = null;
    }
});

function swallow(p) {
    if (p && typeof p.catch === "function") p.catch(() => {});
    return p;
}

function pxAt(ctx, x, y) {
    return Array.from(ctx.getImageData(x, y, 1, 1).data);
}

// ============================================================================
// Geometry Interfaces Level 1
// ============================================================================

m.cls("DOMPointReadOnly", (c) => {
    c.fn("constructor", (t) => {
        t.it("stores x, y, z, w defaults and transforms points with matrixTransform", (a) => {
            const def = new canvas.DOMPointReadOnly();
            a.eq(def.x, 0);
            a.eq(def.y, 0);
            a.eq(def.z, 0);
            a.eq(def.w, 1);

            const pt = new canvas.DOMPointReadOnly(3, 4, 5, 1);
            a.eq(pt.x, 3);
            a.eq(pt.y, 4);
            a.eq(pt.z, 5);
            a.eq(pt.w, 1);

            const rot = pt.matrixTransform(new canvas.DOMMatrix().rotate(90));
            a.expect(rot).toBeInstanceOf(canvas.DOMPoint);
            a.near(rot.x, -4, 1e-9);
            a.near(rot.y, 3, 1e-9);

            const tr = pt.matrixTransform({ a: 2, b: 0, c: 0, d: 3, e: 10, f: -2 });
            a.eq(tr.x, 16);
            a.eq(tr.y, 10);
        });
    });
});

m.cls("DOMPoint", (c) => {
    c.fn("constructor", (t) => {
        t.it("allows mutating x, y, z, w and rejects call without new", (a) => {
            a.throws(() => canvas.DOMPoint(1, 2), TypeError);
            const pt = new canvas.DOMPoint(1, 2, 3, 4);
            pt.x = 10;
            pt.y = 20;
            pt.z = 30;
            pt.w = 2;
            a.eq(pt.x, 10);
            a.eq(pt.y, 20);
            a.eq(pt.z, 30);
            a.eq(pt.w, 2);
        });
    });
});

m.cls("DOMRectReadOnly", (c) => {
    c.fn("constructor", (t) => {
        t.it("computes top, right, bottom, left for positive and negative dimensions", (a) => {
            const pos = new canvas.DOMRectReadOnly(2, 3, 10, 20);
            a.eq(pos.x, 2);
            a.eq(pos.y, 3);
            a.eq(pos.width, 10);
            a.eq(pos.height, 20);
            a.eq(pos.left, 2);
            a.eq(pos.right, 12);
            a.eq(pos.top, 3);
            a.eq(pos.bottom, 23);

            const neg = new canvas.DOMRectReadOnly(10, 20, -4, -5);
            a.eq(neg.left, 6);
            a.eq(neg.right, 10);
            a.eq(neg.top, 15);
            a.eq(neg.bottom, 20);
        });
    });
});

m.cls("DOMRect", (c) => {
    c.fn("constructor", (t) => {
        t.it("updates computed edges when x, y, width, height mutate and rejects call without new", (a) => {
            a.throws(() => canvas.DOMRect(1, 2, 3, 4), TypeError);
            const r = new canvas.DOMRect(1, 2, 3, 4);
            r.x = 10;
            r.y = 20;
            r.width = 30;
            r.height = 40;
            a.eq(r.left, 10);
            a.eq(r.top, 20);
            a.eq(r.right, 40);
            a.eq(r.bottom, 60);
        });
    });
});

m.cls("DOMQuad", (c) => {
    c.fn("getBounds", (t) => {
        t.it("exposes p1..p4 DOMPoints, computes tight bounding DOMRect, and rejects call without new", (a) => {
            a.throws(() => canvas.DOMQuad(), TypeError);
            const q = new canvas.DOMQuad(
                { x: 1, y: 2 },
                { x: 7, y: 3 },
                { x: 5, y: 9 },
                { x: -1, y: 6 },
            );
            a.eq(q.p1.x, 1);
            a.eq(q.p2.y, 3);
            a.eq(q.p3.y, 9);
            a.eq(q.p4.x, -1);
            const b = q.getBounds();
            a.expect(b).toBeInstanceOf(canvas.DOMRect);
            a.eq(b.x, -1);
            a.eq(b.y, 2);
            a.eq(b.width, 8);
            a.eq(b.height, 7);
        });
    });
});

m.cls("DOMMatrixReadOnly", (c) => {
    c.fn("operations", (t) => {
        t.it("supports CSS string, array, dict init, immutable transforms, inverse, arrays, and fromMatrix", (a) => {
            const id = new canvas.DOMMatrixReadOnly();
            a.eq(id.isIdentity, true);
            a.eq(id.is2D, true);
            a.eq(id.m11, 1);
            a.eq(id.m22, 1);
            a.eq(id.m33, 1);
            a.eq(id.m44, 1);

            const parsed = new canvas.DOMMatrixReadOnly("translate(10px, 20px) scale(2, 3)");
            a.eq(parsed.isIdentity, false);
            a.eq(parsed.is2D, true);
            const p = parsed.transformPoint({ x: 5, y: 4 });
            a.eq(p.x, 20);
            a.eq(p.y, 32);

            const inv = parsed.inverse();
            const back = inv.transformPoint(p);
            a.near(back.x, 5, 1e-9);
            a.near(back.y, 4, 1e-9);

            a.expect(parsed.toFloat32Array()).toBeInstanceOf(Float32Array);
            a.eq(parsed.toFloat32Array().length, 16);
            a.expect(parsed.toFloat64Array()).toBeInstanceOf(Float64Array);
            a.eq(parsed.toFloat64Array().length, 16);
            a.expect(parsed.toString()).toStartWith("matrix(");

            const fromDict = canvas.DOMMatrixReadOnly.fromMatrix({ a: 2, b: 0, c: 0, d: 3, e: 4, f: 5 });
            a.eq(fromDict.m11, 2);
            a.eq(fromDict.m22, 3);
            a.eq(fromDict.m41, 4);
            a.eq(fromDict.m42, 5);

            a.expect(id.translate(3, 4)).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.scale(2, 3)).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.rotate(45)).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.skewX(15)).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.skewY(10)).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.flipX()).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.flipY()).toBeInstanceOf(canvas.DOMMatrix);
            a.expect(id.multiply(fromDict)).toBeInstanceOf(canvas.DOMMatrix);
            a.eq(id.isIdentity, true);

            // Roundtrip distinct 2D affine matrices through toFloat64Array -> DOMMatrix
            const matGen = gen.tuple(
                gen.int(-5, 5),
                gen.int(-5, 5),
                gen.int(-5, 5),
                gen.int(-5, 5),
                gen.int(-50, 50),
                gen.int(-50, 50),
            );
            verify.roundtrip(a, {
                encode: ([ma, mb, mc, md, me, mf]) => new canvas.DOMMatrixReadOnly([ma, mb, mc, md, me, mf]).toFloat64Array(),
                decode: (f64) => {
                    const out = new canvas.DOMMatrixReadOnly(Array.from(f64));
                    return [out.a, out.b, out.c, out.d, out.e, out.f];
                },
                gen: matGen,
                trials: 30,
                seed: 6101,
            });
        });
    });
});

m.cls("DOMMatrix", (c) => {
    c.fn("mutators", (t) => {
        t.it("mutates in place via translateSelf, scaleSelf, rotateSelf, multiplySelf, invertSelf, skewXSelf, skewYSelf", (a) => {
            const mat = new canvas.DOMMatrix([1, 0, 0, 1, 5, 6]);
            a.eq(mat.e, 5);
            a.eq(mat.f, 6);
            mat.a = 2;
            mat.d = 3;
            a.eq(mat.m11, 2);
            a.eq(mat.m22, 3);

            const ret = mat.translateSelf(4, 5).scaleSelf(2, 2).rotateSelf(90).skewXSelf(10).skewYSelf(5);
            a.eq(ret, mat);
            mat.multiplySelf({ a: 1, b: 0, c: 0, d: 1, e: 1, f: 2 });
            const pt = mat.transformPoint({ x: 3, y: 7 });
            const inv = mat.inverse();
            const restored = inv.transformPoint(pt);
            a.near(restored.x, 3, 1e-6);
            a.near(restored.y, 7, 1e-6);
            mat.invertSelf();
            const restored2 = mat.transformPoint(pt);
            a.near(restored2.x, 3, 1e-6);
            a.near(restored2.y, 7, 1e-6);
        });
    });
});

// ============================================================================
// Path2D, ImageData, CanvasGradient, CanvasPattern, TextMetrics, ImageBitmap
// ============================================================================

m.cls("Path2D", (c) => {
    c.fn("methods", (t) => {
        t.it("constructs from SVG path string or Path2D copy and supports all drawing primitives", (a) => {
            const ring = new canvas.Path2D("M 0 0 L 40 0 L 40 40 L 0 40 Z M 10 10 L 30 10 L 30 30 L 10 30 Z");
            const copy = new canvas.Path2D(ring);

            const oc = new canvas.OffscreenCanvas(80, 80);
            const ctx = oc.getContext("2d");
            a.eq(ctx.isPointInPath(ring, 5, 5, "evenodd"), true);
            a.eq(ctx.isPointInPath(ring, 20, 20, "evenodd"), false);
            a.eq(ctx.isPointInPath(copy, 20, 20, "nonzero"), true);

            const p = new canvas.Path2D();
            p.moveTo(4, 4);
            p.lineTo(36, 4);
            p.quadraticCurveTo(44, 20, 36, 36);
            p.bezierCurveTo(28, 44, 12, 44, 4, 36);
            p.closePath();
            p.rect(48, 8, 16, 16);
            p.roundRect(48, 32, 20, 16, [4, 2, 4, 2]);
            p.arc(20, 60, 10, 0, Math.PI * 2, false);
            p.arcTo(40, 60, 50, 70, 5);
            p.ellipse(62, 62, 10, 6, 0.25, 0, Math.PI * 2, false);
            p.addPath(new canvas.Path2D("M 0 0 L 6 6"), new canvas.DOMMatrix().translate(2, 2));

            ctx.fillStyle = "#ff0000";
            ctx.fill(p);
            a.deep(pxAt(ctx, 56, 16), [255, 0, 0, 255]);
            a.eq(ctx.isPointInStroke(p, 20, 4), true);
        });
    });
});

m.cls("ImageData", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs from dimensions or Uint8ClampedArray and exposes data, width, height, colorSpace", (a) => {
            const id1 = new canvas.ImageData(8, 6);
            a.eq(id1.width, 8);
            a.eq(id1.height, 6);
            a.eq(id1.colorSpace, "srgb");
            a.expect(id1.data).toBeInstanceOf(Uint8ClampedArray);
            a.eq(id1.data.length, 8 * 6 * 4);

            const buf = new Uint8ClampedArray(4 * 3 * 4).fill(128);
            const id2 = new canvas.ImageData(buf, 4);
            a.eq(id2.width, 4);
            a.eq(id2.height, 3);
            a.eq(id2.data[0], 128);

            const id3 = new canvas.ImageData(buf, 4, 3);
            a.eq(id3.width, 4);
            a.eq(id3.height, 3);

            verify.rejectsAll(a, (dims) => new canvas.ImageData(dims[0], dims[1]), [
                [0, 4],
                [4, 0],
                [-1, 4],
            ]);
        });
    });
});

m.cls("CanvasGradient", (c) => {
    c.fn("addColorStop", (t) => {
        t.it("renders linear, radial, and conic gradients with expected pixel colors and rejects direct new", (a) => {
            a.throws(() => new canvas.CanvasGradient(), TypeError);
            const oc = new canvas.OffscreenCanvas(64, 64);
            const ctx = oc.getContext("2d");

            const lg = ctx.createLinearGradient(0, 0, 64, 0);
            a.expect(lg).toBeInstanceOf(canvas.CanvasGradient);
            lg.addColorStop(0, "#ff0000");
            lg.addColorStop(1, "#0000ff");
            ctx.fillStyle = lg;
            ctx.fillRect(0, 0, 64, 32);
            const left = pxAt(ctx, 2, 16);
            const right = pxAt(ctx, 61, 16);
            a.gt(left[0], 220);
            a.lt(left[2], 40);
            a.gt(right[2], 220);
            a.lt(right[0], 40);

            const rg = ctx.createRadialGradient(16, 48, 1, 16, 48, 14);
            rg.addColorStop(0, "#ffffff");
            rg.addColorStop(1, "#000000");
            ctx.fillStyle = rg;
            ctx.fillRect(0, 32, 32, 32);
            a.gt(pxAt(ctx, 16, 48)[0], 200);

            const cg = ctx.createConicGradient(0, 48, 48);
            cg.addColorStop(0, "#00ff00");
            cg.addColorStop(0.5, "#ff00ff");
            cg.addColorStop(1, "#00ff00");
            ctx.fillStyle = cg;
            ctx.fillRect(32, 32, 32, 32);
            a.eq(pxAt(ctx, 48, 48)[3], 255);
        });
    });
});

m.cls("CanvasPattern", (c) => {
    c.fn("setTransform", (t) => {
        t.it("tiles source canvas with optional transform matrix and rejects direct new", (a) => {
            a.throws(() => new canvas.CanvasPattern(), TypeError);
            const tile = new canvas.OffscreenCanvas(4, 4);
            const tctx = tile.getContext("2d");
            tctx.fillStyle = "#00ffaa";
            tctx.fillRect(0, 0, 4, 4);

            const oc = new canvas.OffscreenCanvas(32, 32);
            const ctx = oc.getContext("2d");
            const pat = ctx.createPattern(tile, "repeat");
            a.expect(pat).toBeInstanceOf(canvas.CanvasPattern);
            pat.setTransform(new canvas.DOMMatrix().scale(2, 2));
            ctx.fillStyle = pat;
            ctx.fillRect(0, 0, 32, 32);
            a.deep(pxAt(ctx, 15, 15), [0, 255, 170, 255]);
        });
    });
});

m.cls("TextMetrics", (c) => {
    c.fn("properties", (t) => {
        t.it("exposes all 12 readonly metric properties via measureText and rejects direct new", (a) => {
            a.throws(() => new canvas.TextMetrics(), TypeError);
            const oc = new canvas.OffscreenCanvas(128, 64);
            const ctx = oc.getContext("2d");
            ctx.font = "16px sans-serif";
            const tm = ctx.measureText("DynaJS");
            a.expect(tm).toBeInstanceOf(canvas.TextMetrics);
            a.gt(tm.width, 0);
            a.gt(tm.fontBoundingBoxAscent, 0);
            const numericProps = [
                "width",
                "actualBoundingBoxLeft",
                "actualBoundingBoxRight",
                "actualBoundingBoxAscent",
                "actualBoundingBoxDescent",
                "fontBoundingBoxAscent",
                "fontBoundingBoxDescent",
                "emHeightAscent",
                "emHeightDescent",
                "alphabeticBaseline",
                "hangingBaseline",
                "ideographicBaseline",
            ];
            for (const prop of numericProps) {
                a.expect(tm[prop]).toBeTypeOf("number");
            }
        });
    });
});

m.cls("ImageBitmap", (c) => {
    c.fn("close", (t) => {
        t.it("exposes width/height, zeros them on close(), and rejects direct new", async (a) => {
            a.throws(() => new canvas.ImageBitmap(), TypeError);
            const oc = new canvas.OffscreenCanvas(16, 12);
            const bm = oc.transferToImageBitmap();
            try {
                a.expect(bm).toBeInstanceOf(canvas.ImageBitmap);
                a.eq(bm.width, 16);
                a.eq(bm.height, 12);
            } finally {
                bm.close();
            }
            a.eq(bm.width, 0);
            a.eq(bm.height, 0);
        });
    });
});

m.cls("FontFace", (c) => {
    c.fn("constructor", (t) => {
        t.it("exposes family, weight, style, status, rejects invalid bytes with status error, and integrates with FontFaceSet", async (a) => {
            a.throws(() => new canvas.FontFaceSet(), TypeError);
            const ffShort = new canvas.FontFace("SpecTestFont", new Uint8Array(16));
            a.eq(ffShort.family, "SpecTestFont");
            a.expect(ffShort.weight).toBeTypeOf("string");
            a.expect(ffShort.style).toBeTypeOf("string");
            a.eq(ffShort.status, "unloaded");
            await a.rejects(() => ffShort.load(), Error);
            a.eq(ffShort.status, "error");

            const ffBad = new canvas.FontFace("SpecBadFont", new Uint8Array(64));
            a.eq(ffBad.status, "unloaded");
            await a.rejects(() => ffBad.load(), Error);
            a.eq(ffBad.status, "error");

            a.expect(canvas.fonts).toBeInstanceOf(canvas.FontFaceSet);
            a.eq(canvas.fonts.add(ffShort), canvas.fonts);
            a.expect(canvas.fonts.check("12px sans-serif")).toBeTypeOf("boolean");
            const loaded = await canvas.fonts.load("12px sans-serif", "abc");
            a.expect(Array.isArray(loaded)).toBe(true);
            const ready = await canvas.fonts.ready;
            a.eq(ready, canvas.fonts);
        });
    });
});

// ============================================================================
// OffscreenCanvasRenderingContext2D
// ============================================================================

m.cls("OffscreenCanvasRenderingContext2D", (c) => {
    c.fn("stateAndStyles", (t) => {
        t.it("supports all 23 state properties, 26 composite ops, save/restore/reset, and getContextAttributes", (a) => {
            a.throws(() => new canvas.OffscreenCanvasRenderingContext2D(), TypeError);
            const oc = new canvas.OffscreenCanvas(64, 64);
            const ctx = oc.getContext("2d", { alpha: true, willReadFrequently: true, colorSpace: "srgb", desynchronized: false });
            a.eq(ctx.canvas, oc);
            const attrs = ctx.getContextAttributes();
            a.eq(attrs.alpha, true);

            ctx.globalAlpha = 0.5;
            a.near(ctx.globalAlpha, 0.5, 1e-6);

            const ops = [
                "source-over", "source-in", "source-out", "source-atop",
                "destination-over", "destination-in", "destination-out", "destination-atop",
                "lighter", "copy", "xor", "multiply", "screen", "overlay", "darken", "lighten",
                "color-dodge", "color-burn", "hard-light", "soft-light", "difference", "exclusion",
                "hue", "saturation", "color", "luminosity",
            ];
            for (const op of ops) {
                ctx.globalCompositeOperation = op;
                a.eq(ctx.globalCompositeOperation, op);
            }
            ctx.globalCompositeOperation = "source-over";

            ctx.fillStyle = "rebeccapurple";
            a.eq(ctx.fillStyle, "#663399");
            ctx.strokeStyle = "hsl(120 100% 50%)";
            a.eq(ctx.strokeStyle, "#00ff00");
            ctx.lineWidth = 3;
            ctx.lineCap = "round";
            ctx.lineJoin = "bevel";
            ctx.miterLimit = 6;
            ctx.lineDashOffset = 1.5;
            ctx.setLineDash([4, 2]);
            a.deep(ctx.getLineDash(), [4, 2]);
            a.throws(() => ctx.setLineDash("not-array"), TypeError);

            ctx.shadowBlur = 3;
            ctx.shadowOffsetX = 2;
            ctx.shadowOffsetY = 2;
            ctx.shadowColor = "rgba(0, 0, 0, 0.5)";
            ctx.imageSmoothingEnabled = false;
            ctx.imageSmoothingQuality = "high";
            ctx.font = "bold 14px sans-serif";
            ctx.textAlign = "center";
            ctx.textBaseline = "middle";
            ctx.direction = "ltr";
            ctx.filter = "none";
            ctx.letterSpacing = "1px";
            ctx.wordSpacing = "2px";

            a.eq(ctx.lineWidth, 3);
            a.eq(ctx.lineCap, "round");
            a.eq(ctx.lineJoin, "bevel");
            a.eq(ctx.miterLimit, 6);
            a.eq(ctx.lineDashOffset, 1.5);
            a.eq(ctx.shadowBlur, 3);
            a.eq(ctx.shadowOffsetX, 2);
            a.eq(ctx.shadowOffsetY, 2);
            a.eq(ctx.imageSmoothingEnabled, false);
            a.eq(ctx.imageSmoothingQuality, "high");
            a.eq(ctx.textAlign, "center");
            a.eq(ctx.textBaseline, "middle");
            a.eq(ctx.direction, "ltr");
            a.eq(ctx.filter, "none");
            a.eq(ctx.letterSpacing, "1px");
            a.eq(ctx.wordSpacing, "2px");

            ctx.save();
            ctx.globalAlpha = 0.25;
            ctx.lineWidth = 9;
            ctx.translate(12, 14);
            ctx.fillStyle = "#112233";
            ctx.strokeStyle = "#445566";
            ctx.filter = "blur(2px)";
            ctx.save();
            const gSaved = ctx.createLinearGradient(0, 0, 10, 0);
            gSaved.addColorStop(0, "#ff0000");
            gSaved.addColorStop(1, "#0000ff");
            ctx.fillStyle = gSaved;
            ctx.strokeStyle = "#abcdef";
            ctx.filter = "grayscale(100%)";
            a.eq(ctx.fillStyle, gSaved);
            a.eq(ctx.strokeStyle, "#abcdef");
            a.eq(ctx.filter, "grayscale(100%)");
            ctx.restore();
            a.eq(ctx.fillStyle, "#112233");
            a.eq(ctx.strokeStyle, "#445566");
            a.eq(ctx.filter, "blur(2px)");
            ctx.restore();
            a.near(ctx.globalAlpha, 0.5, 1e-6);
            a.eq(ctx.lineWidth, 3);
            a.eq(ctx.getTransform().isIdentity, true);
            a.eq(ctx.fillStyle, "#663399");
            a.eq(ctx.strokeStyle, "#00ff00");
            a.eq(ctx.filter, "none");
            // Extra restore on empty stack is a safe no-op
            ctx.restore();
            a.eq(ctx.fillStyle, "#663399");

            ctx.globalAlpha = 1;
            ctx.fillRect(0, 0, 10, 10);
            a.eq(pxAt(ctx, 5, 5)[3], 255);
            ctx.reset();
            a.eq(pxAt(ctx, 5, 5)[3], 0);
            a.eq(ctx.fillStyle, "#000000");
            a.eq(ctx.strokeStyle, "#000000");
            a.eq(ctx.filter, "none");
        });
    });

    c.fn("transformsAndDrawing", (t) => {
        t.it("applies transforms, rects, paths, clip, text, ImageData, and 3/5/9-arg drawImage with pixel checks", async (a) => {
            const oc = new canvas.OffscreenCanvas(64, 64);
            const ctx = oc.getContext("2d");

            ctx.translate(10, 10);
            ctx.scale(2, 2);
            ctx.rotate(Math.PI / 2);
            ctx.transform(1, 0, 0, 1, 1, 2);
            a.eq(ctx.getTransform().isIdentity, false);
            ctx.setTransform(1, 0, 0, 1, 4, 6);
            a.eq(ctx.getTransform().e, 4);
            ctx.setTransform(new canvas.DOMMatrix().translate(7, 8));
            a.eq(ctx.getTransform().f, 8);
            ctx.resetTransform();
            a.eq(ctx.getTransform().isIdentity, true);

            ctx.fillStyle = "#ff0000";
            ctx.fillRect(0, 0, 20, 20);
            a.deep(pxAt(ctx, 10, 10), [255, 0, 0, 255]);
            ctx.clearRect(0, 0, 10, 10);
            a.deep(pxAt(ctx, 5, 5), [0, 0, 0, 0]);
            ctx.strokeStyle = "#00ff00";
            ctx.lineWidth = 2;
            ctx.strokeRect(2, 2, 16, 16);

            ctx.save();
            ctx.beginPath();
            ctx.rect(32, 0, 16, 16);
            ctx.clip();
            ctx.fillStyle = "#0000ff";
            ctx.fillRect(0, 0, 64, 64);
            ctx.restore();
            a.deep(pxAt(ctx, 40, 8), [0, 0, 255, 255]);
            a.deep(pxAt(ctx, 55, 8), [0, 0, 0, 0]);

            ctx.beginPath();
            ctx.moveTo(4, 36);
            ctx.lineTo(24, 36);
            ctx.quadraticCurveTo(28, 46, 24, 56);
            ctx.bezierCurveTo(18, 60, 10, 60, 4, 56);
            ctx.closePath();
            ctx.roundRect(32, 32, 14, 14, 3);
            ctx.arc(54, 54, 6, 0, Math.PI * 2);
            ctx.arcTo(58, 36, 62, 42, 3);
            ctx.ellipse(42, 54, 6, 4, 0, 0, Math.PI * 2);
            ctx.fillStyle = "#ffff00";
            ctx.fill("nonzero");
            ctx.strokeStyle = "#ff00ff";
            ctx.lineWidth = 2;
            ctx.stroke();
            a.eq(ctx.isPointInPath(14, 46), true);
            a.eq(typeof ctx.isPointInStroke(14, 36), "boolean");
            const strokeP = new Path2D();
            strokeP.moveTo(0, 60);
            strokeP.lineTo(64, 60);
            ctx.strokeStyle = "#00ffff";
            ctx.lineWidth = 2;
            ctx.stroke(strokeP);
            a.deep(pxAt(ctx, 32, 60), [0, 255, 255, 255]);

            ctx.font = "14px sans-serif";
            ctx.fillStyle = "#ffffff";
            ctx.fillText("Hi", 2, 30, 50);
            ctx.strokeStyle = "#ff8800";
            ctx.strokeText("Yo", 24, 30, 50);

            const id = ctx.createImageData(4, 4);
            for (let i = 0; i < id.data.length; i += 4) {
                id.data[i] = 12;
                id.data[i + 1] = 34;
                id.data[i + 2] = 56;
                id.data[i + 3] = 255;
            }
            const idCopy = ctx.createImageData(id);
            a.eq(idCopy.width, 4);
            ctx.putImageData(id, 48, 0, 1, 1, 2, 2);
            a.deep(pxAt(ctx, 49, 1), [12, 34, 56, 255]);

            const src = new canvas.OffscreenCanvas(8, 8);
            const sctx = src.getContext("2d");
            sctx.fillStyle = "#10e070";
            sctx.fillRect(0, 0, 8, 8);
            ctx.drawImage(src, 0, 0);
            a.deep(pxAt(ctx, 4, 4), [0x10, 0xe0, 0x70, 255]);
            ctx.drawImage(src, 16, 0, 8, 8);
            ctx.drawImage(src, 0, 0, 8, 8, 24, 0, 8, 8);
            a.deep(pxAt(ctx, 28, 4), [0x10, 0xe0, 0x70, 255]);

            a.throws(() => ctx.getImageData(0, 0, 0, 4), RangeError);
            a.throws(() => ctx.createImageData(0, 4), RangeError);
        });
    });
});

// ============================================================================
// OffscreenCanvas & top-level helpers
// ============================================================================

m.cls("OffscreenCanvas", (c) => {
    c.fn("exportAndResize", (t) => {
        t.it("supports width/height resize, toBuffer, toDataURL, convertToBlob, and transferToImageBitmap", async (a) => {
            a.throws(() => canvas.OffscreenCanvas(10, 10), TypeError);
            a.throws(() => new canvas.OffscreenCanvas(100000, 100000), RangeError);

            const oc = new canvas.OffscreenCanvas(20, 16);
            a.eq(oc.getContext("webgl"), null);
            a.throws(() => oc.getContext("2d", { bogus: 1 }), TypeError);

            const ctx = oc.getContext("2d");
            ctx.fillStyle = "#204080";
            ctx.fillRect(0, 0, 20, 16);

            const png = oc.toBuffer("image/png");
            a.expect(png).toStartWithBytes(new Uint8Array([0x89, 0x50, 0x4e, 0x47]));
            const jpg = oc.toBuffer("image/jpeg", { quality: 0.85 });
            a.expect(jpg).toStartWithBytes(new Uint8Array([0xff, 0xd8]));

            const url = oc.toDataURL("image/png");
            a.expect(url).toStartWith("data:image/png;base64,");

            const blobPng = await oc.convertToBlob({ type: "image/png" });
            a.eq(blobPng.type, "image/png");
            a.gt(blobPng.size, 20);
            const blobWebp = await oc.convertToBlob({ type: "image/webp", quality: 0.8 });
            a.eq(blobWebp.type, "image/webp");
            a.throws(() => oc.convertToBlob({ bogus: 1 }), TypeError);

            oc.width = 12;
            oc.height = 10;
            a.eq(oc.width, 12);
            a.eq(oc.height, 10);

            const bm = oc.transferToImageBitmap();
            try {
                a.eq(bm.width, 12);
                a.eq(bm.height, 10);
            } finally {
                bm.close();
            }
        });
    });
});

m.fn("createCanvas", (t) => {
    t.it("creates an OffscreenCanvas with requested dimensions", (a) => {
        const oc = canvas.createCanvas(32, 24);
        a.expect(oc).toBeInstanceOf(canvas.OffscreenCanvas);
        a.eq(oc.width, 32);
        a.eq(oc.height, 24);
    });
});

m.fn("createImageBitmap", (t) => {
    t.it("decodes PNG bytes and OffscreenCanvas with CreateImageBitmapOptions and rejects bad bytes", async (a) => {
        const oc = canvas.createCanvas(16, 16);
        const ctx = oc.getContext("2d");
        ctx.fillStyle = "#ff0000";
        ctx.fillRect(0, 0, 16, 8);
        ctx.fillStyle = "#0000ff";
        ctx.fillRect(0, 8, 16, 8);
        const png = oc.toBuffer("image/png");

        const bm1 = await canvas.createImageBitmap(png, {
            imageOrientation: "flipY",
            premultiplyAlpha: "default",
            colorSpaceConversion: "default",
            resizeWidth: 8,
            resizeHeight: 8,
            resizeQuality: "high",
        });
        try {
            a.expect(bm1).toBeInstanceOf(canvas.ImageBitmap);
            a.eq(bm1.width, 8);
            a.eq(bm1.height, 8);
            const check = canvas.createCanvas(8, 8);
            const cctx = check.getContext("2d");
            cctx.drawImage(bm1, 0, 0);
            // flipY swaps top red half with bottom blue half
            a.deep(pxAt(cctx, 4, 1), [0, 0, 255, 255]);
            a.deep(pxAt(cctx, 4, 6), [255, 0, 0, 255]);
        } finally {
            bm1.close();
        }

        const rect = canvas.createCanvas(16, 8);
        const rctx = rect.getContext("2d");
        rctx.fillStyle = "#00ff00";
        rctx.fillRect(0, 0, 16, 8);
        const bmAspectW = await canvas.createImageBitmap(rect, { resizeWidth: 8, resizeQuality: "pixelated" });
        try {
            a.eq(bmAspectW.width, 8);
            a.eq(bmAspectW.height, 4);
        } finally {
            bmAspectW.close();
        }
        const bmAspectH = await canvas.createImageBitmap(rect, { resizeHeight: 4 });
        try {
            a.eq(bmAspectH.width, 8);
            a.eq(bmAspectH.height, 4);
        } finally {
            bmAspectH.close();
        }

        const bm2 = await canvas.createImageBitmap(oc);
        try {
            a.eq(bm2.width, 16);
            a.eq(bm2.height, 16);
        } finally {
            bm2.close();
        }

        a.throws(() => canvas.createImageBitmap(oc, { bogus: 1 }), TypeError);
        a.throws(() => canvas.createImageBitmap(oc, { imageOrientation: "bad" }), TypeError);
        a.throws(() => canvas.createImageBitmap(oc, { premultiplyAlpha: "bad" }), TypeError);
        a.throws(() => canvas.createImageBitmap(oc, { colorSpaceConversion: "bad" }), TypeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeQuality: "bad" }), TypeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeWidth: 0 }), RangeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeWidth: -4 }), RangeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeWidth: NaN }), RangeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeWidth: Infinity }), RangeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeHeight: 0 }), RangeError);
        a.throws(() => canvas.createImageBitmap(oc, { resizeHeight: -2 }), RangeError);
        a.throws(() => canvas.createImageBitmap(new Uint8Array([1, 2, 3, 4])), TypeError);
        verify.hostileArgs(a, (x) => swallow(canvas.createImageBitmap(x)));
    });
});

m.fn("loadImage", (t) => {
    t.it("loads ImageBitmap from Uint8Array and from a PNG file on disk, and rejects corrupt bytes", async (a) => {
        const oc = canvas.createCanvas(10, 10);
        const ctx = oc.getContext("2d");
        ctx.fillStyle = "#00cc44";
        ctx.fillRect(0, 0, 10, 10);
        const png = oc.toBuffer("image/png");

        const bmMem = await canvas.loadImage(png);
        try {
            a.eq(bmMem.width, 10);
            a.eq(bmMem.height, 10);
        } finally {
            bmMem.close();
        }

        const pngPath = tmpDir.join("sample.png").toString();
        writeFile(pngPath, png);
        const bmFile = await canvas.loadImage(pngPath);
        try {
            a.eq(bmFile.width, 10);
            a.eq(bmFile.height, 10);
        } finally {
            bmFile.close();
        }

        a.throws(() => canvas.loadImage(new Uint8Array([1, 2, 3, 4])), TypeError);
        verify.hostileArgs(a, (x) => swallow(canvas.loadImage(x)));
    });
});

m.fn("registerFont", (t) => {
    t.it("enforces strict option bags and rejects missing or invalid font files", (a) => {
        a.throws(() => canvas.registerFont("/no/such/font.ttf", { bogus: 1 }), TypeError);
        a.throws(() => canvas.registerFont("/no/such/font.ttf", { family: "Missing", weight: "bold", style: "normal" }), Error);
        verify.hostileArgs(a, (x) => canvas.registerFont(x, { family: "Test" }));
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across dyna:canvas operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const oc = canvas.createCanvas(8, 8);
            const ctx = oc.getContext("2d");
            ctx.fillStyle = "#abcdef";
            ctx.fillRect(0, 0, 8, 8);
            const bm = oc.transferToImageBitmap();
            try {
                a.eq(bm.width, 8);
            } finally {
                bm.close();
            }
        });
    });
});

m.run();
