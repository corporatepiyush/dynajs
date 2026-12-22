// covers: dyna:audio.melSpectrogram
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));

await hostile(suite("audio-mel-spectrogram-args-worst-case"), M.melSpectrogram, () => [SIG(), 8000, { nFft: 64, hop: 16, nMels: 10 }]);
