// covers: contract dyna:image.* -- explicit async vision/pixel kernels on dyn_pool and lazy off-thread Image.composite
import * as img from "dyna:image";
import { describeModule } from "dyna:test";

const PENDING = Symbol("pending");
const m = describeModule("dyna:image-offload");

function makeGray(w, h) {
    const u = new Uint8Array(w * h);
    for (let y = 0; y < h; y++)
        for (let x = 0; x < w; x++)
            u[y * w + x] = ((x * 7 + y * 13 + ((x ^ y) & 15) * 9) & 255);
    return u;
}

function sameArr(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) {
        if (Number.isNaN(a[i]) && Number.isNaN(b[i])) continue;
        if (a[i] !== b[i]) return false;
    }
    return true;
}

m.fn("asyncVision", (t) => {
    t.it("runs all 27 vision/pixel kernels off the event loop directly as Promises", async (a) => {
        const w = 64, h = 48, n = w * h;
        const src = makeGray(w, h);
        const src2 = makeGray(w, h).map((v) => (v ^ 0x55) & 255);
        const tmpl = src.slice(0, 8 * 8);
        const rgb = new Uint8Array(n * 3);
        for (let i = 0; i < rgb.length; i++) rgb[i] = (i * 19 + 3) & 255;
        const hsv = new Float32Array(n * 3);
        await img.rgbToHsv(hsv, rgb);
        const ycc = new Uint8Array(n * 3);
        await img.rgbToYCbCr(ycc, rgb);
        const boxes = new Float32Array([0, 0, 10, 10, 1, 1, 11, 11, 20, 20, 30, 30, 21, 21, 31, 31]);
        const scores = new Float32Array([0.9, 0.8, 0.7, 0.6]);
        const mat = new Float64Array([1, 0, 0, 0, 1, 0, 0, 0, 1]);
        const mapX = new Float32Array(n), mapY = new Float32Array(n);
        for (let y = 0; y < h; y++)
            for (let x = 0; x < w; x++) {
                mapX[y * w + x] = x;
                mapY[y * w + x] = y;
            }
        const labels = new Uint32Array(n);
        const compCount = await img.connectedComponents(labels, src, w, h, 8);

        const cases = [
            ["sobelMagnitude", img.sobelMagnitude, () => [new Float32Array(n), src, w, h]],
            ["gradientDirection", img.gradientDirection, () => [new Float32Array(n), src, w, h]],
            ["cannyEdges", img.cannyEdges, () => [new Uint8Array(n), src, w, h, 40, 120]],
            ["harrisResponse", img.harrisResponse, () => [new Float32Array(n), src, w, h, 0.04, 2]],
            ["shiTomasiResponse", img.shiTomasiResponse, () => [new Float32Array(n), src, w, h, 2]],
            ["fastCorners", img.fastCorners, () => [new Uint8Array(n), src, w, h, 20, 9]],
            ["morphology(open,r=7)", img.morphology, () => [new Uint8Array(n), src, w, h, "open", 7]],
            ["morphology(close,r=2)", img.morphology, () => [new Uint8Array(n), src, w, h, "close", 2]],
            ["connectedComponents", img.connectedComponents, () => [new Uint32Array(n), src, w, h, 8]],
            ["componentStats", img.componentStats, () => [new Uint32Array(compCount * 5), labels, w, h, compCount]],
            ["distanceTransform", img.distanceTransform, () => [new Float32Array(n), src, w, h]],
            ["adaptiveThreshold", img.adaptiveThreshold, () => [new Uint8Array(n), src, w, h, 5, 0.2, "sauvola"]],
            ["clahe", img.clahe, () => [new Uint8Array(n), src, w, h, 4, 4, 2.5]],
            ["iouMatrix", img.iouMatrix, () => [new Float32Array(16), boxes, boxes]],
            ["nms", img.nms, () => [new Uint32Array(4), boxes, scores, 0.5]],
            ["templateMatchNcc", img.templateMatchNcc, () => [new Float32Array((w - 7) * (h - 7)), src, w, h, tmpl, 8, 8]],
            ["mse", img.mse, () => [src, src2]],
            ["psnr", img.psnr, () => [src, src2, 255]],
            ["ssim", img.ssim, () => [src, src2, w, h, 7]],
            ["warpPerspective", img.warpPerspective, () => [new Uint8Array(n), src, w, h, w, h, mat, 0]],
            ["remap", img.remap, () => [new Uint8Array(n), src, w, h, w, h, mapX, mapY, 0]],
            ["pyrDown", img.pyrDown, () => [new Uint8Array((w / 2) * (h / 2)), src, w, h]],
            ["bilateralFilter", img.bilateralFilter, () => [new Uint8Array(n), src, w, h, 3, 2, 20]],
            ["guidedFilter", img.guidedFilter, () => [new Float32Array(n), src, src2, w, h, 4, 50]],
            ["rgbToHsv", img.rgbToHsv, () => [new Float32Array(n * 3), rgb]],
            ["hsvToRgb", img.hsvToRgb, () => [new Uint8Array(n * 3), hsv]],
            ["rgbToYCbCr", img.rgbToYCbCr, () => [new Uint8Array(n * 3), rgb]],
            ["yCbCrToRgb", img.yCbCrToRgb, () => [new Uint8Array(n * 3), ycc]],
        ];

        for (const [name, fn, mk] of cases) {
            const p = fn(...mk());
            const first = await Promise.race([p, Promise.resolve(PENDING)]);
            a.eq(first, PENDING, `${name}: must leave the JS thread before settling`);
            await p;
        }
    });

    t.it("enforces transient RW-locks on ArrayBuffers while offloaded and unlocks cleanly after await", async (a) => {
        const w = 128, h = 128, n = w * h;
        const src = makeGray(w, h);
        const refOut = new Uint8Array(n);
        await img.bilateralFilter(refOut, src, w, h, 4, 3, 25);

        const sloppyWrite = Function("arr", "arr[0] = 99;");
        const rab = new ArrayBuffer(n, { maxByteLength: n * 2 });
        const lockSrc = new Uint8Array(rab);
        lockSrc.set(src);
        const out = new Uint8Array(n);
        const out2 = new Uint8Array(n);

        // Launch two concurrent readers on the same src + exclusive write on out & out2
        const p1 = img.bilateralFilter(out, lockSrc, w, h, 4, 3, 25);
        const p2 = img.bilateralFilter(out2, lockSrc, w, h, 4, 3, 25);

        // Shared read-lock: JS reads and concurrent readers succeed; writes/resize/transfer throw TypeError
        a.eq(lockSrc[0], src[0], "read-locked src allows direct index read");
        a.eq(lockSrc.slice(0, 8)[3], src[3], "read-locked src allows slice()");
        a.eq(new DataView(lockSrc.buffer).getUint8(0), src[0], "read-locked src allows DataView read");
        const srcAlias = new Uint8Array(lockSrc.buffer);
        a.eq(srcAlias[0], src[0], "alias view on read-locked src allows read");

        a.throws(() => { lockSrc[0] = 1; }, TypeError);
        a.throws(() => sloppyWrite(lockSrc), TypeError);
        a.throws(() => lockSrc.fill(0), TypeError);
        a.throws(() => lockSrc.set([1]), TypeError);
        a.throws(() => lockSrc.reverse(), TypeError);
        a.throws(() => lockSrc.sort(), TypeError);
        a.throws(() => lockSrc.copyWithin(0, 1), TypeError);
        a.throws(() => Object.defineProperty(lockSrc, 0, { value: 1 }), TypeError);
        a.throws(() => { srcAlias[0] = 1; }, TypeError);
        a.throws(() => new DataView(lockSrc.buffer).setUint8(0, 1), TypeError);
        a.throws(() => Atomics.store(lockSrc, 0, 1), TypeError);
        a.throws(() => Atomics.add(lockSrc, 0, 1), TypeError);
        a.throws(() => Atomics.exchange(lockSrc, 0, 1), TypeError);
        a.throws(() => Atomics.compareExchange(lockSrc, 0, lockSrc[0], 1), TypeError);
        a.eq(Atomics.load(lockSrc, 0), src[0], "Atomics.load allowed on read-locked src");
        a.throws(() => lockSrc.buffer.resize(n * 2), TypeError);
        a.throws(() => lockSrc.buffer.transfer(), TypeError);
        a.throws(() => structuredClone(lockSrc.buffer, { transfer: [lockSrc.buffer] }), DOMException);

        // Exclusive write-lock: JS reads, writes, views, DataView, slice, transfer all throw
        const outAlias = new Uint8Array(out.buffer);
        a.throws(() => out[0], TypeError);
        a.throws(() => { out[0] = 1; }, TypeError);
        a.throws(() => sloppyWrite(out), TypeError);
        a.throws(() => out.fill(0), TypeError);
        a.throws(() => out.slice(), TypeError);
        a.throws(() => out.set([1]), TypeError);
        a.throws(() => new Uint8Array(out), TypeError);
        a.throws(() => outAlias[0], TypeError);
        a.throws(() => { outAlias[0] = 1; }, TypeError);
        a.throws(() => new DataView(out.buffer).getUint8(0), TypeError);
        a.throws(() => new DataView(out.buffer).setUint8(0, 1), TypeError);
        a.throws(() => Atomics.load(out, 0), TypeError);
        a.throws(() => Atomics.store(out, 0, 1), TypeError);
        a.throws(() => new TextDecoder().decode(out), TypeError);
        a.throws(() => Reflect.get(out, 0), TypeError);
        a.throws(() => Reflect.set(lockSrc, 0, 1), TypeError);
        a.throws(() => Object.getOwnPropertyDescriptor(out, 0), TypeError);
        a.throws(() => out.buffer.slice(0, 16), TypeError);
        a.throws(() => out.buffer.transfer(), TypeError);
        a.throws(() => structuredClone(out.buffer, { transfer: [out.buffer] }), DOMException);

        // Concurrent conflicting async ops (write on read-locked src, read or write on write-locked out) reject
        let err = null;
        try { await img.bilateralFilter(lockSrc, src, w, h, 2, 2, 20); } catch (e) { err = e; }
        a.ok(err instanceof TypeError, "cannot write-lock a read-locked buffer");
        err = null;
        try { await img.bilateralFilter(new Uint8Array(n), out, w, h, 2, 2, 20); } catch (e) { err = e; }
        a.ok(err instanceof TypeError, "cannot read-lock a write-locked buffer");
        err = null;
        try { await img.bilateralFilter(out, src, w, h, 2, 2, 20); } catch (e) { err = e; }
        a.ok(err instanceof TypeError, "cannot double write-lock an output buffer");

        await Promise.all([p1, p2]);
        a.ok(sameArr(out, refOut), "first concurrent reader produced exact reference output");
        a.ok(sameArr(out2, refOut), "second concurrent reader produced exact reference output");

        // After await, both buffers and aliases created during flight are fully unlocked
        a.eq(outAlias[0], refOut[0], "alias view created during write-lock unlocks after await");
        outAlias[0] = 42;
        a.eq(out[0], 42, "write-locked out is writable again after await");
        lockSrc[0] = 77;
        a.eq(srcAlias[0], 77, "read-locked src is writable again after await");
        lockSrc.buffer.resize(n + 64);
        a.eq(lockSrc.buffer.byteLength, n + 64, "resizable buffer can resize again after await");
        const moved = out.buffer.transfer();
        a.eq(moved.byteLength, n, "output buffer is transferable again after await");

        // Same-ArrayBuffer non-overlapping slab (src and out in one buffer) works zero-copy
        const slab = new ArrayBuffer(n * 2);
        const slabSrc = new Uint8Array(slab, 0, n);
        const slabOut = new Uint8Array(slab, n, n);
        slabSrc.set(src);
        await img.bilateralFilter(slabOut, slabSrc, w, h, 4, 3, 25);
        a.ok(sameArr(slabOut, refOut), "non-overlapping views on same ArrayBuffer work zero-copy");

        // Immutable ArrayBuffer: allowed as read-locked src (stays immutable after), rejected as write-locked out
        const immAb = src.slice().buffer.transferToImmutable();
        const immView = new Uint8Array(immAb);
        const immOut = new Uint8Array(n);
        await img.bilateralFilter(immOut, immView, w, h, 4, 3, 25);
        a.ok(sameArr(immOut, refOut), "immutable ArrayBuffer works zero-copy as read-locked src");
        a.throws(() => { immView[0] = 1; }, TypeError, "immutable ArrayBuffer remains immutable after read-lock release");
        err = null;
        try { await img.bilateralFilter(immView, src, w, h, 4, 3, 25); } catch (e) { err = e; }
        a.ok(err instanceof TypeError, "immutable ArrayBuffer rejected as write-locked out");

        // Re-entrant TOCTOU: valueOf() / comparefn() locking buffer mid-call must not write through lock
        const toctou = src.slice();
        const toctouOut = new Uint8Array(n);
        let inflight = null;
        a.throws(() => toctou.fill({ valueOf() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return 0; } }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "fill() valueOf() TOCTOU did not mutate locked src");
        a.throws(() => toctou.copyWithin(0, { valueOf() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return 1; } }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "copyWithin() valueOf() TOCTOU did not mutate locked src");
        a.throws(() => toctou.set([1, 2, 3], { valueOf() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return 0; } }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "set() valueOf() TOCTOU did not mutate locked src");
        a.throws(() => Atomics.store(toctou, 0, { valueOf() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return 99; } }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "Atomics.store() valueOf() TOCTOU did not mutate locked src");
        let started = false;
        a.throws(() => toctou.sort((x, y) => { if (!started) { started = true; inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); } return x - y; }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "sort() comparefn TOCTOU did not mutate locked src");

        // Index assignment valueOf() TOCTOU, resize(valueOf) TOCTOU, [Symbol.species] slice, TypedArray.from custom ctor,
        // setFromBase64 options getter, structuredClone write-locked + transfer getter TOCTOU, and iterator helper fast path.
        a.throws(() => { toctou[0] = { valueOf() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return 0x42; } }; }, TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "u8[0] = valueOf() TOCTOU did not mutate locked src");

        const rab2 = new ArrayBuffer(n, { maxByteLength: n * 2 });
        const rv2 = new Uint8Array(rab2);
        rv2.set(src);
        a.throws(() => rab2.resize({ valueOf() { inflight = img.bilateralFilter(toctouOut, rv2, w, h, 3, 2, 20); return n + 64; } }), TypeError);
        await inflight;
        a.eq(rab2.byteLength, n, "resize(valueOf) TOCTOU did not resize locked buffer");

        const pSpec = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20);
        const srcSlice = new Uint8Array(16).fill(55);
        srcSlice.constructor = { [Symbol.species]: () => toctou };
        a.throws(() => srcSlice.slice(0, 16), TypeError, "slice() [Symbol.species] cannot write into read-locked buffer");
        a.throws(() => Uint8Array.from.call(() => toctou, [1, 2, 3]), TypeError, "TypedArray.from custom ctor cannot write into read-locked buffer");
        a.throws(() => structuredClone(toctouOut), TypeError, "structuredClone rejects write-locked TypedArray");
        a.throws(() => toctouOut.values().map((x) => x).toArray(), TypeError, "iterator helper blocks reading write-locked TypedArray");
        await pSpec;
        a.ok(sameArr(toctou, src), "species/from/clone/iter bypass attempts left locked src intact");

        a.throws(() => toctou.setFromBase64("AAAA", { get alphabet() { inflight = img.bilateralFilter(toctouOut, toctou, w, h, 3, 2, 20); return "base64"; } }), TypeError);
        await inflight;
        a.ok(sameArr(toctou, src), "setFromBase64 options getter TOCTOU did not mutate locked src");

        const xfer = new Uint8Array(n);
        xfer.set(src);
        const xferHost = { get a() { inflight = img.bilateralFilter(toctouOut, xfer, w, h, 3, 2, 20); return 1; } };
        a.throws(() => structuredClone(xferHost, { transfer: [xfer.buffer] }), DOMException, "structuredClone transfer getter TOCTOU cannot detach locked buffer");
        await inflight;
        a.eq(xfer.byteLength, n, "structuredClone transfer TOCTOU left buffer intact");
    });

    t.it("defers Image overlay pipelines in composite() to off-thread execution and snapshots overlay state", async (a) => {
        const rgba = new Uint8Array(32 * 32 * 4).fill(100);
        const ovBytes = new Uint8Array(16 * 16 * 4);
        for (let i = 0; i < ovBytes.length; i += 4) { ovBytes[i] = 240; ovBytes[i + 3] = 255; }
        const base = img.fromRaw(rgba, { width: 32, height: 32, channels: 4 });
        const ov = img.fromRaw(ovBytes, { width: 16, height: 16, channels: 4 }).blur(2);
        const comp = base.clone().composite([{ input: ov, left: 0, top: 0, blend: "over", opacity: 1 }]);
        ov.resize(4, 4);
        ov.close();
        const raw = await comp.raw();
        a.eq(raw.width, 32);
        a.ok(raw.data[0] > 200);
        comp.close();
        base.close();

        // Exponential composite DAG doubling must hit RangeError node budget rather than OOMing.
        let cur = img.fromRaw(new Uint8Array(4 * 4 * 4).fill(128), { width: 4, height: 4, channels: 4 });
        let hitRange = false;
        try {
            for (let i = 0; i < 12; i++) {
                cur.composite([
                    { input: cur, left: 0, top: 0 },
                    { input: cur, left: 0, top: 0 },
                ]);
            }
        } catch (e) {
            hitRange = e instanceof RangeError;
        } finally {
            cur.close();
        }
        a.ok(hitRange, "exponential composite() self-nesting throws RangeError instead of OOM");
    });
});

await m.run();
