// covers: dyna:audio.spectralDescriptors
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

await hostile(suite("audio-spectral-descriptors-args-worst-case"), M.spectralDescriptors, () => [new Float32Array(33 * 4), 4, 64, 8000]);
