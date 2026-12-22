// covers: dyna:audio.decode
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:audio";

const SIG = () => Float32Array.from({ length: 512 }, (_, i) => Math.sin(i / 3));
const PCM = () => ({ samples: SIG(), sampleRate: 8000, channels: 1 });

await damaged(suite("audio-decode-wav-damage-worst-case"), (u) => M.decode(u), await M.encode(PCM(), "wav"), { name: "decode" });
