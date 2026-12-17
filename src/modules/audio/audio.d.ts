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
    class Resampler {
        constructor(inRate: number, outRate: number, channels: number, opts?: ResampleOptions);
        maxOut(inFrames: number): number;
        process(input: Float32Array): Float32Array;
        reset(): void;
        dispose(): void;
    }

    /** Real-time lock-free SPSC ring-buffered PCM device driver. */
    class AudioDevice {
        constructor(opts?: DeviceOptions);
        start(): void;
        stop(): void;
        close(): void;
        dispose(): void;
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
}
