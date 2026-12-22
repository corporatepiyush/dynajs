// covers: contract dyna:transformer.Transformer -- Transformer.generateStream off-thread async iteration and cancellation
import { Transformer } from "dyna:transformer";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:transformer-generate-stream");

function makeModel(seed = 1) {
    return new Transformer({
        vocabSize: 32,
        dim: 16,
        hiddenDim: 32,
        nLayers: 2,
        nHeads: 4,
        maxSeqLen: 32,
        seed,
    });
}

m.fn("Transformer.generateStream", (t) => {
    t.it("yields tokens bit-identical to generate() across sampling options and eosToken", async (a) => {
        const trf = makeModel(7);
        const prompt = new Uint32Array([1, 2, 3, 4]);
        const opts = { maxTokens: 10, temperature: 0.8, topK: 8, topP: 0.9, repeatPenalty: 1.1, seed: 99 };
        const ref = trf.generate(prompt, opts);

        const streamed = [];
        for await (const tok of trf.generateStream(prompt, opts))
            streamed.push(tok);
        a.expect(streamed).toEqual(Array.from(ref.tokens));

        // eosToken stops after yielding the EOS token (including eosToken: 0)
        const eos = streamed[3];
        const eosRef = trf.generate(prompt, { ...opts, eosToken: eos });
        const eosStream = [];
        for await (const tok of trf.generateStream(prompt, { ...opts, eosToken: eos }))
            eosStream.push(tok);
        a.expect(eosStream).toEqual(Array.from(eosRef.tokens));
        a.expect(eosStream.length).toBeLessThanOrEqual(4);

        // maxTokens: 1, seed: 0, number[] prompt, and self-returning Symbol.asyncIterator
        const oneRef = trf.generate([1, 2], { maxTokens: 1, seed: 0, temperature: 0.7 });
        const oneIter = trf.generateStream([1, 2], { maxTokens: 1, seed: 0, temperature: 0.7 });
        a.expect(oneIter[Symbol.asyncIterator]()).toBe(oneIter);
        const oneFirst = await oneIter.next();
        a.expect(oneFirst).toEqual({ value: oneRef.tokens[0], done: false });
        a.expect(await oneIter.next()).toEqual({ value: undefined, done: true });

        // KV exhaustion stops cleanly at kv.maxSeqLen (matches sync generate)
        const smallKv = trf.createKVCache(4);
        const refKv = trf.createKVCache(4);
        const kvRef = trf.generate([1, 2], { maxTokens: 10, kv: refKv, seed: 3 });
        const kvToks = [];
        for await (const tok of trf.generateStream([1, 2], { maxTokens: 10, kv: smallKv, seed: 3 }))
            kvToks.push(tok);
        a.expect(smallKv.length).toBe(4);
        a.expect(kvToks).toEqual(Array.from(kvRef.tokens));
        a.expect(kvToks.length).toBe(3);
        refKv.close();

        // Pre-full KV rejects from next() without corrupting kv.length
        let fullErr = null;
        try {
            await trf.generateStream([1], { maxTokens: 2, kv: smallKv }).next();
        } catch (err) {
            fullErr = err;
        }
        a.expect(fullErr instanceof RangeError).toBe(true);
        a.expect(smallKv.length).toBe(4);
        smallKv.close();

        // Out-of-vocab prompt rolls back external kv
        const errKv = trf.createKVCache(8);
        trf.forward([1], { kv: errKv });
        let oovErr = null;
        try {
            await trf.generateStream([9999], { maxTokens: 2, kv: errKv }).next();
        } catch (err) {
            oovErr = err;
        }
        a.expect(oovErr instanceof RangeError).toBe(true);
        a.expect(errKv.length).toBe(1);
        errKv.close();
        trf.close();
    });

    t.it("supports external KVCache, busy guards, early break, AbortSignal, and clean release", async (a) => {
        const trf = makeModel(3);
        const trf2 = makeModel(4);
        const kv = trf.createKVCache(16);
        const iter = trf.generateStream([1, 2], { maxTokens: 8, kv, temperature: 0, seed: 5 });

        // Busy guards block concurrent model/KVCache mutations (incl. cross-model kv & loadSafetensors) and close()
        a.expect(() => trf.generate([1], { maxTokens: 1 })).toThrow(/busy/i);
        a.expect(() => trf.forward([1])).toThrow(/busy/i);
        a.expect(() => trf.stepInto(1, kv, new Float32Array(32))).toThrow(/busy/i);
        a.expect(() => trf.trainStep([1], [2])).toThrow(/busy/i);
        a.expect(() => trf.generateStream([1])).toThrow(/busy/i);
        a.expect(() => trf.loadSafetensors(new Uint8Array(8))).toThrow(/busy/i);
        a.expect(() => trf2.forward([1], { kv })).toThrow(/busy/i);
        a.expect(() => kv.truncate(0)).toThrow(/busy/i);
        a.expect(() => kv.reset()).toThrow(/busy/i);
        a.expect(() => trf.close()).toThrow(/in flight/i);
        a.expect(() => kv.close()).toThrow(/in flight/i);

        // tensorView read during stream is safe; kv.length is atomic
        const tv = trf.tensorView("norm_f");
        const norm0 = tv[0];
        a.expect(typeof kv.length).toBe("number");

        // Concurrent next() rejects while a step is in flight; return() waits until release
        const p1 = iter.next();
        let concErr = null;
        try {
            await iter.next();
        } catch (err) {
            concErr = err;
        }
        const retProm = iter.return("stopped");
        const ret = await retProm;
        a.expect(ret).toEqual({ value: "stopped", done: true });
        a.expect(trf.forward([1]).logits.length).toBe(32); // model released before returning from return()
        const r1 = await p1;
        a.expect(r1.done).toBe(true);
        a.expect(concErr instanceof TypeError && /concurrent/i.test(String(concErr.message))).toBe(true);
        a.expect(tv[0]).toBe(norm0);
        const after = await iter.next();
        a.expect(after).toEqual({ value: undefined, done: true });

        // iter.throw() mid-flight waits for cleanup before rejecting
        const iterT = trf.generateStream([1, 2], { maxTokens: 4, kv, seed: 8 });
        const pt = iterT.next();
        const sentinel = new Error("boom");
        const thProm = iterT.throw(sentinel);
        let thErr = null;
        try {
            await thProm;
        } catch (err) {
            thErr = err;
        }
        await pt;
        a.expect(thErr).toBe(sentinel);
        a.expect(await iterT.next()).toEqual({ value: undefined, done: true });

        // Pre-aborted and mid-stream AbortSignal
        const acPre = new AbortController();
        acPre.abort();
        const sPre = trf.generateStream([1, 2], { maxTokens: 4, signal: acPre.signal });
        let preErr = null;
        try {
            await sPre.next();
        } catch (err) {
            preErr = err;
        }
        a.expect(preErr && preErr.name).toBe("AbortError");
        a.expect(await sPre.next()).toEqual({ value: undefined, done: true });

        const acMid = new AbortController();
        const sMid = trf.generateStream([1, 2], { maxTokens: 6, seed: 11, signal: acMid.signal });
        const first = await sMid.next();
        a.expect(first.done).toBe(false);
        acMid.abort();
        let midErr = null;
        try {
            await sMid.next();
        } catch (err) {
            midErr = err;
        }
        a.expect(midErr && midErr.name).toBe("AbortError");

        // Hostile reentrant signal.aborted getter (C1 regression) and throwing getter (M3)
        let entered = false;
        let hostileIter = null;
        const reentSig = {
            get aborted() {
                if (!entered && hostileIter) {
                    entered = true;
                    hostileIter.return("reent");
                }
                return false;
            },
        };
        hostileIter = trf.generateStream([1, 2], { maxTokens: 4, signal: reentSig });
        a.expect(await hostileIter.next()).toEqual({ value: undefined, done: true });

        let reent2 = false;
        let hostile2 = null;
        let innerProm = null;
        const reentSig2 = {
            get aborted() {
                if (!reent2 && hostile2) {
                    reent2 = true;
                    innerProm = hostile2.next();
                }
                return false;
            },
        };
        hostile2 = trf.generateStream([1, 2], { maxTokens: 4, signal: reentSig2 });
        let outerReentErr = null;
        try {
            await hostile2.next();
        } catch (err) {
            outerReentErr = err;
        }
        a.expect(outerReentErr instanceof TypeError && /concurrent/i.test(String(outerReentErr.message))).toBe(true);
        const innerRes = await innerProm;
        a.expect(innerRes.done).toBe(false);
        await hostile2.return();

        let firstThrow = false;
        const throwSig = {
            get aborted() {
                if (!firstThrow) {
                    firstThrow = true;
                    return false;
                }
                throw new Error("getter-fail");
            },
        };
        const stThrow = trf.generateStream([1, 2], { maxTokens: 4, signal: throwSig });
        let gErr = null;
        try {
            await stThrow.next();
        } catch (err) {
            gErr = err;
        }
        a.expect(gErr && /getter-fail/.test(String(gErr.message))).toBe(true);

        // Model and kv are immediately closeable after completion/abort/throw
        kv.close();
        trf2.close();
        trf.close();
    });

    t.it("survives GC reference cycle teardown without UAF (C2 regression)", (a) => {
        for (let i = 0; i < 4; i++) {
            const tm = makeModel(10 + i);
            const kv = tm.createKVCache(8);
            const it = tm.generateStream([1, 2], { maxTokens: 4, kv });
            tm._s = it;
            kv._s = it;
        }
        if (typeof globalThis.gc === "function") globalThis.gc();
        a.expect(true).toBe(true);
    });

    t.it("rejects invalid arguments, strict unknown options, bad signal, and closed model", (a) => {
        const trf = makeModel(5);
        a.expect(() => trf.generateStream()).toThrow(/requires/i);
        a.expect(() => trf.generateStream([])).toThrow(RangeError);
        a.expect(() => trf.generateStream([1], { maxTokens: 0 })).toThrow(RangeError);
        a.expect(() => trf.generateStream([1], { bogus: 1 })).toThrow(/unknown option/i);
        a.expect(() => trf.generateStream([1], { signal: {} })).toThrow(/AbortSignal/i);
        a.expect(() => trf.generateStream([1], { signal: 123 })).toThrow(/AbortSignal/i);
        trf.close();
        a.expect(() => trf.generateStream([1])).toThrow(TypeError);
    });
});

m.run();
