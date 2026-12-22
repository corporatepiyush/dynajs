// covers: dyna:audio.melFilterbank
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:audio";

await hostile(suite("audio-mel-filterbank-args-worst-case"), M.melFilterbank, () => [8000, 64, 10]);
