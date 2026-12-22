// covers: dyna:image.hammingDistance
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:image";

await hostile(suite("image-hamming-distance-args-worst-case"), M.hammingDistance, () => ["a5f00f5a12345678", "0123abcd9abcdef0"]);
