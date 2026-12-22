// covers: dyna:oauth2.parseTokenResponse
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await damaged(suite("oauth2-parse-token-response-damage-worst-case"), (u) => M.parseTokenResponse(u), JSON.stringify({ access_token: "a", token_type: "Bearer", expires_in: 3600, scope: "r w" }), { name: "parseTokenResponse" });
