// covers: dyna:oauth2.parseBearerFromRequest
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-parse-bearer-from-request-args-worst-case"), M.parseBearerFromRequest, () => [{ headers: { authorization: "Bearer abc" } }]);
