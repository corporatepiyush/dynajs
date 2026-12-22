// covers: dyna:nlp.simHashOfHashes
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

await hostile(suite("nlp-sim-hash-of-hashes-args-worst-case"), M.simHashOfHashes, () => [BigUint64Array.of(1n, 2n, 3n), Int32Array.of(1, 2, 3)]);
