// covers: dyna:audio.stft
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));

await hostile(suite("audio-stft-args-worst-case"), M.stft, () => [SIG(), { nFft: 64, hop: 16 }]);
