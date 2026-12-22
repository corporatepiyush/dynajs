// covers: dyna:oauth2.parseBearerHeader
import { suite } from "../lib/kit.js";
import { damaged } from "../lib/damage.js";
import * as M from "dyna:oauth2";

await damaged(suite("oauth2-parse-bearer-header-damage-worst-case"), (u) => M.parseBearerHeader(u), "Bearer abc.def-ghi", { name: "parseBearerHeader" });
