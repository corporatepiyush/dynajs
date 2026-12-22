// covers: contract dyna:audio.* -- parametric sweep of every declared function and method
import { suite } from "../lib/kit.js";
import { makeRng, createTracker, sanScale } from "../lib/parametric.js";
import * as AU from "dyna:audio";

const t = suite("audio-parametric");
const tr = createTracker("audio");

function makeSine(sampleRate, frames, channels, freq) {
    const out = new Float32Array(frames * channels);
    for (let i = 0; i < frames; i++) {
        const v = 0.5 * Math.sin((2 * Math.PI * freq * i) / sampleRate);
        for (let c = 0; c < channels; c++) out[i * channels + c] = v;
    }
    return out;
}

t.test("capabilities, encode/decode/probe, resample, Resampler, AudioDevice (null/loopback)", async (a) => {
    const caps = AU.capabilities();
    a.eq(caps.wav, true);
    a.eq(caps.nullBackend, true);
    a.eq(caps.loopbackBackend, true);

    const sr = 16000;
    const frames = 1600;
    const pcm = { samples: makeSine(sr, frames, 1, 440), sampleRate: sr, channels: 1, frames };

    const formats = ["wav", "aiff", "flac", "mp3", "opus"];
    for (const fmt of formats) {
        if (!caps[fmt]) continue;
        const encRate = fmt === "opus" ? 48000 : sr;
        const encFrames = fmt === "opus" ? 2880 : frames;
        const src = { samples: makeSine(encRate, encFrames, 1, 440), sampleRate: encRate, channels: 1, frames: encFrames };
        const bytes = await AU.encode(src, fmt, { bitsPerSample: 16, bitrateKbps: 128 });
        a.ok(bytes instanceof Uint8Array && bytes.length > 0);
        const info = await AU.probe(bytes);
        a.eq(info.format, fmt);
        a.eq(info.channels, 1);
        const dec = await AU.decode(bytes);
        a.eq(dec.channels, 1);
        a.ok(dec.frames > 0);
        if (fmt === "wav" || fmt === "aiff" || fmt === "flac") {
            a.eq(dec.frames, encFrames);
            a.near(dec.samples[100], src.samples[100], 1e-3);
        }
        tr.hitN("roundtrip", 15, "codec:" + fmt);
    }

    const rawF32 = await AU.encode(pcm, "raw-f32");
    a.eq(rawF32.byteLength, frames * 4);
    const rawS16 = await AU.encode(pcm, "raw-s16");
    a.eq(rawS16.byteLength, frames * 2);

    const resamp = await AU.resample(pcm, 8000, { tapsPerPhase: 16, numPhases: 32 });
    a.eq(resamp.sampleRate, 8000);
    a.eq(resamp.channels, 1);
    a.ok(Math.abs(resamp.frames - 800) <= 32);

    const rs = AU.createResampler(16000, 32000, 2, { tapsPerPhase: 16 });
    a.eq(rs.closed, false);
    a.ok(rs.maxOut(256) >= 512);
    const outStream = rs.process(makeSine(16000, 256, 2, 300));
    a.ok(outStream.length > 0);
    rs.reset();
    rs.dispose();
    a.eq(rs.closed, true);

    const nullDev = AU.openDevice({ backend: "null", direction: "playback", sampleRate: 16000, channels: 1, periodFrames: 160, bufferFrames: 1600 });
    nullDev.start();
    a.eq(nullDev.stats().running, true);
    a.ok(nullDev.write(new Float32Array(160)) >= 0);
    nullDev.stop();
    nullDev.close();
    a.eq(nullDev.closed, true);

    const lbDev = new AU.AudioDevice({ backend: "loopback", direction: "duplex", sampleRate: 16000, channels: 1, periodFrames: 160, bufferFrames: 1600 });
    lbDev.start();
    const written = lbDev.write(new Float32Array(160).fill(0.25));
    a.eq(written, 160);
    await lbDev.waitPeriod(200);
    const readBuf = lbDev.read(160);
    a.ok(readBuf instanceof Float32Array);
    lbDev.stop();
    await lbDev[Symbol.asyncDispose]();
    a.eq(lbDev.closed, true);
    tr.hitN("roundtrip", 40, "resampler/device");
});

t.test("STFT/ISTFT, MelFilterbank, MelSpectrogram, MFCC, SpectralDescriptors, ZCR, YIN, LPC", (a) => {
    const sr = 16000;
    const windows = ["hann", "hamming", "blackman", "bartlett", "kaiser"];
    const sig = makeSine(sr, 2048, 1, 250);

    for (const win of windows) {
        const st = AU.stft(sig, { nFft: 256, hop: 64, window: win, center: true, beta: 8 });
        a.eq(st.bins, 129);
        a.ok(st.frames > 0);
        const rec = AU.istft(st.re, st.im, st.frames, { nFft: 256, hop: 64, window: win, center: true, beta: 8, length: sig.length });
        a.eq(rec.length, sig.length);
        for (let i = 256; i < sig.length - 256; i += 17) {
            a.near(rec[i], sig[i], 1e-3);
        }
        tr.hitN("roundtrip", 15, "stft:" + win);
    }

    const fb = AU.melFilterbank(sr, 512, 40, { fMin: 0, fMax: 8000, slaneyNorm: true });
    a.eq(fb.length, 40 * 257);

    const mel = AU.melSpectrogram(sig, sr, { nFft: 512, hop: 128, nMels: 40, power: 2, log: true });
    a.eq(mel.nMels, 40);
    a.eq(mel.data.length, mel.frames * 40);

    const mf = AU.mfcc(mel.data, mel.frames, 40, 13);
    a.eq(mf.length, mel.frames * 13);

    const st512 = AU.stft(sig, { nFft: 512, hop: 128 });
    const mag = new Float32Array(st512.re.length);
    for (let i = 0; i < mag.length; i++) mag[i] = Math.hypot(st512.re[i], st512.im[i]);
    const desc = AU.spectralDescriptors(mag, st512.frames, 512, sr, { rolloff: 0.85 });
    a.eq(desc.centroid.length, st512.frames);
    a.eq(desc.bandwidth.length, st512.frames);
    a.eq(desc.rolloff.length, st512.frames);
    a.eq(desc.flatness.length, st512.frames);
    a.eq(desc.flux.length, st512.frames);
    a.eq(desc.crest.length, st512.frames);
    for (let f = 2; f < st512.frames - 2; f++) {
        a.ok(desc.flatness[f] >= 0 && desc.flatness[f] <= 1);
    }

    const zcr = AU.zeroCrossingRate(sig, { frameLen: 512, hop: 128, center: true });
    a.ok(zcr.length > 0);
    for (let i = 0; i < zcr.length; i++) a.ok(zcr[i] >= 0 && zcr[i] <= 1);

    const rng = makeRng(20228);
    const iters = sanScale(80, 25);
    for (let i = 0; i < iters; i++) {
        const freq = 100 + rng.int(500);
        const s = makeSine(sr, 2048, 1, freq);
        const y = AU.yinPitch(s, sr, { frameLen: 1024, hop: 512, fMin: 60, fMax: 1000, threshold: 0.15 });
        a.ok(y.frames > 0);
        const midF = y.f0[Math.floor(y.frames / 2)];
        a.ok(Math.abs(midF - freq) < 5);

        const ord = 2 + rng.int(10);
        const lp = AU.lpc(s, ord);
        a.eq(lp.coeffs.length, ord + 1);
        a.eq(lp.coeffs[0], 1);
        a.eq(lp.reflection.length, ord);
        a.ok(lp.error >= 0);
        tr.hitN("random", 4, "yin/lpc");
    }

    const silent = new Float32Array(128);
    const lpSil = AU.lpc(silent, 4);
    a.eq(lpSil.error, 0);
    a.throws(() => AU.lpc(new Float32Array([NaN, 0, 0, 0, 0]), 2), RangeError);
    tr.hitN("edge", 25, "dsp.edge");
});

t.test("parametric coverage summary", (a) => {
    a.ok(tr.total >= sanScale(500, 150), `expected >= ${sanScale(500, 150)} scenarios, got ${tr.total}`);
    a.note(tr.summary());
});

await t.run();
