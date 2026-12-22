// covers: dyna:nlp.unicodeNormalize
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:nlp";

await hostile(suite("nlp-unicode-normalize-args-worst-case"), M.unicodeNormalize, () => ["e\u0301 \ufb01 \uac00", "NFC"]);
