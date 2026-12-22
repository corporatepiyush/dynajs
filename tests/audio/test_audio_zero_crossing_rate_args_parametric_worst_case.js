// covers: dyna:audio.zeroCrossingRate
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));

await hostile(suite("audio-zero-crossing-rate-args-worst-case"), M.zeroCrossingRate, () => [SIG(), { frameLen: 64, hop: 16 }]);
