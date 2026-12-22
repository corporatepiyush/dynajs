// covers: contract dyna:audio.AudioDevice -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { AudioDevice, openDevice } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-device-disposal");

m.fn("AudioDevice.DynResource", (t) => {
    t.it("supports close, dispose, closed, Symbol.dispose, Symbol.asyncDispose, factory, and subclassing", async (a) => {
        a.expect(() => AudioDevice({ backend: "null" })).toThrow(TypeError);

        class SubDevice extends AudioDevice {}
        const sub = new SubDevice({ backend: "null", sampleRate: 48000, channels: 1 });
        a.expect(sub instanceof SubDevice).toBe(true);
        sub.close();
        a.expect(sub.closed).toBe(true);

        let ref;
        {
            using scoped = openDevice({ backend: "null", sampleRate: 48000, channels: 1 });
            ref = scoped;
            a.expect(scoped.closed).toBe(false);
        }
        a.expect(ref.closed).toBe(true);

        let aref;
        {
            await using asc = new AudioDevice({ backend: "null", sampleRate: 48000, channels: 1 });
            aref = asc;
            a.expect(asc.closed).toBe(false);
        }
        a.expect(aref.closed).toBe(true);
    });

    t.it("guards close during concurrent waitPeriod and rejects post-close calls", async (a) => {
        const dev = new AudioDevice({ backend: "null", sampleRate: 48000, channels: 1 });
        a.expect(() => dev.read({
            valueOf() {
                dev.close();
                return 64;
            },
        })).toThrow(TypeError);
        a.expect(dev.closed).toBe(false);

        await a.rejects(dev.waitPeriod({
            valueOf() {
                dev.close();
                return 10;
            },
        }), TypeError);
        a.expect(dev.closed).toBe(false);

        const p1 = dev.waitPeriod(60);
        const p2 = dev.waitPeriod(120);
        a.expect(() => dev.close()).toThrow(TypeError);
        await p1;
        a.expect(() => dev.close()).toThrow(TypeError);
        await p2;
        dev.close();
        dev.close();
        dev.dispose();
        await dev[Symbol.asyncDispose]();
        a.expect(dev.closed).toBe(true);
        a.expect(() => dev.start()).toThrow(TypeError);
        a.expect(() => dev.stop()).toThrow(TypeError);
        a.expect(() => dev.write(new Float32Array(4))).toThrow(TypeError);
        a.expect(() => dev.read(4)).toThrow(TypeError);
        a.expect(() => dev.stats()).toThrow(TypeError);
        await a.rejects(dev.waitPeriod(10), TypeError);
        a.expect(() => Object.getOwnPropertyDescriptor(AudioDevice.prototype, "closed").get.call({})).toThrow(TypeError);
    });
});

m.run();
