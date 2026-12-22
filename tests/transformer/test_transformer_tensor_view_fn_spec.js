// covers: contract dyna:transformer.Transformer -- Transformer.tensorView zero-copy refcounted lifetime
import { Transformer } from "dyna:transformer";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:transformer-tensor-view");

m.fn("Transformer.tensorView", (t) => {
    t.it("returns a live zero-copy Float32Array that aliases weights and survives close() + GC", (a) => {
        const trf = new Transformer({ vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, maxSeqLen: 8, seed: 1 });
        const copy = trf.tensor("norm_f");
        const view = trf.tensorView("norm_f");
        const view2 = trf.tensorView("norm_f");
        a.expect(view instanceof Float32Array).toBe(true);
        a.expect(view.length).toBe(copy.length);
        a.expect(view).toBeAllClose(copy, 0, 0);

        const orig0 = view[0];
        view[0] = orig0 + 1.25;
        a.expect(trf.tensor("norm_f")[0]).toBe(orig0 + 1.25);
        a.expect(view2[0]).toBe(orig0 + 1.25);

        // trainStep updates live weight storage observed through held view
        trf.trainStep([1, 2, 3], [2, 3, 4], { lr: 0.1 });
        a.expect(view[0]).toBe(trf.tensor("norm_f")[0]);
        a.expect(Number.isFinite(view[0])).toBe(true);
        const afterTrain = view[0];

        // buffer.transfer() (equal, shrink, grow, fixed-length, immutable, and zero-length detach) releases external ref once while view2 holds model alive
        const vbuf = view.buffer;
        const moved = vbuf.transfer();
        a.expect(vbuf.detached).toBe(true);
        a.expect(new Float32Array(moved)[0]).toBe(afterTrain);
        const view3 = trf.tensorView("norm_f");
        const v3buf = view3.buffer;
        const resized = v3buf.transfer(16);
        a.expect(v3buf.detached).toBe(true);
        a.expect(new Float32Array(resized)[0]).toBe(afterTrain);
        const view4 = trf.tensorView("norm_f");
        const v4buf = view4.buffer;
        const grown = v4buf.transfer(64);
        a.expect(v4buf.detached).toBe(true);
        a.expect(grown.byteLength).toBe(64);
        a.expect(new Float32Array(grown)[0]).toBe(afterTrain);
        const view5 = trf.tensorView("norm_f");
        const v5buf = view5.buffer;
        const fixed = v5buf.transferToFixedLength();
        a.expect(v5buf.detached).toBe(true);
        a.expect(new Float32Array(fixed)[0]).toBe(afterTrain);
        const view6 = trf.tensorView("norm_f");
        const v6buf = view6.buffer;
        const imm = v6buf.transferToImmutable();
        a.expect(v6buf.detached).toBe(true);
        a.expect(imm.immutable).toBe(true);
        a.expect(new Float32Array(imm)[0]).toBe(afterTrain);
        const view7 = trf.tensorView("norm_f");
        const v7buf = view7.buffer;
        const zeroed = v7buf.transfer(0);
        a.expect(v7buf.detached).toBe(true);
        a.expect(zeroed.byteLength).toBe(0);

        a.expect(trf.tensorView("does.not.exist")).toBe(null);
        a.expect(() => trf.tensorView()).toThrow(/requires/i);
        a.expect(() => trf.tensorView("norm\0f")).toThrow(TypeError);

        // Non-string name (incl. hostile toString object) is rejected without closing resource
        const trf2 = new Transformer({ vocabSize: 16, dim: 8, hiddenDim: 16, nLayers: 1, nHeads: 2, maxSeqLen: 8, seed: 2 });
        a.expect(() => trf2.tensorView({ toString() { trf2.close(); return "norm_f"; } })).toThrow(/must be a string/i);
        a.expect(trf2.closed).toBe(false);
        trf2.close();

        trf.close();
        if (typeof globalThis.gc === "function") globalThis.gc();
        a.expect(view2[0]).toBe(afterTrain); // refcounted backing stays valid after close()
        a.expect(new Float32Array(moved)[0]).toBe(afterTrain);
        a.expect(new Float32Array(fixed)[0]).toBe(afterTrain);
        a.expect(new Float32Array(imm)[0]).toBe(afterTrain);
        a.expect(() => trf.tensorView("norm_f")).toThrow(TypeError);
    });
});

m.run();
