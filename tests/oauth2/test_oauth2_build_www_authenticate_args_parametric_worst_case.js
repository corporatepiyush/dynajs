// covers: dyna:oauth2.buildWWWAuthenticate
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-build-www-authenticate-args-worst-case"), M.buildWWWAuthenticate, () => [{ realm: "r", error: "invalid_token", errorDescription: "d" }]);
