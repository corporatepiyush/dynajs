// covers: dyna:oauth2.verifyCodeChallenge
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-verify-code-challenge-args-worst-case"), M.verifyCodeChallenge, () => ["a".repeat(43), M.generateCodeChallenge("a".repeat(43), "S256"), "S256"]);
