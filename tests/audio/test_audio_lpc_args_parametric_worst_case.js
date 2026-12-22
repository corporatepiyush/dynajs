// covers: dyna:audio.lpc
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));

await hostile(suite("audio-lpc-args-worst-case"), M.lpc, () => [SIG(), 8]);
