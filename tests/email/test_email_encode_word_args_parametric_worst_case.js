// covers: dyna:email.encodeWord
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:email";

await hostile(suite("email-encode-word-args-worst-case"), M.encodeWord, () => ["é漢 subject", { encoding: "Q" }]);
