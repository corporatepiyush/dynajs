// covers: contract dyna:image.Image -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { Image } from "dyna:image";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:image-disposal");

function makeTinyRaw() {
    return new Uint8Array(4 * 4 * 4).fill(128);
}

m.fn("Image.DynResource", (t) => {
    t.it("supports close, dispose, closed, Symbol.dispose, and Symbol.asyncDispose", async (a) => {
        const im = Image.fromRaw(makeTinyRaw(), { width: 4, height: 4, channels: 4 });
        a.expect(im.closed).toBe(false);
        im.close();
        im.close();
        im.dispose();
        a.expect(im.closed).toBe(true);
        a.expect(() => im.clone()).toThrow(TypeError);
        a.expect(() => im.resize(2, 2)).toThrow(TypeError);

        let ref;
        {
            using scoped = Image.fromRaw(makeTinyRaw(), { width: 4, height: 4, channels: 4 });
            ref = scoped;
            a.expect(scoped.closed).toBe(false);
        }
        a.expect(ref.closed).toBe(true);

        let aref;
        {
            await using asc = Image.fromRaw(makeTinyRaw(), { width: 4, height: 4, channels: 4 });
            aref = asc;
            a.expect(asc.closed).toBe(false);
        }
        a.expect(aref.closed).toBe(true);
    });

    t.it("blocks hostile dispose mid-call via dyn_res_hold and rejects closed composite layer without mutating pipeline", async (a) => {
        const im = Image.fromRaw(makeTinyRaw(), { width: 4, height: 4, channels: 4 });
        a.expect(() => im.resize({
            get width() {
                im.dispose();
                return 2;
            },
            height: 2,
        })).toThrow(TypeError);
        a.expect(im.closed).toBe(false);

        const red = new Uint8Array(4 * 4 * 4);
        for (let i = 0; i < red.length; i += 4) { red[i] = 255; red[i + 3] = 255; }
        const validOverlay = Image.fromRaw(red, { width: 4, height: 4, channels: 4 });
        const closedOverlay = Image.fromRaw(makeTinyRaw(), { width: 4, height: 4, channels: 4 });
        closedOverlay.close();
        a.expect(() => im.composite([{ input: validOverlay }, { input: closedOverlay }])).toThrow(TypeError);
        const sparse = [];
        sparse.length = 10_000_000;
        a.expect(() => im.composite(sparse)).toThrow(TypeError);
        const green = new Uint8Array(4 * 4 * 4);
        for (let i = 0; i < green.length; i += 4) { green[i + 1] = 200; green[i + 3] = 255; }
        const secondOverlay = Image.fromRaw(green, { width: 4, height: 4, channels: 4 });
        const twoLayer = im.clone().composite([{ input: validOverlay }, { input: secondOverlay }]);
        const twoRaw = await twoLayer.raw();
        a.expect(twoRaw.data[1]).toBe(200);
        twoLayer.close();
        secondOverlay.close();
        const raw = await im.raw();
        a.expect(raw.data[0]).toBe(128);
        validOverlay.close();

        await a.rejects(im.toBuffer({
            get resolveWithObject() {
                im.close();
                return true;
            },
        }), TypeError);
        a.expect(im.closed).toBe(false);

        im.close();
        await a.rejects(im.toBuffer(), TypeError);
        await a.rejects(im.raw(), TypeError);
        await a.rejects(im.metadata(), TypeError);
        await a.rejects(im.pHash(), TypeError);
        await a.rejects(im.dHash(), TypeError);
        await im[Symbol.asyncDispose]();
    });

    t.it("supports subclassing, throwing option getter, and rejects invalid closed receiver", async (a) => {
        class SubImage extends Image {}
        const sub = new SubImage(makeTinyRaw(), { raw: { width: 4, height: 4, channels: 4 } });
        a.expect(sub instanceof SubImage).toBe(true);
        a.expect(sub instanceof Image).toBe(true);
        await a.rejects(sub.toBuffer({
            get resolveWithObject() {
                throw new RangeError("opt-boom");
            },
        }), RangeError);
        a.expect(() => Object.getOwnPropertyDescriptor(Image.prototype, "closed").get.call({})).toThrow(TypeError);
        sub.close();
        a.expect(sub.closed).toBe(true);
    });
});

m.run();
