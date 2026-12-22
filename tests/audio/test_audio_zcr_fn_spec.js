// covers: contract dyna:audio.zeroCrossingRate -- constant, alternating, signed-zero, odd/small frameLen, center, NaN/Inf, validation
import { zeroCrossingRate } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-zcr");

m.fn("zeroCrossingRate", (t) => {
    t.it("computes exact crossing rates across alternating, constant, signed zero, subnormal, odd/small, and centered frames", (a) => {
        a.expect(zeroCrossingRate(new Float32Array([1, -1, 1, -1]), { frameLen: 4, hop: 1, center: false })[0]).toBe(1);
        a.expect(zeroCrossingRate(new Float32Array([1, 1, 1, 1]), { frameLen: 4, hop: 1, center: false })[0]).toBe(0);
        a.expect(zeroCrossingRate(new Float32Array([-0, 0, -0, 0]), { frameLen: 4, hop: 1, center: false })[0]).toBe(0);
        a.expect(zeroCrossingRate(new Float32Array([1e-45, -1e-45, 1e-45, -1e-45]), { frameLen: 4, hop: 1, center: false })[0]).toBe(1);
        a.expect(zeroCrossingRate(new Float32Array([1, -1, 1]), { frameLen: 3, hop: 1, center: false })[0]).toBe(1);
        a.expect(zeroCrossingRate(new Float32Array([1, -1]), { frameLen: 2 }).length).toBe(3);
        a.expect(zeroCrossingRate(new Float32Array(0), { frameLen: 4, center: false }).length).toBe(0);
        a.expect(zeroCrossingRate(new Float32Array([1, 1]), { frameLen: 4, hop: 1, center: false }).length).toBe(0);
        const c = zeroCrossingRate(new Float32Array([1, -1, 1, -1]), { frameLen: 4, hop: 2, center: true });
        a.expect(c.length).toBe(3);
        a.expect(Number.isNaN(zeroCrossingRate(new Float32Array([1, NaN, -1, 1]), { frameLen: 4, hop: 1, center: false })[0])).toBe(true);
        a.expect(Number.isNaN(zeroCrossingRate(new Float32Array([1, Infinity, -1, 1]), { frameLen: 4, hop: 1, center: false })[0])).toBe(true);
        a.expect(zeroCrossingRate(new Float32Array(512), null).length).toBe(5);
    });

    t.it("rejects invalid opts, hostile detach, wrong typed array, and SharedArrayBuffer", (a) => {
        const x = new Float32Array(8);
        a.expect(() => zeroCrossingRate()).toThrow(/expected/i);
        a.expect(() => zeroCrossingRate(x, { frameLen: 1 })).toThrow(RangeError);
        a.expect(() => zeroCrossingRate(x, { hop: 0 })).toThrow(RangeError);
        a.expect(() => zeroCrossingRate(x, { center: 1 })).toThrow(TypeError);
        a.expect(() => zeroCrossingRate(x, { bogus: 1 })).toThrow(/unknown option/i);
        const hx = new Float32Array(8);
        a.expect(() => zeroCrossingRate(hx, { get frameLen() { hx.buffer.transfer(); return 4; } })).toThrow(/detached/i);
        a.expect(() => zeroCrossingRate(new Float32Array(new SharedArrayBuffer(32)))).toThrow(TypeError);
        a.expect(() => zeroCrossingRate(new Uint8Array(8))).toThrow(TypeError);
    });
});

m.run();
