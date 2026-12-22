// covers: contract dyna:audio.* -- capabilities, probe, decode, encode, resample, createResampler, openDevice
import { describeModule, TestRng, verify } from "dyna:test";
import * as audio from "dyna:audio";

const m = describeModule("dyna:audio");
const encText = new TextEncoder();

function swallow(p) {
    if (p && typeof p.catch === "function") p.catch(() => {});
    return p;
}

function makeSine(rate, channels, frames, freq, amp = 0.5) {
    const samples = new Float32Array(frames * channels);
    for (let i = 0; i < frames; i++) {
        const v = amp * Math.sin((2 * Math.PI * freq * i) / rate);
        for (let c = 0; c < channels; c++) {
            samples[i * channels + c] = (c & 1) ? -v : v;
        }
    }
    return { samples, sampleRate: rate, channels, frames };
}

function makeRandomPcm(rng, rate, channels, frames) {
    const samples = new Float32Array(frames * channels);
    for (let i = 0; i < samples.length; i++) {
        samples[i] = rng.float(-0.85, 0.85);
    }
    return { samples, sampleRate: rate, channels, frames };
}

function rms(arr) {
    let sum = 0;
    for (let i = 0; i < arr.length; i++) sum += arr[i] * arr[i];
    return arr.length ? Math.sqrt(sum / arr.length) : 0;
}

function maxAbsDiff(a, b, count) {
    let d = 0;
    for (let i = 0; i < count; i++) {
        const diff = Math.abs(a[i] - b[i]);
        if (diff > d) d = diff;
    }
    return d;
}

// ============================================================================
// Top-level functions
// ============================================================================

m.fn("capabilities", (t) => {
    t.it("reports all 11 boolean codec and backend availability flags", (a) => {
        const caps = audio.capabilities();
        const keys = [
            "wav", "aiff", "flac", "mp3", "opus",
            "coreaudio", "alsa", "pulse", "oss",
            "nullBackend", "loopbackBackend",
        ];
        a.expect(caps).toHaveKeys(keys);
        for (const k of keys) {
            a.expect(caps[k]).toBeTypeOf("boolean");
        }
        a.ok(caps.wav);
        a.ok(caps.aiff);
        a.ok(caps.flac);
        a.ok(caps.mp3);
        a.ok(caps.nullBackend);
        a.ok(caps.loopbackBackend);
    });
});

m.fn("encode", (t) => {
    t.it("encodes WAV, AIFF, FLAC, MP3, optional Opus, raw-f32, and raw-s16 with EncodeOptions", async (a) => {
        const caps = audio.capabilities();
        const mono = makeSine(44100, 1, 1024, 880, 0.4);
        const stereo = makeSine(48000, 2, 2304, 440, 0.5);

        for (const bps of [16, 24, 32]) {
            const wav = await audio.encode(mono, "wav", { bitsPerSample: bps });
            a.expect(wav).toStartWithBytes(encText.encode("RIFF"));
            const info = await audio.probe(wav);
            a.eq(info.format, "wav");
            a.eq(info.bitsPerSample, bps);
            a.eq(info.sampleRate, 44100);
            a.eq(info.channels, 1);
            a.eq(info.frames, 1024);
            a.eq(info.isLossless, true);
        }

        const aiff = await audio.encode(mono, "aiff", { bitsPerSample: 24 });
        a.expect(aiff).toStartWithBytes(encText.encode("FORM"));

        for (const level of [0, 5, 8]) {
            const flac = await audio.encode(mono, "flac", { bitsPerSample: 24, compressionLevel: level });
            a.expect(flac).toStartWithBytes(encText.encode("fLaC"));
        }

        const mp3Cbr = await audio.encode(stereo, "mp3", { bitrateKbps: 192 });
        a.gt(mp3Cbr.length, 64);
        const mp3Vbr = await audio.encode(stereo, "mp3", { vbr: true, quality: 2, bitrateKbps: 128 });
        a.gt(mp3Vbr.length, 64);

        if (caps.opus) {
            const opus = await audio.encode(stereo, "opus", { bitrateKbps: 96 });
            a.expect(opus).toStartWithBytes(encText.encode("OggS"));
        }

        const rawF32 = await audio.encode(mono, "raw-f32");
        a.eq(rawF32.byteLength, 1024 * 4);
        const f32 = new Float32Array(rawF32.buffer, rawF32.byteOffset, 1024);
        a.eq(f32[17], mono.samples[17]);

        const rawS16 = await audio.encode(mono, "raw-s16");
        a.eq(rawS16.byteLength, 1024 * 2);
        const s16 = new Int16Array(rawS16.buffer, rawS16.byteOffset, 1024);
        a.near(s16[17] / 32767, mono.samples[17], 1e-4);

        // Inferred frames vs explicit smaller frames
        const inferred = await audio.encode({ samples: mono.samples, sampleRate: 44100, channels: 1 }, "wav");
        a.eq((await audio.probe(inferred)).frames, 1024);
        const sliced = await audio.encode({ samples: mono.samples, sampleRate: 44100, channels: 1, frames: 256 }, "wav");
        a.eq((await audio.probe(sliced)).frames, 256);
    });

    t.it("roundtrips distinct RNG-generated PCM buffers accurately through WAV, AIFF, and FLAC", async (a) => {
        const rng = new TestRng(7201);
        for (const fmt of ["wav", "aiff", "flac"]) {
            for (let trial = 0; trial < 3; trial++) {
                const channels = rng.pick([1, 2]);
                const frames = rng.int(128, 512);
                const rate = rng.pick([16000, 44100, 48000]);
                const pcm = makeRandomPcm(rng, rate, channels, frames);
                const enc = await audio.encode(pcm, fmt, { bitsPerSample: 24 });
                const dec = await audio.decode(enc);
                a.eq(dec.sampleRate, rate);
                a.eq(dec.channels, channels);
                a.eq(dec.frames, frames);
                a.eq(dec.samples.length, frames * channels);
                const tol = fmt === "wav" ? 1e-6 : 5e-5;
                a.lt(maxAbsDiff(dec.samples, pcm.samples, pcm.samples.length), tol);
            }
        }
    });

    t.it("rejects invalid formats, options, frame bounds, hostile getters, and hostile args", async (a) => {
        const good = makeSine(48000, 2, 64, 440);
        await a.rejects(audio.encode(), TypeError);
        await a.rejects(audio.encode(good, "ogg-bogus"), TypeError);
        await a.rejects(audio.encode(good, "wav", { bogus: 1 }), TypeError);
        await a.rejects(audio.encode({ samples: good.samples, sampleRate: 48000, channels: 2, frames: -1 }, "wav"), RangeError);
        await a.rejects(audio.encode({ samples: good.samples, sampleRate: 48000, channels: 2, frames: 9999 }, "wav"), RangeError);
        await a.rejects(audio.encode({ samples: good.samples, sampleRate: 0, channels: 2 }, "wav"), RangeError);
        const boom = new Error("audio-encode-getter");
        await a.rejects(audio.encode({ get samples() { throw boom; } }, "wav"), { type: Error, message: "audio-encode-getter" });
        verify.hostileArgs(a, (x) => swallow(audio.encode(x, "wav")));
    });
});

m.fn("probe", (t) => {
    t.it("inspects AudioInfo across formats and non-zero byteOffset subarrays", async (a) => {
        const stereo = makeSine(48000, 2, 2304, 440);
        const caps = audio.capabilities();
        const fmts = ["wav", "aiff", "flac", "mp3"];
        if (caps.opus) fmts.push("opus");

        for (const fmt of fmts) {
            const bytes = await audio.encode(stereo, fmt, { bitsPerSample: 16, bitrateKbps: 192 });
            const padded = new Uint8Array(bytes.length + 16);
            padded.set(bytes, 8);
            const sub = padded.subarray(8, 8 + bytes.length);

            const info = await audio.probe(sub);
            a.eq(info.format, fmt);
            a.eq(info.sampleRate, 48000);
            a.eq(info.channels, 2);
            a.expect(info.bitsPerSample).toBeTypeOf("number");
            a.expect(info.bitrateKbps).toBeTypeOf("number");
            a.gt(info.frames, 0);
            a.expect(info.durationSec).toBeBetween(0.03, 0.2);
            a.eq(info.isLossless, fmt === "wav" || fmt === "aiff" || fmt === "flac");
        }
    });

    t.it("rejects empty, truncated, garbage headers, and hostile args", async (a) => {
        await a.rejects(audio.probe(), TypeError);
        await a.rejects(audio.probe(null), TypeError);
        await a.rejects(audio.probe(new Uint8Array(0)), RangeError);
        const bad = [
            new Uint8Array([1, 2, 3, 4, 5, 6, 7, 8]),
            encText.encode("RIFF\x24\x00\x00\x00WAVEfmt "),
            encText.encode("fLaC\x00\x00\x00"),
            encText.encode("FORM\x00\x00\x00\x10AIFF"),
        ];
        for (const b of bad) {
            await a.rejects(audio.probe(b), TypeError);
        }
        verify.hostileArgs(a, (x) => swallow(audio.probe(x)));
    });
});

m.fn("decode", (t) => {
    t.it("decodes encoded audio into float32 PCM preserving RMS energy and sample accuracy", async (a) => {
        const stereo = makeSine(48000, 2, 2304, 440, 0.5);
        const wav = await audio.encode(stereo, "wav", { bitsPerSample: 16 });
        const mp3 = await audio.encode(stereo, "mp3", { bitrateKbps: 192 });

        const padded = new Uint8Array(wav.length + 12);
        padded.set(wav, 4);
        const decWav = await audio.decode(padded.subarray(4, 4 + wav.length));
        a.eq(decWav.sampleRate, 48000);
        a.eq(decWav.channels, 2);
        a.eq(decWav.frames, 2304);
        a.expect(decWav.samples).toBeInstanceOf(Float32Array);
        a.lt(maxAbsDiff(decWav.samples, stereo.samples, 128), 1e-4);

        const decMp3 = await audio.decode(mp3);
        a.eq(decMp3.sampleRate, 48000);
        a.eq(decMp3.channels, 2);
        a.gt(rms(decMp3.samples), 0.2);
    });

    t.it("rejects empty, truncated, corrupt containers, and hostile args", async (a) => {
        await a.rejects(audio.decode(new Uint8Array(0)), RangeError);
        const bad = [
            new Uint8Array([1, 2, 3, 4, 5]),
            encText.encode("RIFF\x24\x00\x00\x00WAVEfmt "),
            encText.encode("fLaC\x00\x00\x00"),
            encText.encode("FORM\x00\x00\x00\x10AIFF"),
            encText.encode("OggS\x00\x02\x00\x00"),
        ];
        for (const b of bad) {
            await a.rejects(audio.decode(b), TypeError);
        }
        verify.hostileArgs(a, (x) => swallow(audio.decode(x)));
    });
});

m.fn("resample", (t) => {
    t.it("upsamples, downsamples, and passes unity rate while preserving signal RMS energy", async (a) => {
        const src = makeSine(44100, 2, 4410, 1000, 0.5);
        const up = await audio.resample(src, 48000, {
            tapsPerPhase: 32,
            numPhases: 256,
            cutoffScale: 0.95,
            stopbandDb: 100,
        });
        a.eq(up.sampleRate, 48000);
        a.eq(up.channels, 2);
        a.expect(up.frames).toBeBetween(4790, 4810);
        a.eq(up.samples.length, up.frames * 2);
        a.near(rms(up.samples), rms(src.samples), 0.05);

        const down = await audio.resample(up, 16000, { tapsPerPhase: 16, stopbandDb: 80 });
        a.eq(down.sampleRate, 16000);
        a.eq(down.channels, 2);
        a.expect(down.frames).toBeBetween(1550, 1650);
        a.near(rms(down.samples), rms(src.samples), 0.08);

        const unity = await audio.resample(makeSine(48000, 1, 512, 500), 48000);
        a.eq(unity.sampleRate, 48000);
        a.eq(unity.channels, 1);
        a.gt(unity.frames, 0);

        await a.rejects(audio.resample(src, 0), RangeError);
        await a.rejects(audio.resample(src, 48000, { bogus: 1 }), TypeError);
        verify.hostileArgs(a, (x) => swallow(audio.resample(x, 48000)));
    });
});

m.fn("createResampler", (t) => {
    t.it("creates a Resampler instance with optional ResampleOptions", (a) => {
        const rs = audio.createResampler(48000, 16000, 2, {
            tapsPerPhase: 16,
            numPhases: 64,
            cutoffScale: 0.9,
            stopbandDb: 80,
        });
        try {
            a.expect(rs).toBeInstanceOf(audio.Resampler);
            a.gte(rs.maxOut(4800), 1600);
        } finally {
            rs.dispose();
        }
    });
});

m.fn("openDevice", (t) => {
    t.it("opens null and loopback AudioDevice instances and validates options", (a) => {
        const dev = audio.openDevice({ backend: "null", direction: "playback", sampleRate: 48000, channels: 1 });
        try {
            a.expect(dev).toBeInstanceOf(audio.AudioDevice);
            a.eq(dev.stats().backend, "null");
            a.eq(dev.stats().running, false);
        } finally {
            dev.dispose();
        }

        verify.rejectsAll(a, (opts) => audio.openDevice(opts), [
            42,
            { backend: "null", bogus: 1 },
            { backend: "nope" },
            { backend: "null", direction: "sideways" },
            { backend: "null", sampleRate: 10 },
            { backend: "null", channels: 0 },
            { backend: "null", periodFrames: 8 },
            { backend: "null", bufferFrames: 16 },
        ]);
        const boom = new Error("openDevice-getter-boom");
        a.throws(() => audio.openDevice({ get backend() { throw boom; } }), { type: Error, message: "openDevice-getter-boom" });
    });
});

// ============================================================================
// Resampler class
// ============================================================================

m.cls("Resampler", (c) => {
    c.fn("constructor", (t) => {
        t.it("requires new and validates rate, channels, and ResampleOptions ranges", (a) => {
            a.throws(() => audio.Resampler(44100, 48000, 2), TypeError);
            a.throws(() => new audio.Resampler(44100, 48000), TypeError);
            a.throws(() => new audio.Resampler(0, 48000, 2), RangeError);
            a.throws(() => new audio.Resampler(48000, 9999999, 2), RangeError);
            a.throws(() => new audio.Resampler(48000, 44100, 0), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { bogus: 1 }), TypeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { tapsPerPhase: 3 }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { tapsPerPhase: 129 }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { numPhases: 15 }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { cutoffScale: 0 }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { cutoffScale: NaN }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { stopbandDb: 30 }), RangeError);
            a.throws(() => new audio.Resampler(44100, 48000, 2, { stopbandDb: NaN }), RangeError);

            const boom = new Error("resampler-getter-boom");
            a.throws(
                () => new audio.Resampler(44100, 48000, 2, { get tapsPerPhase() { throw boom; } }),
                { type: Error, message: "resampler-getter-boom" },
            );
        });
    });

    c.fn("maxOut", (t) => {
        t.it("computes conservative output frame upper bound and rejects invalid args", (a) => {
            const rs = new audio.Resampler(48000, 16000, 2);
            try {
                a.gte(rs.maxOut(0), 0);
                a.gte(rs.maxOut(4800), 1600);
                a.throws(() => rs.maxOut(), TypeError);
                a.throws(() => rs.maxOut(-1), RangeError);
            } finally {
                rs.dispose();
            }
        });
    });

    c.fn("process", (t) => {
        t.it("streams chunks with exact frame count bounds and rejects wrong TypedArray", (a) => {
            const src = makeSine(48000, 2, 4800, 600, 0.5);
            const rs = new audio.Resampler(48000, 16000, 2);
            try {
                const empty = rs.process(new Float32Array(0));
                a.expect(empty).toBeInstanceOf(Float32Array);
                a.eq(empty.length, 0);

                const c1 = rs.process(src.samples.subarray(0, 2400 * 2));
                const c2 = rs.process(src.samples.subarray(2400 * 2));
                const totalFrames = (c1.length + c2.length) / 2;
                a.expect(totalFrames).toBeBetween(1500, 1650);
                a.gt(rms(c2), 0.2);

                a.throws(() => rs.process(), TypeError);
                a.throws(() => rs.process(new Uint8Array(8)), TypeError);
            } finally {
                rs.dispose();
            }
        });
    });

    c.fn("reset", (t) => {
        t.it("clears internal filter state so replaying input yields bit-identical output", (a) => {
            const src = makeSine(48000, 2, 1200, 440, 0.5);
            const rs = new audio.Resampler(48000, 16000, 2);
            try {
                const first = rs.process(src.samples);
                rs.reset();
                const second = rs.process(src.samples);
                a.eq(second.length, first.length);
                a.expect(second).toEqual(first);
            } finally {
                rs.dispose();
            }
        });
    });

    c.fn("dispose", (t) => {
        t.it("is idempotent and poisons subsequent calls", (a) => {
            const rs = new audio.Resampler(48000, 16000, 2);
            rs.dispose();
            rs.dispose();
            a.throws(() => rs.maxOut(10), TypeError);
            a.throws(() => rs.process(new Float32Array(4)), TypeError);
            a.throws(() => rs.reset(), TypeError);
        });
    });
});

// ============================================================================
// AudioDevice class
// ============================================================================

m.cls("AudioDevice", (c) => {
    c.fn("constructor", (t) => {
        t.it("constructs with DeviceOptions and rejects call without new", (a) => {
            a.throws(() => audio.AudioDevice({ backend: "null" }), TypeError);
            const dev = new audio.AudioDevice({
                backend: "null",
                direction: "capture",
                sampleRate: 44100,
                channels: 1,
                periodFrames: 128,
                bufferFrames: 1024,
                deviceName: "spec-null-cap",
            });
            try {
                const st = dev.stats();
                a.eq(st.backend, "null");
                a.eq(st.running, false);
                a.eq(st.framesPlayed, 0);
                a.eq(st.framesCaptured, 0);
                a.eq(st.xruns, 0);
                a.eq(st.wakeups, 0);
                a.expect(st.availRead).toBeTypeOf("number");
                a.expect(st.availWrite).toBeTypeOf("number");
            } finally {
                dev.close();
            }
        });
    });

    c.fn("loopbackIO", (t) => {
        t.it("transfers exact PCM sample values through loopback duplex rings with start/waitPeriod/read/stop", async (a) => {
            const dev = new audio.AudioDevice({
                backend: "loopback",
                direction: "duplex",
                sampleRate: 48000,
                channels: 2,
                periodFrames: 128,
                bufferFrames: 1024,
                deviceName: "spec-loopback",
            });
            try {
                const tone = new Float32Array(256 * 2);
                for (let i = 0; i < 256; i++) {
                    tone[i * 2] = 0.35;
                    tone[i * 2 + 1] = -0.25;
                }
                const wrote = dev.write(tone);
                a.eq(wrote, 256);

                dev.start();
                const st1 = await dev.waitPeriod(500);
                a.eq(st1.backend, "loopback");
                a.eq(st1.running, true);
                const st2 = await dev.waitPeriod(500);
                a.gte(st2.framesPlayed, 128);
                a.gte(st2.wakeups, 1);

                const cap = dev.read(256);
                a.expect(cap).toBeInstanceOf(Float32Array);
                a.gte(cap.length, 256);
                a.near(cap[0], 0.35, 1e-5);
                a.near(cap[1], -0.25, 1e-5);

                dev.stop();
                a.eq(dev.stats().running, false);
            } finally {
                dev.close();
            }
        });
    });

    c.fn("validation", (t) => {
        t.it("rejects invalid write/read/waitPeriod arguments", async (a) => {
            const dev = new audio.AudioDevice({ backend: "null", direction: "duplex" });
            try {
                a.throws(() => dev.write(), TypeError);
                a.throws(() => dev.write(new Uint8Array(8)), TypeError);
                a.throws(() => dev.read(0), RangeError);
                a.throws(() => dev.read(-5), RangeError);
                a.throws(() => dev.read((1 << 20) + 1), RangeError);
                await a.rejects(dev.waitPeriod(0), RangeError);
                await a.rejects(dev.waitPeriod(60001), RangeError);
            } finally {
                dev.dispose();
            }
        });
    });

    c.fn("close", (t) => {
        t.it("close and dispose are idempotent and poison subsequent method calls", async (a) => {
            const dev = new audio.AudioDevice({ backend: "null", direction: "duplex" });
            dev.close();
            dev.close();
            dev.dispose();
            a.throws(() => dev.start(), TypeError);
            a.throws(() => dev.stop(), TypeError);
            a.throws(() => dev.write(new Float32Array(4)), TypeError);
            a.throws(() => dev.read(32), TypeError);
            a.throws(() => dev.stats(), TypeError);
            await a.rejects(dev.waitPeriod(50), TypeError);
        });
    });
});

m.fn("prototypeIntegrity", (t) => {
    t.it("preserves built-in prototypes across dyna:audio operations", (a) => {
        verify.prototypeIntegrity(a, () => {
            const caps = audio.capabilities();
            a.ok(caps.wav);
            const rs = audio.createResampler(48000, 24000, 1);
            try {
                const out = rs.process(new Float32Array(64));
                a.expect(out).toBeInstanceOf(Float32Array);
            } finally {
                rs.dispose();
            }
        });
    });
});

m.run();
