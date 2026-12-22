// covers: dyna:oauth2.isValidCodeVerifier
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-is-valid-code-verifier-args-worst-case"), M.isValidCodeVerifier, () => ["a".repeat(43)]);
