// covers: dyna:oauth2.buildAuthorizationUrl
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-build-authorization-url-args-worst-case"), M.buildAuthorizationUrl, () => [{ authorizationEndpoint: "https://a.test/auth", clientId: "c", redirectUri: "https://a.test/cb", scope: "r", state: "s" }]);
