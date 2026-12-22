// covers: dyna:oauth2.secureCompare
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-secure-compare-args-worst-case"), M.secureCompare, () => ["abc", "abd"]);
