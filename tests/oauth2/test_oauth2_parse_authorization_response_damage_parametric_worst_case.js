// covers: dyna:oauth2.parseAuthorizationResponse
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await damaged(suite("oauth2-parse-authorization-response-damage-worst-case"), (u) => M.parseAuthorizationResponse(u), "https://a.test/cb?code=abc%20d&state=s#frag", { name: "parseAuthorizationResponse" });
