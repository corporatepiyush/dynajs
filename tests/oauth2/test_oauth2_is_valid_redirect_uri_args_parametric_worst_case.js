// covers: dyna:oauth2.isValidRedirectUri
import { suite } from "../lib/kit.js";
import { hostile } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await hostile(suite("oauth2-is-valid-redirect-uri-args-worst-case"), M.isValidRedirectUri, () => ["https://a.test/cb", ["https://a.test/cb"]]);
