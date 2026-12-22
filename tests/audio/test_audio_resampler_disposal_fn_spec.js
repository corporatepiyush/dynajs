// covers: contract dyna:audio.Resampler -- DynResource close/dispose/closed/Symbol.dispose/Symbol.asyncDispose contract
import { Resampler, createResampler } from "dyna:audio";
import { describeModule } from "dyna:test";

const m = describeModule("dyna:audio-resampler-disposal");

m.fn("Resampler.DynResource", (t) => {
    t.it("supports close, dispose, closed, Symbol.dispose, Symbol.asyncDispose, factory, and subclassing", async (a) => {
        a.expect(() => Resampler(48000, 16000, 1)).toThrow(TypeError);

        class SubResampler extends Resampler {}
        const sub = new SubResampler(48000, 16000, 1);
        a.expect(sub instanceof SubResampler).toBe(true);
        sub.close();
        a.expect(sub.closed).toBe(true);

        const rs = createResampler(48000, 16000, 1);
        a.expect(rs.closed).toBe(false);
        a.expect(() => rs.maxOut({
            valueOf() {
                rs.dispose();
                return 100;
            },
        })).toThrow(TypeError);
        a.expect(rs.closed).toBe(false);
        rs.close();
        rs.close();
        rs.dispose();
        await rs[Symbol.asyncDispose]();
        a.expect(rs.closed).toBe(true);
        a.expect(() => rs.maxOut(100)).toThrow(TypeError);
        a.expect(() => rs.process(new Float32Array(16))).toThrow(TypeError);
        a.expect(() => rs.reset()).toThrow(TypeError);
        a.expect(() => Object.getOwnPropertyDescriptor(Resampler.prototype, "closed").get.call({})).toThrow(TypeError);

        let ref;
        {
            using scoped = new Resampler(44100, 48000, 2);
            ref = scoped;
            a.expect(scoped.closed).toBe(false);
        }
        a.expect(ref.closed).toBe(true);

        let aref;
        {
            await using asc = new Resampler(44100, 48000, 2);
            aref = asc;
            a.expect(asc.closed).toBe(false);
        }
        a.expect(aref.closed).toBe(true);
    });
});

m.run();
