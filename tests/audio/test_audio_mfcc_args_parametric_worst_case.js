// covers: dyna:audio.mfcc
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

await hostile(suite("audio-mfcc-args-worst-case"), M.mfcc, () => [new Float32Array(40), 4, 10, 5]);
