// covers: dyna:oauth2.buildClientAuthHeader
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-build-client-auth-header-args-worst-case"), M.buildClientAuthHeader, () => ["id", "secret"]);
