// covers: contract dyna:nn.pixelShuffle -- PyTorch PixelShuffle layout and rejections
import { pixelShuffle } from "dyna:nn";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:nn-pixel-shuffle");

m.fn("pixelShuffle", (t) => {
    t.it("matches PyTorch PixelShuffle reference for r=1, r=2, r=3 and empty dims", (a) => {
        const n = 2, cOut = 2, h = 2, w = 3, r = 2;
        const cIn = cOut * r * r;
        const x = Float32Array.from({ length: n * cIn * h * w }, (_, i) => i + 1);
        const out = new Float32Array(x.length);
        a.expect(pixelShuffle(out, x, n, cOut, h, w, r)).toBe(out);
        for (let b = 0; b < n; b++) {
            for (let c = 0; c < cOut; c++) {
                for (let ry = 0; ry < r; ry++) {
                    for (let rx = 0; rx < r; rx++) {
                        for (let y = 0; y < h; y++) {
                            for (let xx = 0; xx < w; xx++) {
                                const inIdx = ((b * cIn + (c * r + ry) * r + rx) * h + y) * w + xx;
                                const outIdx = ((b * cOut + c) * (h * r) + y * r + ry) * (w * r) + xx * r + rx;
                                a.expect(out[outIdx]).toBe(x[inIdx]);
                            }
                        }
                    }
                }
            }
        }
        const r1 = new Float32Array(x.length);
        pixelShuffle(r1, x, n, cIn, h, w, 1);
        a.expect(Array.from(r1)).toEqual(Array.from(x));

        const emp = new Float32Array(0);
        a.expect(pixelShuffle(emp, emp, 0, 1, 2, 2, 2)).toBe(emp);

        // r = 3 exact check
        const x3 = Float32Array.from({ length: 9 }, (_, i) => i + 1);
        const o3 = new Float32Array(9);
        pixelShuffle(o3, x3, 1, 1, 1, 1, 3);
        a.expect(Array.from(o3)).toEqual([1, 2, 3, 4, 5, 6, 7, 8, 9]);
    });

    t.it("rejects bad r, length mismatch, overlap, SAB, detached, and immutable outputs", (a) => {
        const x = new Float32Array(8), o = new Float32Array(8);
        a.expect(() => pixelShuffle()).toThrow(/expected/i);
        a.expect(() => pixelShuffle(o, x, 1, 1, 1, 2, 0)).toThrow(RangeError);
        a.expect(() => pixelShuffle(new Float32Array(4), x, 1, 1, 1, 2, 2)).toThrow(/mismatch/i);
        a.expect(() => pixelShuffle(x, x, 1, 1, 1, 2, 2)).toThrow(/overlap/i);
        const imm = new Float32Array(new ArrayBuffer(32).transferToImmutable());
        a.expect(() => pixelShuffle(imm, x, 1, 1, 1, 2, 2)).toThrow(TypeError);
        const sab = new SharedArrayBuffer(32);
        a.expect(() => pixelShuffle(new Float32Array(sab), x, 1, 1, 1, 2, 2)).toThrow(TypeError);
        const det = new Float32Array(8);
        det.buffer.transfer();
        a.expect(() => pixelShuffle(det, x, 1, 1, 1, 2, 2)).toThrow(TypeError);
    });
});

m.run();
