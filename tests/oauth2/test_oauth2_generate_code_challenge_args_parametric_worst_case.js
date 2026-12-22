// covers: dyna:oauth2.generateCodeChallenge
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-generate-code-challenge-args-worst-case"), M.generateCodeChallenge, () => ["a".repeat(43), "S256"]);
