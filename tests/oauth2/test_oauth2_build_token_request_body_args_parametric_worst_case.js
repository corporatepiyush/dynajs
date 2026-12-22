// covers: dyna:oauth2.buildTokenRequestBody
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-build-token-request-body-args-worst-case"), M.buildTokenRequestBody, () => [{ grant_type: "authorization_code", code: "c" }]);
