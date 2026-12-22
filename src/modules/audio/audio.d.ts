/// <reference path="../../../src/types/prelude.d.ts" />
//@dts-block dyna:audio
/**
 * dyna:audio -- Cross-platform audio I/O & codecs (`miniaudio` class):
 * lock-free SPSC ring-buffered PCM audio device driver over CoreAudio (macOS),
 * ALSA/PulseAudio/PipeWire (Linux), FreeBSD OSS, plus Null and Loopback virtual devices;
 * native WAV, AIFF, RFC 9639 FLAC, MPEG-1/2 Layer III MP3, and Ogg/Opus codecs;
 * and SIMD-accelerated polyphase Kaiser-windowed sinc resampling reusing `dyna:mathx.signal`.
 */
declare module "dyna:audio" {
    /** Supported audio container/codec formats. */
    type AudioFormat = "wav" | "aiff" | "flac" | "mp3" | "opus" | "raw-f32" | "raw-s16";

    /** Audio I/O backends (`loopback` and `null` provide deterministic hardware-free streams). */
    type AudioBackend = "auto" | "null" | "loopback" | "coreaudio" | "alsa" | "pulse" | "oss";

    /** Stream direction. */
    type AudioDirection = "playback" | "capture" | "duplex";

    /** Probed or decoded audio metadata. */
    interface AudioInfo {
        format: AudioFormat | "unknown";
        sampleRate: number;
        channels: number;
        bitsPerSample: number;
        bitrateKbps: number;
        frames: number;
        durationSec: number;
        isLossless: boolean;
    }

    /** Interleaved 32-bit floating-point PCM buffer (`samples.length === frames * channels`). */
    interface AudioBuffer {
        samples: Float32Array;
        sampleRate: number;
        channels: number;
        frames?: number;
    }

    /** Options when encoding PCM audio. */
    interface EncodeOptions {
        bitrateKbps?: number;
        quality?: number;
        compressionLevel?: number;
        bitsPerSample?: 16 | 24 | 32;
        vbr?: boolean;
    }

    /** Options for Kaiser polyphase sinc resampling. */
    interface ResampleOptions {
        tapsPerPhase?: number;
        numPhases?: number;
        cutoffScale?: number;
        stopbandDb?: number;
    }

    /** Real-time SPSC audio device configuration. */
    interface DeviceOptions {
        backend?: AudioBackend;
        direction?: AudioDirection;
        sampleRate?: number;
        channels?: number;
        periodFrames?: number;
        bufferFrames?: number;
        deviceName?: string;
    }

    /** Real-time lock-free device statistics and ring occupancy. */
    interface DeviceStats {
        framesPlayed: number;
        framesCaptured: number;
        xruns: number;
        wakeups: number;
        availRead: number;
        availWrite: number;
        backend: AudioBackend;
        running: boolean;
    }

    /** Runtime codec and audio backend availability flags. */
    interface AudioCapabilities {
        wav: boolean;
        aiff: boolean;
        flac: boolean;
        mp3: boolean;
        opus: boolean;
        coreaudio: boolean;
        alsa: boolean;
        pulse: boolean;
        oss: boolean;
        nullBackend: boolean;
        loopbackBackend: boolean;
    }

    /** Streaming SIMD polyphase Kaiser-windowed sinc resampler. */
    class Resampler implements DynResource {
        constructor(inRate: number, outRate: number, channels: number, opts?: ResampleOptions);
        readonly closed: boolean;
        maxOut(inFrames: number): number;
        process(input: Float32Array): Float32Array;
        reset(): void;
        close(): void;
        dispose(): void;
        [Symbol.dispose](): void;
        [Symbol.asyncDispose](): Promise<void>;
    }

    /** Real-time lock-free SPSC ring-buffered PCM device driver. */
    class AudioDevice implements DynResource {
        constructor(opts?: DeviceOptions);
        readonly closed: boolean;
        start(): void;
        stop(): void;
        /** Close the device. Throws `TypeError` if called while `waitPeriod()` is pending. */
        close(): void;
        /** Alias for `close()`. Throws `TypeError` if called while `waitPeriod()` is pending. */
        dispose(): void;
        [Symbol.dispose](): void;
        /** Attempts to close the device; resolves without closing (leaving `closed === false`) if `waitPeriod()` is pending. */
        [Symbol.asyncDispose](): Promise<void>;
        write(samples: Float32Array): number;
        read(maxFrames: number): Float32Array;
        waitPeriod(timeoutMs?: number): Promise<DeviceStats>;
        stats(): DeviceStats;
    }

    /** Report available codecs and native OS audio backends. */
    function capabilities(): AudioCapabilities;

    /** Inspect audio container header and stream info without full decode. */
    function probe(bytes: Uint8Array): Promise<AudioInfo>;

    /** Decode encoded audio bytes (`wav`, `aiff`, `flac`, `mp3`, `opus`) to interleaved float32 PCM. */
    function decode(bytes: Uint8Array): Promise<Required<AudioBuffer>>;

    /** Encode interleaved float32 PCM to `wav`, `aiff`, `flac`, `mp3`, `opus`, `raw-f32`, or `raw-s16`. */
    function encode(pcm: AudioBuffer, format: AudioFormat, opts?: EncodeOptions): Promise<Uint8Array>;

    /** Resample interleaved float32 PCM using Kaiser-windowed SIMD polyphase sinc filtering. */
    function resample(pcm: AudioBuffer, outRate: number, opts?: ResampleOptions): Promise<Required<AudioBuffer>>;

    /** Open an audio device backed by lock-free SPSC PCM rings. */
    function openDevice(opts?: DeviceOptions): AudioDevice;

    /** Create a streaming Kaiser polyphase sinc resampler. */
    function createResampler(inRate: number, outRate: number, channels: number, opts?: ResampleOptions): Resampler;

    type WindowKind = "boxcar" | "rect" | "hann" | "hamming" | "blackman" | "bartlett" | "kaiser";

    interface StftOptions {
        nFft?: number;
        hop?: number;
        window?: WindowKind;
        beta?: number;
        center?: boolean;
    }

    interface StftResult {
        re: Float32Array;
        im: Float32Array;
        frames: number;
        bins: number;
    }

    interface IstftOptions extends StftOptions {
        length?: number;
    }

    interface MelFilterbankOptions {
        fMin?: number;
        fMax?: number;
        slaneyNorm?: boolean;
    }

    interface MelSpectrogramOptions extends StftOptions, MelFilterbankOptions {
        nMels?: number;
        power?: number;
        log?: boolean;
    }

    interface MelSpectrogramResult {
        data: Float32Array;
        frames: number;
        nMels: number;
    }

    /** One-shot STFT reusing `dyna:mathx.signal` FFT and periodic windows (nFft 2..65536, default 512, hop nFft/4, zero-padded center=true, kaiser beta 0..700 default 14). */
    function stft(signal: Float32Array, opts?: StftOptions | null): StftResult;
    /** Inverse STFT via overlap-add synthesis and window-squared normalization. */
    function istft(re: Float32Array, im: Float32Array, frames: number, opts?: IstftOptions | null): Float32Array;
    /** Build HTK triangular Mel filterbank `[nMels, nFft / 2 + 1]` (nMels 1..1024, default slaneyNorm=false). */
    function melFilterbank(sampleRate: number, nFft: number, nMels: number, opts?: MelFilterbankOptions | null): Float32Array;
    /** One-shot Mel / log-Mel spectrogram using sparse filterbank bands with no intermediate STFT tensor (default nFft=512, hop=nFft/4, nMels=80, power=2, log=true as ln(max(v,1e-10)), zero-padded center=true). */
    function melSpectrogram(signal: Float32Array, sampleRate: number, opts?: MelSpectrogramOptions | null): MelSpectrogramResult;
    /** Orthonormal Type-II DCT over log-Mel frames `[frames, nMels]` -> `[frames, nMfcc]` (1 <= nMfcc <= nMels <= 1024). */
    function mfcc(logMel: Float32Array, frames: number, nMels: number, nMfcc: number): Float32Array;

    interface SpectralDescriptorsResult {
        centroid: Float32Array;
        bandwidth: Float32Array;
        rolloff: Float32Array;
        flatness: Float32Array;
        flux: Float32Array;
        crest: Float32Array;
    }

    interface ZeroCrossingRateOptions {
        /** Frame length in samples (2..65536, default 512). */
        frameLen?: number;
        /** Hop size in samples (1..65536, default frameLen / 4). */
        hop?: number;
        /** Zero-pad `frameLen / 2` on each side (default true). */
        center?: boolean;
    }

    interface YinPitchOptions extends ZeroCrossingRateOptions {
        /** Minimum pitch in Hz (> 0, default 50). */
        fMin?: number;
        /** Maximum pitch in Hz (fMin < fMax <= sampleRate / 2, default min(2000, sampleRate / 4)). */
        fMax?: number;
        /** CMNDF dip threshold in (0, 1) (default 0.15). */
        threshold?: number;
    }

    interface YinPitchResult {
        /** Estimated fundamental frequency in Hz (`0` when unvoiced or silent; `NaN` on non-finite frames). */
        f0: Float32Array;
        /** Raw CMNDF value at the chosen/minimum lag (may exceed `1.0`; `1.0` on silent frames; `NaN` on non-finite frames). */
        aperiodicity: Float32Array;
        frames: number;
    }

    interface LpcResult {
        /** AR polynomial coefficients of length `order + 1` with `coeffs[0] = 1`. */
        coeffs: Float32Array;
        /** Reflection (PARCOR) coefficients of length `order`. */
        reflection: Float32Array;
        /** Total prediction residual energy (not MSE). On early stability truncation (`|k| >= 1 - 1e-12`), holds the previous order's residual energy. */
        error: number;
    }

    /** Per-frame spectral descriptors over magnitude `[frames, nFft / 2 + 1]` (`nFft` in `2..65536`, `sampleRate` in `(0, FLT_MAX]` with `sampleRate / nFft > 0`, `rolloff` in `(0, 1)`, default `0.85`, cumulative magnitude). Scale-invariant `flatness` is bounded in `[0, 1]`. Silent frames emit `0`; frames with negative or non-finite bins emit `NaN` (and `NaN` flux into the next frame). */
    function spectralDescriptors(mag: Float32Array, frames: number, nFft: number, sampleRate: number, opts?: { rolloff?: number } | null): SpectralDescriptorsResult;
    /** Per-frame zero-crossing rate in `[0, 1]` over `signal` (`-0` and `+0` count as non-negative; non-finite sample in a frame emits `NaN`). */
    function zeroCrossingRate(signal: Float32Array, opts?: ZeroCrossingRateOptions | null): Float32Array;
    /** YIN fundamental frequency estimator (`sampleRate` in `(0, FLT_MAX]`, `frameLen` `16..65536` default `1024` must yield `tauMin < tauMax`, `hop` default `frameLen / 4`, `center` default true). Clamps parabolic refinement to `[tauMin, tauMax]`; unvoiced/silent frames emit `f0 = 0`; non-finite frames emit `NaN`. */
    function yinPitch(signal: Float32Array, sampleRate: number, opts?: YinPitchOptions | null): YinPitchResult;
    /** Biased autocorrelation + Levinson-Durbin LPC of `order` in `1..128` (`signal.length > order`). `coeffs[0] = 1`; exact silence yields zero reflection/error; non-finite input throws `RangeError`. */
    function lpc(signal: Float32Array, order: number): LpcResult;
}
