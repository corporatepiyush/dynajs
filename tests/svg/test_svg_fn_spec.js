// covers: contract dyna:svg.* -- function-level spec for render and renderRGBA
import { describeModule, TestRng, verify } from "dyna:test";
import * as svg from "dyna:svg";
import { decodePNG } from "../lib/svg_png.js";

const m = describeModule("dyna:svg");
const encText = new TextEncoder();

const RECT_SVG =
    '<svg xmlns="http://www.w3.org/2000/svg" width="4" height="2">' +
    '<rect width="2" height="2" fill="#ff0000"/>' +
    '<rect x="2" width="2" height="2" fill="#0000ff" fill-opacity="0.5"/>' +
    "</svg>";

function swallow(p) {
    if (p && typeof p.catch === "function") p.catch(() => {});
    return p;
}

function pxAt(r, x, y) {
    const o = (y * r.width + x) * 4;
    return Array.from(r.data.subarray(o, o + 4));
}

function toHex2(n) {
    return n.toString(16).padStart(2, "0");
}

// ============================================================================
// dyna:svg.render
// ============================================================================

m.fn("render", (t) => {
    t.it("exports only render and renderRGBA and returns a pending Promise for valid PNG output", async (a) => {
        a.deep(Object.keys(svg).sort(), ["render", "renderRGBA"]);

        const pending = Symbol("pending");
        const p = svg.render(RECT_SVG);
        a.expect(p).toBeInstanceOf(Promise);
        const raced = await Promise.race([p, Promise.resolve(pending)]);
        a.eq(raced, pending);

        const png = await p;
        a.expect(png).toBeInstanceOf(Uint8Array);
        a.expect(png).toStartWithBytes(new Uint8Array([0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a]));

        const decoded = decodePNG(png);
        const rgba = await svg.renderRGBA(RECT_SVG);
        a.eq(decoded.width, rgba.width);
        a.eq(decoded.height, rgba.height);
        a.expect(decoded.data).toEqual(rgba.data);
    });

    t.it("accepts Uint8Array and non-zero byteOffset subarrays identically to strings", async (a) => {
        const padded = encText.encode("JUNK" + RECT_SVG + "TAIL");
        const sub = padded.subarray(4, padded.length - 4);

        const pngStr = await svg.render(RECT_SVG);
        const pngBytes = await svg.render(encText.encode(RECT_SVG));
        const pngSub = await svg.render(sub);

        const dStr = decodePNG(pngStr);
        const dBytes = decodePNG(pngBytes);
        const dSub = decodePNG(pngSub);
        a.expect(dBytes.data).toEqual(dStr.data);
        a.expect(dSub.data).toEqual(dStr.data);
    });

    t.it("supports all RenderOptions: width, height, aspect ratio, scale, and background formats", async (a) => {
        const byW = decodePNG(await svg.render(RECT_SVG, { width: 20 }));
        a.deep([byW.width, byW.height], [20, 10]);

        const byH = decodePNG(await svg.render(RECT_SVG, { height: 10 }));
        a.deep([byH.width, byH.height], [20, 10]);

        const byWH = decodePNG(await svg.render(RECT_SVG, { width: 8, height: 8 }));
        a.deep([byWH.width, byWH.height], [8, 8]);

        const byScale = decodePNG(await svg.render(RECT_SVG, { scale: 2, background: "#00ff00" }));
        a.deep([byScale.width, byScale.height], [8, 4]);
        a.deep(pxAt(byScale, 0, 0), [255, 0, 0, 255]);
        const sPx = pxAt(byScale, 7, 3);
        a.eq(sPx[0], 0);
        a.ok(sPx[1] === 127 || sPx[1] === 128, "green channel rounding: " + sPx[1]);
        a.ok(sPx[2] === 127 || sPx[2] === 128, "blue channel rounding: " + sPx[2]);
        a.eq(sPx[3], 255);

        const emptySvg = '<svg xmlns="http://www.w3.org/2000/svg" width="2" height="2"/>';
        const bgHex6 = decodePNG(await svg.render(emptySvg, { background: "#abcdef" }));
        a.deep(pxAt(bgHex6, 0, 0), [0xab, 0xcd, 0xef, 0xff]);

        const bgHex8 = decodePNG(await svg.render(emptySvg, { background: "#11223344" }));
        a.deep(pxAt(bgHex8, 0, 0), [0x11, 0x22, 0x33, 0x44]);

        const bgNoHash = decodePNG(await svg.render(emptySvg, { background: "22446688" }));
        a.deep(pxAt(bgNoHash, 0, 0), [0x22, 0x44, 0x66, 0x88]);

        const bgInt = decodePNG(await svg.render(emptySvg, { background: 0x80402010 }));
        a.deep(pxAt(bgInt, 0, 0), [0x80, 0x40, 0x20, 0x10]);

        const bgNullOpts = decodePNG(await svg.render(emptySvg, null));
        a.deep(pxAt(bgNullOpts, 0, 0), [0, 0, 0, 0]);
    });

    t.it("renders SVG 1.1 features (shapes, gradients, clipPath, CSS, use/symbol, filters) and blocks external hrefs", async (a) => {
        const richSvg =
            '<svg xmlns="http://www.w3.org/2000/svg" width="32" height="32" viewBox="0 0 32 32">' +
            "<defs>" +
            '<linearGradient id="g" x1="0" y1="0" x2="1" y2="0" spreadMethod="pad">' +
            '<stop offset="0%" stop-color="#ff0000"/>' +
            '<stop offset="100%" stop-color="#0000ff"/>' +
            "</linearGradient>" +
            '<clipPath id="cp"><rect x="0" y="0" width="16" height="16"/></clipPath>' +
            '<symbol id="sym"><rect width="8" height="8" fill="#00ff00"/></symbol>' +
            '<filter id="f"><feGaussianBlur stdDeviation="0.5"/></filter>' +
            "</defs>" +
            "<style>.box { fill: #ffff00; }</style>" +
            '<rect width="32" height="16" fill="url(#g)" clip-path="url(#cp)"/>' +
            '<use href="#sym" x="16" y="0"/>' +
            '<rect class="box" x="0" y="16" width="16" height="16"/>' +
            '<circle cx="24" cy="24" r="6" fill="#ff00ff" filter="url(#f)"/>' +
            '<text x="2" y="28" font-size="8" fill="#000000">A</text>' +
            "</svg>";

        const png = await svg.render(richSvg);
        const dec = decodePNG(png);
        a.deep([dec.width, dec.height], [32, 32]);
        a.gt(pxAt(dec, 1, 8)[0], 200);
        a.deep(pxAt(dec, 20, 4), [0, 255, 0, 255]);
        a.deep(pxAt(dec, 14, 18), [255, 255, 0, 255]);

        // External image href must never be read
        const plain = decodePNG(await svg.render(RECT_SVG));
        const withExt = decodePNG(
            await svg.render(
                '<svg xmlns="http://www.w3.org/2000/svg" width="4" height="2">' +
                '<rect width="2" height="2" fill="#ff0000"/>' +
                '<rect x="2" width="2" height="2" fill="#0000ff" fill-opacity="0.5"/>' +
                '<image href="/etc/passwd" width="4" height="2"/>' +
                "</svg>",
            ),
        );
        a.expect(withExt.data).toEqual(plain.data);
    });

    t.it("resolves parallel renders independently and rejects bad inputs without synchronous throws", async (a) => {
        const batch = await Promise.allSettled([
            svg.render(RECT_SVG),
            svg.render("<not-svg/>"),
            svg.render(RECT_SVG, { scale: 2 }),
            svg.render(RECT_SVG, { unknownOpt: 1 }),
        ]);
        a.eq(batch[0].status, "fulfilled");
        a.eq(batch[1].status, "rejected");
        a.eq(batch[2].status, "fulfilled");
        a.eq(batch[3].status, "rejected");

        const badInputs = [undefined, null, 42, {}, [], Symbol("x"), new Uint16Array(4), new ArrayBuffer(8)];
        for (const bad of badInputs) {
            let p;
            try {
                p = svg.render(bad);
            } catch (e) {
                a.ok(false, "render threw synchronously: " + e);
                continue;
            }
            await a.rejects(p, TypeError);
        }

        await a.rejects(svg.render(""), TypeError);
        await a.rejects(svg.render("not xml"), TypeError);
        await a.rejects(svg.render("<html><body/></html>"), TypeError);
        await a.rejects(svg.render(new Uint8Array([0xff, 0xfe, 0x00, 0x01])), TypeError);
        await a.rejects(svg.render(RECT_SVG, 5), TypeError);
        await a.rejects(svg.render(RECT_SVG, { width: "10" }), TypeError);
        await a.rejects(svg.render(RECT_SVG, { width: 0 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { height: 1.5 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { width: 70000 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { scale: 0 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { scale: -1 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { scale: NaN }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { background: "#12345" }), TypeError);
        await a.rejects(svg.render(RECT_SVG, { background: "red" }), TypeError);
        await a.rejects(svg.render(RECT_SVG, { background: -1 }), RangeError);
        await a.rejects(svg.render(RECT_SVG, { background: true }), TypeError);
        await a.rejects(svg.render(RECT_SVG, { unknownOpt: 1 }), TypeError);
        await a.rejects(svg.render(RECT_SVG, { width: 65536, height: 65536 }), RangeError);

        const boom = new Error("svg-render-hostile-getter");
        let hp;
        try {
            hp = svg.render(RECT_SVG, { get width() { throw boom; } });
        } catch (e) {
            a.ok(false, "render threw synchronously on hostile getter: " + e);
        }
        await a.rejects(hp, { type: Error, message: "svg-render-hostile-getter" });
        verify.hostileArgs(a, (x) => swallow(svg.render(x)));
    });
});

// ============================================================================
// dyna:svg.renderRGBA
// ============================================================================

m.fn("renderRGBA", (t) => {
    t.it("returns { width, height, data } with exact non-premultiplied RGBA8 pixels", async (a) => {
        const res = await svg.renderRGBA(RECT_SVG);
        a.deep(Object.keys(res), ["width", "height", "data"]);
        a.eq(res.width, 4);
        a.eq(res.height, 2);
        a.expect(res.data).toBeInstanceOf(Uint8Array);
        a.eq(res.data.length, 4 * 2 * 4);
        a.deep(pxAt(res, 0, 0), [255, 0, 0, 255]);
        a.deep(pxAt(res, 3, 1), [0, 0, 255, 128]);
    });

    t.it("renders distinct RNG-generated two-pane SVG geometries to exact expected RGBA pixels", async (a) => {
        const rng = new TestRng(8301);
        for (let trial = 0; trial < 12; trial++) {
            const w = rng.int(2, 8) * 2;
            const h = rng.int(2, 8);
            const r1 = rng.int(0, 255);
            const g1 = rng.int(0, 255);
            const b1 = rng.int(0, 255);
            const r2 = rng.int(0, 255);
            const g2 = rng.int(0, 255);
            const b2 = rng.int(0, 255);
            const c1 = `#${toHex2(r1)}${toHex2(g1)}${toHex2(b1)}`;
            const c2 = `#${toHex2(r2)}${toHex2(g2)}${toHex2(b2)}`;
            const doc =
                `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}">` +
                `<rect x="0" y="0" width="${w >> 1}" height="${h}" fill="${c1}"/>` +
                `<rect x="${w >> 1}" y="0" width="${w >> 1}" height="${h}" fill="${c2}"/>` +
                "</svg>";

            const out = await svg.renderRGBA(doc);
            a.eq(out.width, w);
            a.eq(out.height, h);
            a.deep(pxAt(out, 0, 0), [r1, g1, b1, 255]);
            a.deep(pxAt(out, w - 1, h - 1), [r2, g2, b2, 255]);
        }
    });

    t.it("supports Uint8Array subarrays, RenderOptions, and rejects invalid inputs without sync throws", async (a) => {
        const bytes = encText.encode("XX" + RECT_SVG + "YY");
        const rSub = await svg.renderRGBA(bytes.subarray(2, bytes.length - 2), { scale: 2.5 });
        a.deep([rSub.width, rSub.height], [10, 5]);
        a.deep(pxAt(rSub, 0, 0), [255, 0, 0, 255]);

        const bg = await svg.renderRGBA(
            '<svg xmlns="http://www.w3.org/2000/svg" width="2" height="1"><rect width="1" height="1" fill="#0000ff"/></svg>',
            { background: "#11223344" },
        );
        a.deep(pxAt(bg, 0, 0), [0, 0, 255, 255]);
        a.deep(pxAt(bg, 1, 0), [0x11, 0x22, 0x33, 0x44]);

        await a.rejects(svg.renderRGBA("not-svg"), TypeError);
        await a.rejects(svg.renderRGBA(RECT_SVG, { bogus: 1 }), TypeError);
        await a.rejects(svg.renderRGBA(RECT_SVG, { width: 0 }), RangeError);
        await a.rejects(svg.renderRGBA(RECT_SVG, { scale: 30000 }), RangeError);

        const boom = new Error("svg-rgba-hostile-getter");
        let hp;
        try {
            hp = svg.renderRGBA(RECT_SVG, { get scale() { throw boom; } });
        } catch (e) {
            a.ok(false, "renderRGBA threw synchronously: " + e);
        }
        await a.rejects(hp, { type: Error, message: "svg-rgba-hostile-getter" });
        verify.hostileArgs(a, (x) => swallow(svg.renderRGBA(x)));
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across dyna:svg calls", async (a) => {
        const pending = [];
        verify.prototypeIntegrity(a, () => {
            pending.push(swallow(svg.render(RECT_SVG)));
            pending.push(swallow(svg.renderRGBA(RECT_SVG)));
        });
        await Promise.all(pending);
    });
});

m.run();
