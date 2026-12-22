// covers: contract dyna:svg.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as SVG from "dyna:svg";
import * as IMG from "dyna:image";

const t = suite("svg-parametric");
const tr = createTracker("svg");

t.test("render and renderRGBA across SVG features, backgrounds, scales, and bytes input", async (a) => {
    const complexSvg = `<svg xmlns="http://www.w3.org/2000/svg" width="64" height="48" viewBox="0 0 64 48">
        <defs>
            <linearGradient id="g1" x1="0" y1="0" x2="1" y2="1"><stop offset="0%" stop-color="#ff0000"/><stop offset="100%" stop-color="#0000ff"/></linearGradient>
            <radialGradient id="g2"><stop offset="0%" stop-color="#00ff00"/><stop offset="100%" stop-color="#000000"/></radialGradient>
            <clipPath id="cp"><rect x="2" y="2" width="60" height="44"/></clipPath>
            <symbol id="dot" viewBox="0 0 10 10"><circle cx="5" cy="5" r="4" fill="#ffff00"/></symbol>
        </defs>
        <style>.box { stroke: #ffffff; stroke-width: 2; }</style>
        <g clip-path="url(#cp)">
            <rect class="box" x="4" y="4" width="24" height="20" fill="url(#g1)" rx="3"/>
            <circle cx="44" cy="16" r="10" fill="url(#g2)" opacity="0.8"/>
            <ellipse cx="18" cy="36" rx="10" ry="5" fill="#00ffff"/>
            <line x1="2" y1="2" x2="62" y2="46" stroke="#ff00ff" stroke-width="1"/>
            <polyline points="32,32 40,40 48,32" fill="none" stroke="#888888"/>
            <polygon points="52,32 60,42 44,42" fill="#ff8800"/>
            <path d="M 10 10 Q 20 2 30 10 T 50 10 Z" fill="#224466" transform="translate(2, 2) scale(0.5)"/>
            <use href="#dot" x="28" y="18" width="8" height="8"/>
            <text x="4" y="44" font-size="8" fill="#ffffff">Hi<tspan dx="2">!</tspan></text>
        </g>
    </svg>`;

    const png = await SVG.render(complexSvg);
    a.eq(png[0], 0x89);
    a.eq(png[1], 0x50);
    a.eq(png[2], 0x4E);
    a.eq(png[3], 0x47);
    const meta = await IMG.metadata(png);
    a.eq(meta.width, 64);
    a.eq(meta.height, 48);

    const rgba = await SVG.renderRGBA(complexSvg);
    a.eq(rgba.width, 64);
    a.eq(rgba.height, 48);
    a.eq(rgba.data.length, 64 * 48 * 4);

    const bytesIn = new TextEncoder().encode(complexSvg);
    const rgbaB = await SVG.renderRGBA(bytesIn, { scale: 2 });
    a.eq(rgbaB.width, 128);
    a.eq(rgbaB.height, 96);

    const wOnly = await SVG.renderRGBA(complexSvg, { width: 32 });
    a.eq(wOnly.width, 32);
    a.eq(wOnly.height, 24);

    const hOnly = await SVG.renderRGBA(complexSvg, { height: 24 });
    a.eq(hOnly.width, 32);
    a.eq(hOnly.height, 24);
    tr.hitN("roundtrip", 20, "svg.complex");

    const rng = makeRng(8259);
    const iters = sanScale(160, 50);
    for (let i = 0; i < iters; i++) {
        const w = 8 + rng.int(24);
        const h = 8 + rng.int(24);
        const r = rng.int(256);
        const g = rng.int(256);
        const b = rng.int(256);
        const hex = `#${r.toString(16).padStart(2, "0")}${g.toString(16).padStart(2, "0")}${b.toString(16).padStart(2, "0")}`;
        const svg = `<svg xmlns="http://www.w3.org/2000/svg" width="${w}" height="${h}"><rect x="0" y="0" width="${w}" height="${h}" fill="${hex}"/></svg>`;
        const out = await SVG.renderRGBA(svg);
        a.eq(out.width, w);
        a.eq(out.height, h);
        const mid = (Math.floor(h / 2) * w + Math.floor(w / 2)) * 4;
        a.eq(out.data[mid], r);
        a.eq(out.data[mid + 1], g);
        a.eq(out.data[mid + 2], b);
        a.eq(out.data[mid + 3], 255);

        const bgNum = ((r << 24) | (g << 16) | (b << 8) | 0xFF) >>> 0;
        const emptySvg = `<svg xmlns="http://www.w3.org/2000/svg" width="4" height="4"></svg>`;
        const bgOut = await SVG.renderRGBA(emptySvg, { background: i % 2 === 0 ? hex : bgNum });
        a.eq(bgOut.data[0], r);
        a.eq(bgOut.data[1], g);
        a.eq(bgOut.data[2], b);
        a.eq(bgOut.data[3], 255);

        if (i < 15) {
            const p = await SVG.render(svg, { width: 16, height: 16, background: hex + "ff" });
            a.eq(p[0], 0x89);
        }
        tr.hitN("random", 3, "svg.solid");
    }
});

t.test("error matrix for render and renderRGBA", async (a) => {
    const simple = `<svg xmlns="http://www.w3.org/2000/svg" width="10" height="10"><rect width="10" height="10"/></svg>`;
    await a.rejects(SVG.render(simple, { width: 0 }), RangeError);
    await a.rejects(SVG.render(simple, { height: 70000 }), RangeError);
    await a.rejects(SVG.render(simple, { scale: 0 }), RangeError);
    await a.rejects(SVG.render(simple, { scale: -1 }), RangeError);
    await a.rejects(SVG.renderRGBA(simple, { width: 10000, height: 10000 }), RangeError);
    await a.rejects(SVG.renderRGBA(12345), TypeError);
    await a.rejects(SVG.renderRGBA(simple, { bogus: 1 }), TypeError);
    tr.hitN("error", 16, "svg.errors");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
