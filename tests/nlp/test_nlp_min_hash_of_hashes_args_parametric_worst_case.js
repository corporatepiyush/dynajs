// covers: dyna:nlp.minHashOfHashes
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

await hostile(suite("nlp-min-hash-of-hashes-args-worst-case"), M.minHashOfHashes, () => [BigUint64Array.of(1n, 2n, 3n), { numHashes: 16 }]);
