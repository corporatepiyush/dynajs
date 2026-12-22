// covers: dyna:audio.istft
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

await hostile(suite("audio-istft-args-worst-case"), M.istft, () => [new Float32Array(33 * 4), new Float32Array(33 * 4), 4, { nFft: 64, hop: 16, center: false }]);
