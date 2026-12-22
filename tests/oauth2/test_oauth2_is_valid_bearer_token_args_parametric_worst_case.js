// covers: dyna:oauth2.isValidBearerToken
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-is-valid-bearer-token-args-worst-case"), M.isValidBearerToken, () => ["abc.def", { strict: true }]);
