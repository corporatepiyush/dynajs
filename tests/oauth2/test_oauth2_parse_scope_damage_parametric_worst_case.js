// covers: dyna:oauth2.parseScope
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await damaged(suite("oauth2-parse-scope-damage-worst-case"), (u) => M.parseScope(u), "read write profile:email", { name: "parseScope" });
