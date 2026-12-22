// covers: dyna:audio.encode
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));
const PCM = () => ({ samples: SIG(), sampleRate: 8000, channels: 1 });

await hostile(suite("audio-encode-args-worst-case"), M.encode, () => [PCM(), "wav"]);
