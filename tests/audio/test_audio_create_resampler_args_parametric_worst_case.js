// covers: dyna:audio.createResampler
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

await hostile(suite("audio-create-resampler-args-worst-case"), M.createResampler, () => [8000, 16000, 1]);
