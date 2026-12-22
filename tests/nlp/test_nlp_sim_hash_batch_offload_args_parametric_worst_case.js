// covers: dyna:nlp.simHashBatchOffload
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

const TEXT = "the quick brown fox jumps over the lazy dog, é漢 again";

await hostile(suite("nlp-sim-hash-batch-offload-args-worst-case"), M.simHashBatchOffload, () => [[TEXT, TEXT], {}]);
