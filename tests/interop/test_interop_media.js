// covers: integration dyna:image.encode -- real ffmpeg/ffprobe bidirectional PNG, JPEG, WebP interop
// covers: integration dyna:audio.encode -- real ffmpeg/ffprobe bidirectional WAV PCM interop
import * as image from "dyna:image";
import * as audio from "dyna:audio";
import * as file from "dyna:file";
import * as sys from "dyna:sys";
import { suite } from "../lib/kit.js";

const LIVE = sys.getEnv("DYNA_INTEROP_RUN") === "1";
const SKIP_MSG = "set DYNA_INTEROP_RUN=1 for live ffmpeg/ffprobe media interop";

function findBin(name) {
    return sys.which(name)
        || (file.exists(`/opt/homebrew/bin/${name}`) ? `/opt/homebrew/bin/${name}` : null)
        || (file.exists(`/usr/bin/${name}`) ? `/usr/bin/${name}` : null);
}

const FFMPEG = findBin("ffmpeg");
const FFPROBE = findBin("ffprobe");

function exec(bin, args, opts = {}) {
    return sys.exec(bin, args, { encoding: "utf8", timeoutMs: 20000, ...opts });
}

function probeMedia(path) {
    const res = exec(FFPROBE, [
        "-v", "error",
        "-show_entries", "stream=codec_name,width,height,pix_fmt,sample_rate,channels,duration",
        "-of", "json",
        path,
    ]);
    if (res.code !== 0) throw new Error(`ffprobe failed (${res.code}): ${res.stderr}`);
    const parsed = JSON.parse(res.stdout);
    return parsed.streams[0];
}

function makeRgbaPattern(w, h) {
    const data = new Uint8Array(w * h * 4);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const idx = (y * w + x) * 4;
            const checker = (((x >> 3) + (y >> 3)) & 1) ? 220 : 40;
            data[idx] = Math.round((x * 255) / (w - 1));
            data[idx + 1] = Math.round((y * 255) / (h - 1));
            data[idx + 2] = checker;
            data[idx + 3] = Math.round(((x + y) * 255) / (w + h - 2));
        }
    }
    return data;
}

function makeRgbGradient(w, h) {
    const data = new Uint8Array(w * h * 3);
    for (let y = 0; y < h; y++) {
        for (let x = 0; x < w; x++) {
            const idx = (y * w + x) * 3;
            data[idx] = Math.round((x * 255) / (w - 1));
            data[idx + 1] = Math.round((y * 255) / (h - 1));
            data[idx + 2] = Math.round(((w - 1 - x) * 200) / (w - 1)) + 24;
        }
    }
    return data;
}

function bytesEqual(a, b) {
    if (a.length !== b.length) return false;
    for (let i = 0; i < a.length; i++) if (a[i] !== b[i]) return false;
    return true;
}

function rgbErrorStats(a, b, aChannels, bChannels, pixelCount) {
    let sumAbs = 0;
    let maxAbs = 0;
    for (let p = 0; p < pixelCount; p++) {
        for (let c = 0; c < 3; c++) {
            const diff = Math.abs(a[p * aChannels + c] - b[p * bChannels + c]);
            sumAbs += diff;
            if (diff > maxAbs) maxAbs = diff;
        }
    }
    return { mae: sumAbs / (pixelCount * 3), maxAbs };
}

const t = suite("interop_media");
let tmpDir = null;

t.before(() => {
    if (!LIVE || !FFMPEG || !FFPROBE) return;
    tmpDir = file.makeTempDir("dyna-interop-media-");
});

t.after(() => {
    if (tmpDir) {
        file.removeAll(tmpDir);
        tmpDir = null;
    }
});

t.test("dyna:image PNG & lossless WebP (RGBA gradient+checkerboard+alpha) -> ffprobe & ffmpeg exact pixel decode", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!FFMPEG || !FFPROBE) a.skip("ffmpeg or ffprobe binary not found");

    const W = 64, H = 48;
    const rgba = makeRgbaPattern(W, H);

    // 1. PNG
    const pngBytes = await image.encode({ data: rgba, width: W, height: H, channels: 4 }, "png");
    const pngPath = tmpDir.join("dyna.png").toString();
    file.writeFile(pngPath, pngBytes);

    const pngInfo = probeMedia(pngPath);
    a.eq(pngInfo.codec_name, "png", "ffprobe PNG codec_name");
    a.eq(pngInfo.width, W, "ffprobe PNG width");
    a.eq(pngInfo.height, H, "ffprobe PNG height");
    a.eq(pngInfo.pix_fmt, "rgba", "ffprobe PNG pix_fmt");

    const pngRaw = exec(FFMPEG, ["-v", "error", "-i", pngPath, "-f", "rawvideo", "-pix_fmt", "rgba", "-"], { encoding: "bytes" });
    a.eq(pngRaw.code, 0, `ffmpeg decode PNG failed: ${pngRaw.stderr}`);
    a.eq(pngRaw.stdout.length, rgba.length, "ffmpeg PNG raw byte count");
    a.ok(bytesEqual(pngRaw.stdout, rgba), "ffmpeg decoded PNG pixels match original RGBA byte-for-byte");

    // 2. WebP (VP8L lossless with alpha)
    const webpBytes = await image.encode({ data: rgba, width: W, height: H, channels: 4 }, "webp", { lossless: true });
    const webpPath = tmpDir.join("dyna.webp").toString();
    file.writeFile(webpPath, webpBytes);

    const webpInfo = probeMedia(webpPath);
    a.eq(webpInfo.codec_name, "webp", "ffprobe WebP codec_name");
    a.eq(webpInfo.width, W, "ffprobe WebP width");
    a.eq(webpInfo.height, H, "ffprobe WebP height");

    const webpRaw = exec(FFMPEG, ["-v", "error", "-i", webpPath, "-f", "rawvideo", "-pix_fmt", "rgba", "-"], { encoding: "bytes" });
    a.eq(webpRaw.code, 0, `ffmpeg decode WebP failed: ${webpRaw.stderr}`);
    a.eq(webpRaw.stdout.length, rgba.length, "ffmpeg WebP raw byte count");
    a.ok(bytesEqual(webpRaw.stdout, rgba), "ffmpeg decoded lossless WebP pixels match original RGBA byte-for-byte");
});

t.test("dyna:image JPEG (RGB gradient) -> ffprobe & ffmpeg pixel fidelity check", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!FFMPEG || !FFPROBE) a.skip("ffmpeg or ffprobe binary not found");

    const W = 64, H = 48;
    const rgb = makeRgbGradient(W, H);
    const jpgBytes = await image.encode({ data: rgb, width: W, height: H, channels: 3 }, "jpeg", { quality: 95 });
    const jpgPath = tmpDir.join("dyna.jpg").toString();
    file.writeFile(jpgPath, jpgBytes);

    const jpgInfo = probeMedia(jpgPath);
    a.eq(jpgInfo.codec_name, "mjpeg", "ffprobe JPEG codec_name");
    a.eq(jpgInfo.width, W, "ffprobe JPEG width");
    a.eq(jpgInfo.height, H, "ffprobe JPEG height");

    const jpgRaw = exec(FFMPEG, ["-v", "error", "-i", jpgPath, "-f", "rawvideo", "-pix_fmt", "rgb24", "-"], { encoding: "bytes" });
    a.eq(jpgRaw.code, 0, `ffmpeg decode JPEG failed: ${jpgRaw.stderr}`);
    a.eq(jpgRaw.stdout.length, rgb.length, "ffmpeg JPEG raw byte count");
    const stats = rgbErrorStats(jpgRaw.stdout, rgb, 3, 3, W * H);
    a.ok(stats.mae < 3.0, `JPEG MAE too high: ${stats.mae.toFixed(2)}`);
    a.ok(stats.maxAbs < 16, `JPEG maxAbs pixel error too high: ${stats.maxAbs}`);
});

t.test("Reverse: ffmpeg-generated PNG & JPEG -> dyna:image metadata() & decode() exact pixel verification", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!FFMPEG || !FFPROBE) a.skip("ffmpeg or ffprobe binary not found");

    const W = 64, H = 48;
    const rgb = makeRgbGradient(W, H);
    const refPngPath = tmpDir.join("ffmpeg_ref.png").toString();
    const refJpgPath = tmpDir.join("ffmpeg_ref.jpg").toString();

    const mkPng = exec(FFMPEG, [
        "-v", "error", "-y",
        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", `${W}x${H}`, "-i", "-",
        refPngPath,
    ], { input: rgb });
    a.eq(mkPng.code, 0, `ffmpeg encode PNG failed: ${mkPng.stderr}`);

    const mkJpg = exec(FFMPEG, [
        "-v", "error", "-y",
        "-f", "rawvideo", "-pix_fmt", "rgb24", "-s", `${W}x${H}`, "-i", "-",
        "-q:v", "2",
        refJpgPath,
    ], { input: rgb });
    a.eq(mkJpg.code, 0, `ffmpeg encode JPEG failed: ${mkJpg.stderr}`);

    // Decode ffmpeg PNG in DynaJS -> exact pixel match
    const refPngBytes = file.readBytes(refPngPath);
    const pngMeta = await image.metadata(refPngBytes);
    a.eq(pngMeta.format, "png", "dyna:image metadata format=png");
    a.eq(pngMeta.width, W, "dyna:image PNG width");
    a.eq(pngMeta.height, H, "dyna:image PNG height");

    const decPng = await image.decode(refPngBytes);
    a.eq(decPng.width, W, "decoded PNG width");
    a.eq(decPng.height, H, "decoded PNG height");
    const pngStats = rgbErrorStats(decPng.data, rgb, decPng.channels, 3, W * H);
    a.eq(pngStats.maxAbs, 0, "DynaJS decoded ffmpeg PNG RGB pixels must be bit-exact");

    // Decode ffmpeg JPEG in DynaJS -> close pixel match
    const refJpgBytes = file.readBytes(refJpgPath);
    const jpgMeta = await image.metadata(refJpgBytes);
    a.eq(jpgMeta.format, "jpeg", "dyna:image metadata format=jpeg");
    a.eq(jpgMeta.width, W, "dyna:image JPEG width");
    a.eq(jpgMeta.height, H, "dyna:image JPEG height");

    const decJpg = await image.decode(refJpgBytes);
    a.eq(decJpg.width, W, "decoded JPEG width");
    a.eq(decJpg.height, H, "decoded JPEG height");
    const jpgStats = rgbErrorStats(decJpg.data, rgb, decJpg.channels, 3, W * H);
    a.ok(jpgStats.mae < 3.0, `decoded ffmpeg JPEG MAE too high: ${jpgStats.mae.toFixed(2)}`);
    a.ok(jpgStats.maxAbs < 16, `decoded ffmpeg JPEG maxAbs too high: ${jpgStats.maxAbs}`);
});

t.test("dyna:audio 440 Hz stereo WAV -> ffprobe & ffmpeg PCM oracle", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!FFMPEG || !FFPROBE) a.skip("ffmpeg or ffprobe binary not found");

    const sampleRate = 44100;
    const channels = 2;
    const frames = 22050; // 0.5 s
    const samples = new Float32Array(frames * channels);
    for (let i = 0; i < frames; i++) {
        const tSec = i / sampleRate;
        samples[i * 2] = 0.5 * Math.sin(2 * Math.PI * 440 * tSec);
        samples[i * 2 + 1] = 0.25 * Math.sin(2 * Math.PI * 880 * tSec);
    }

    const wavBytes = await audio.encode({ samples, sampleRate, channels }, "wav", { bitsPerSample: 16 });
    const wavPath = tmpDir.join("dyna_440hz.wav").toString();
    file.writeFile(wavPath, wavBytes);

    const wavInfo = probeMedia(wavPath);
    a.eq(wavInfo.codec_name, "pcm_s16le", "ffprobe WAV codec_name");
    a.eq(Number(wavInfo.sample_rate), sampleRate, "ffprobe WAV sample_rate");
    a.eq(wavInfo.channels, channels, "ffprobe WAV channels");
    a.near(Number(wavInfo.duration), 0.5, 0.01, "ffprobe WAV duration ~0.5s");

    const rawPcm = exec(FFMPEG, ["-v", "error", "-i", wavPath, "-f", "f32le", "-acodec", "pcm_f32le", "-"], { encoding: "bytes" });
    a.eq(rawPcm.code, 0, `ffmpeg decode WAV failed: ${rawPcm.stderr}`);
    a.eq(rawPcm.stdout.byteLength, samples.byteLength, "ffmpeg decoded PCM byte length");

    const decFloats = new Float32Array(rawPcm.stdout.buffer, rawPcm.stdout.byteOffset, rawPcm.stdout.byteLength / 4);
    let maxDiff = 0;
    for (let i = 0; i < samples.length; i++) {
        const d = Math.abs(decFloats[i] - samples[i]);
        if (d > maxDiff) maxDiff = d;
    }
    a.ok(maxDiff < 1e-4, `16-bit PCM quantization error too high: ${maxDiff}`);
});

t.test("Reverse: ffmpeg-generated 440 Hz stereo sine WAV -> dyna:audio probe() & decode()", async (a) => {
    if (!LIVE) a.skip(SKIP_MSG);
    if (!FFMPEG || !FFPROBE) a.skip("ffmpeg or ffprobe binary not found");

    const refWavPath = tmpDir.join("ffmpeg_sine.wav").toString();
    const mkWav = exec(FFMPEG, [
        "-v", "error", "-y",
        "-f", "lavfi", "-i", "sine=frequency=440:sample_rate=48000:duration=0.25",
        "-ac", "2", "-c:a", "pcm_s16le",
        refWavPath,
    ]);
    a.eq(mkWav.code, 0, `ffmpeg generate sine WAV failed: ${mkWav.stderr}`);

    const wavBytes = file.readBytes(refWavPath);
    const info = await audio.probe(wavBytes);
    a.eq(info.format, "wav", "dyna:audio probe format=wav");
    a.eq(info.sampleRate, 48000, "dyna:audio probe sampleRate");
    a.eq(info.channels, 2, "dyna:audio probe channels");
    a.eq(info.bitsPerSample, 16, "dyna:audio probe bitsPerSample");
    a.eq(info.frames, 12000, "dyna:audio probe frames");
    a.near(info.durationSec, 0.25, 0.005, "dyna:audio probe durationSec");

    const decoded = await audio.decode(wavBytes);
    a.eq(decoded.sampleRate, 48000, "decoded sampleRate");
    a.eq(decoded.channels, 2, "decoded channels");
    a.eq(decoded.frames, 12000, "decoded frames");
    a.eq(decoded.samples.length, 24000, "decoded interleaved sample count");

    // Cross-check decoded samples directly against ffmpeg's own f32le PCM decode (exact 16-bit oracle)
    const refRaw = exec(FFMPEG, ["-v", "error", "-i", refWavPath, "-f", "f32le", "-acodec", "pcm_f32le", "-"], { encoding: "bytes" });
    a.eq(refRaw.code, 0, `ffmpeg reference PCM decode failed: ${refRaw.stderr}`);
    const refFloats = new Float32Array(refRaw.stdout.buffer, refRaw.stdout.byteOffset, refRaw.stdout.byteLength / 4);
    a.eq(decoded.samples.length, refFloats.length, "decoded sample count matches ffmpeg PCM");

    let maxDiff = 0;
    let peak = 0;
    let sumSq = 0;
    let risingCrossings = 0;
    for (let i = 0; i < decoded.samples.length; i++) {
        const d = Math.abs(decoded.samples[i] - refFloats[i]);
        if (d > maxDiff) maxDiff = d;
    }
    for (let i = 0; i < decoded.frames; i++) {
        const v = decoded.samples[i * 2];
        const av = Math.abs(v);
        if (av > peak) peak = av;
        sumSq += v * v;
        if (i > 0 && decoded.samples[(i - 1) * 2] <= 0 && v > 0) risingCrossings++;
    }
    const rms = Math.sqrt(sumSq / decoded.frames);
    const estFreq = risingCrossings / 0.25;
    a.ok(maxDiff < 1e-4, `dyna:audio.decode differs from ffmpeg PCM by ${maxDiff}`);
    a.ok(peak > 0.05 && peak <= 1.0, `unexpected sine peak amplitude: ${peak}`);
    a.near(rms / peak, Math.SQRT1_2, 0.02, "pure sine crest factor (RMS / peak ~ 1/sqrt(2))");
    a.ok(Math.abs(estFreq - 440) <= 8, `estimated sine frequency ${estFreq} Hz not near 440 Hz`);
});

await t.run();
