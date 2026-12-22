// covers: dyna:audio.yinPitch
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));

await hostile(suite("audio-yin-pitch-args-worst-case"), M.yinPitch, () => [SIG(), 8000, { frameLen: 256, hop: 64 }]);
